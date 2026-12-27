// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/render/voxels.hpp"
#include "core/dev/developer.hpp"
#include "core/hooks/glapi.hpp"
#include "core/nodes/nodes.hpp"
#include "core/nodes/skins.hpp"
#include "core/tracking/tracker.hpp"
#include "common/ini.hpp"
#include "common/log.hpp"
#include "common/util.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace prisma::voxels {

constexpr int BRICK = 16; // nodes per side: Luanti's map blocks, on the same grid
constexpr int BRICK_CELLS = BRICK * BRICK * BRICK;
constexpr GLenum GL_TEXTURE_3D_ = 0x806F;
constexpr GLenum GL_TEXTURE_BINDING_3D_ = 0x806A;
constexpr GLenum GL_TEXTURE_WRAP_R_ = 0x8072;
constexpr GLenum GL_REPEAT_ = 0x2901;
constexpr GLenum GL_TEXTURE_WIDTH_ = 0x1000, GL_TEXTURE_HEIGHT_ = 0x1001, GL_TEXTURE_DEPTH_ = 0x8071;
constexpr GLenum GL_PIXEL_UNPACK_BUFFER_ = 0x88EC, GL_PIXEL_UNPACK_BUFFER_BINDING_ = 0x88EF;
constexpr GLenum GL_COPY_READ_BUFFER_ = 0x8F36, GL_COPY_READ_BINDING_ = 0x8F36;
constexpr GLenum GL_ELEMENT_ARRAY_BUFFER_ = 0x8893, GL_ARRAY_BUFFER_ = 0x8892;
// glPixelStore values that change how an upload or a read-back is laid out
constexpr GLenum k_unpack[] = {0x0CF5 /* ALIGNMENT */, 0x0CF2 /* ROW_LENGTH */, 0x806E /* IMAGE_HEIGHT */,
	0x0CF4 /* SKIP_PIXELS */, 0x0CF3 /* SKIP_ROWS */, 0x806D /* SKIP_IMAGES */};
constexpr GLint k_unpack_plain[] = {4, 0, 0, 0, 0, 0};
constexpr GLenum k_pack[] = {0x0D05 /* ALIGNMENT */, 0x0D02 /* ROW_LENGTH */, 0x0D04 /* SKIP_PIXELS */,
	0x0D03 /* SKIP_ROWS */};
constexpr GLint k_pack_plain[] = {4, 0, 0, 0};

// ---------------------------------------------------------------- light levels

/*
	Luanti's light curve (its light.cpp) with the default lighting_*
	settings: brightness 0..255 of each light level. A node's face gets the
	curve's value for the brightest of the light around it and its own
	light_source; then encode_light() adds 2.5 * light_source to the bank of
	artificial light, and keeps half of the brightest bank in the vertex
	colour and the share of it that is only sunlight in its alpha. The faces
	of nodes that give no light are then darkened by their direction, and the
	others are not.

	So without smooth lighting a face can only have a few values, and nearly
	every one belongs either to plain nodes or to one light_source: a node's
	level is the one that explains all its faces. One face may fit several
	levels, so each tile keeps count of what its nodes were like, and the
	levels that explain most of them are the ones it can have (tiles are
	shared: a lamp and a plain block may look the same).

	With smooth lighting vertices have averages, and only what lies in even
	light has a value of the list: there a tile has the levels whose own
	light, the least such a node can have, is seen on many of its nodes, and
	its other nodes are taken for the same if the tile is drawn without the
	darkening.
*/
struct LightCurve {
	int curve[16];
	int glow[16]; // the least artificial light of a node with that light_source
	uint16_t fits[256] = {}; // bit e: a node of level e can have this value (halved)
	// The same where the sun is brighter, by value and alpha; bit 0: a plain
	// node's face that isn't darkened
	uint16_t sunlit[128][256] = {};
	uint16_t sunlit_own[128][256] = {}; // bit e: with the least light it can have
	// Whether a plain node's face darkened by `shade` can have them
	bool plain_sunlit(int value, int alpha, float shade) const
	{
		for (int l = 1; l < 16; l++)
			if (std::abs(value - (int)std::lround((float)(curve[l] / 2) * shade)) <= 1)
				for (int n = 0; n < l; n++)
					if (shares(curve[l], curve[n], alpha))
						return true;
		return false;
	}
	// Whether `alpha` is what `sun` and `artificial` light are stored with
	static bool shares(int sun, int artificial, int alpha)
	{
		return sun > artificial && std::abs((sun - artificial) * 255 / sun - alpha) <= 1;
	}
	LightCurve()
	{
		const double alpha = 0, beta = 1.5, boost = 0.2, center = 0.5, spread = 0.2;
		const double a = alpha + beta - 2, b = 3 - 2 * alpha - beta, c = alpha;
		curve[0] = 0;
		curve[15] = 255;
		for (int i = 1; i < 15; i++) {
			double x = i / 15.0;
			double y = ((a * x + b) * x + c) * x + boost * std::exp(-0.5 * std::pow((x - center) / spread, 2));
			curve[i] = std::max(curve[i - 1] + 1, (int)(255 * std::clamp(y, 0.0, 1.0)));
		}
		for (int e = 0; e < 16; e++)
			glow[e] = std::min(255, curve[e] + (int)(2.5 * e));
		for (int e = 1; e < 15; e++)
			for (int l = e; l < 15; l++)
				fits[std::min(255, curve[l] + (int)(2.5 * e)) / 2] |= (uint16_t)(1 << e);
		for (int e = 0; e < 15; e++)
			for (int sun = std::max(e, 1); sun < 16; sun++)
				for (int l = e; l < 15; l++)
					for (int alpha = 1; alpha < 256; alpha++)
						if (shares(curve[sun], std::min(255, curve[l] + (int)(2.5 * e)), alpha)) {
							sunlit[curve[sun] / 2][alpha] |= (uint16_t)(1 << e);
							if (l == e && e > 0)
								sunlit_own[curve[sun] / 2][alpha] |= (uint16_t)(1 << e);
						}
	}
};
static const LightCurve k_light;

// ---------------------------------------------------------------- tiles

/*
	A tile: one texture, or one layer of an array texture. Nodes that look
	different use different tiles, so what a tile's faces have in common (the
	least light seen on them, above all) belongs to the node.
*/
struct Tile {
	GLuint texture = 0;
	int layer = 0;
	bool array = false;
	bool measured = false; // albedo, coverage and glow are known
	float albedo[3] = {0.5f, 0.5f, 0.5f}; // linear
	float coverage = 1;                   // share of opaque texels
	float glow[3] = {1, 1, 1};            // colour of its brightest texels, linear
	float strength = 1;                   // how much of it they are: a lamp's front, more than its sides
	// Its nodes, by what the light of their faces allows (Cell::flat and
	// Cell::smooth): how many of each
	struct Count {
		uint32_t evidence;
		unsigned nodes;
	};
	std::vector<Count> flat, smooth;
	unsigned nodes = 0, judged = 0; // seen, and when judge() last looked
	unsigned shaded = 0, bare = 0;  // nodes whose sides are darkened as plain ones', or not
	// What that tells: the levels its nodes can have, and how likely each is
	uint16_t levels = 0;
	float weight[16] = {};
	bool mostly = false; // most of its nodes give light
	// The same for nodes coloured by param2 (Cell::own)
	unsigned dyed_bare = 0, dyed_shaded = 0, dyed_judged = 0;
	bool dyed = false;
};
static std::vector<Tile> g_tiles;
static std::unordered_map<uint64_t, uint32_t> g_tile_ids; // texture and layer -> index in g_tiles

// The texture being measured. Its result is read some frames later, when the
// GPU has long finished.
struct Measuring {
	GLuint texture = 0, pbo = 0;
	int layers = 0, rows = 0; // 0 rows: none
	unsigned long long frame = 0;
};
static Measuring g_measuring;

static uint64_t tile_key(GLuint texture, int layer)
{
	return (uint64_t)texture << 32 | (uint32_t)layer;
}

static uint32_t tile_id(GLuint texture, int layer, bool array)
{
	auto [it, added] = g_tile_ids.try_emplace(tile_key(texture, layer), (uint32_t)g_tiles.size());
	if (added) {
		Tile t;
		t.texture = texture;
		t.layer = layer;
		t.array = array;
		g_tiles.push_back(t);
	}
	return it->second;
}

// Whether the game has smooth lighting on: some triangles aren't lit evenly
static unsigned g_even = 0, g_uneven = 0;
static bool smooth_lighting()
{
	return g_uneven * 100ull > g_even;
}

// Only what the lighting there is needs is kept, once that is clear
static bool learning_smooth()
{
	return smooth_lighting() || g_even + g_uneven < 20000;
}

static bool learning_flat()
{
	return !smooth_lighting() || g_even + g_uneven < 20000;
}

constexpr uint32_t FLAT_SURE = 1u << 15; // of the evidence: it says something

static int likeliest(const Tile &t, uint32_t levels)
{
	int best = 0;
	for (int e = 1; e < 15; e++)
		if (levels >> e & 1 && t.weight[e] > (best ? t.weight[best] : 0.f))
			best = e;
	return best;
}

// The light_source of a node, from its own faces and what its tile can have
static int light_level(const Tile &t, uint32_t flat, uint32_t smooth)
{
	if (!t.levels)
		return 0;
	if (!smooth_lighting()) {
		const int level = likeliest(t, flat & t.levels);
		// Its faces may be a plain node's as well, or don't say
		const bool plain = flat & 1 || !(flat & FLAT_SURE);
		return level && plain && !t.mostly ? 0 : level;
	}
	const uint32_t can = smooth & t.levels, own = smooth >> 16 & can;
	if (own)
		return likeliest(t, own);
	const int level = likeliest(t, t.levels);
	return t.mostly && can >> level & 1 ? level : 0;
}

// Works out what the nodes of `t` can be. Returns whether that changed.
static bool judge(Tile &t)
{
	const uint16_t levels_before = t.levels;
	const bool mostly_before = t.mostly;
	const int first_before = likeliest(t, t.levels);
	t.judged = t.nodes;
	t.levels = 0;
	std::fill(std::begin(t.weight), std::end(t.weight), 0.f);
	if (!smooth_lighting()) {
		// The level that explains the most nodes a plain one doesn't, then
		// the one that explains the most of the rest
		std::vector<Tile::Count> left;
		for (const Tile::Count &c : t.flat)
			if (c.evidence & FLAT_SURE && !(c.evidence & 1))
				left.push_back(c);
		for (int round = 0; round < 3 && !left.empty(); round++) {
			int best = 0;
			float most = 0;
			unsigned explained = 0;
			for (int e = 1; e < 15; e++) {
				unsigned fit = 0, own = 0;
				for (const Tile::Count &c : left)
					if (c.evidence >> e & 1) {
						fit += c.nodes;
						own += c.evidence >> (16 + e) & 1 ? c.nodes : 0;
					}
				if (fit + 0.5f * own > most) {
					most = fit + 0.5f * own;
					best = e;
					explained = fit;
				}
			}
			if (explained < 1)
				break;
			t.levels |= (uint16_t)(1 << best);
			t.weight[best] = most;
			std::erase_if(left, [best](const Tile::Count &c) { return c.evidence >> best & 1; });
		}
		unsigned lit = 0, plain = 0;
		for (const Tile::Count &c : t.flat) {
			if (c.evidence & 1 || !(c.evidence & FLAT_SURE))
				continue;
			(c.evidence & t.levels ? lit : plain) += c.nodes;
		}
		for (const Tile::Count &c : t.flat)
			if (c.evidence & 1 && c.evidence & FLAT_SURE && !(c.evidence & t.levels))
				plain += c.nodes;
		t.mostly = lit > plain;
	} else {
		unsigned own[16] = {};
		for (const Tile::Count &c : t.smooth)
			for (int e = 1; e < 15; e++)
				own[e] += c.evidence >> (16 + e) & 1 ? c.nodes : 0;
		for (int e = 1; e < 15; e++)
			if (own[e] >= std::max(2.f, 0.02f * t.nodes)) {
				t.levels |= (uint16_t)(1 << e);
				t.weight[e] = (float)own[e];
			}
		unsigned never = 0;
		for (const Tile::Count &c : t.smooth)
			never += c.evidence & t.levels ? 0 : c.nodes;
		const unsigned sides = t.shaded + t.bare;
		const bool dark = sides >= 6 && t.bare < 0.35f * sides, bare = sides >= 6 && t.bare > 0.6f * sides;
		t.mostly = !dark && (bare || never <= 0.1f * t.nodes);
	}
	return t.levels != levels_before || t.mostly != mostly_before || likeliest(t, t.levels) != first_before;
}

// The same for its nodes coloured by param2
static bool judge_dyed(Tile &t)
{
	const unsigned seen = t.dyed_bare + t.dyed_shaded;
	if (seen <= t.dyed_judged + t.dyed_judged / 8)
		return false;
	t.dyed_judged = seen;
	const bool before = t.dyed;
	t.dyed = t.dyed_bare > 2 * t.dyed_shaded;
	return t.dyed != before;
}

// The factor Luanti darkens a plain node's face by (applyFacesShading())
static float face_shade(const float n[3])
{
	const float x = n[0] * n[0], y = n[1] * n[1], z = n[2] * n[2];
	if (n[1] < 0)
		return 0.670820f * x + 0.447213f * y + 0.836660f * z;
	return x > 1e-3f || z > 1e-3f ? 0.670820f * x + y + 0.836660f * z : 1.f;
}

// ---------------------------------------------------------------- pieces

// What a draw puts in one cell with one tile
struct Cell {
	int16_t x, y, z; // world, nodes
	uint8_t kind;    // before the tile's coverage is known (see fill())
	uint8_t area;    // sixteenths of a node's face, up to 255
	uint8_t tint[3]; // the vertices' colour without their light, 255 = none
	uint8_t faces;   // whole faces of the cube: bit per direction (+x -x +y -y +z -z)
	uint8_t loose;   // sixteenths of a face that are not whole faces: slabs, plants...
	bool spill;      // the edge of a mesh whose node is the next one
	bool day;        // the sky's light gets to one of its faces
	uint32_t tile;
	// What the light of its faces allows. Bit e, a level that explains all
	// of them (0: none, a plain node); bit 16 + e, one of them has the least
	// light a node of that level can have. FLAT_SURE is one more bit.
	uint32_t flat, smooth;
	uint8_t own = 0; // coloured by param2: the level it seems to give, 0 if none
};

// The part of the map one draw call holds
struct Key {
	GLuint vbo = 0, ibo = 0;
	uintptr_t offset = 0;
	GLsizei count = 0;
	GLint base_vertex = 0;
	bool operator==(const Key &o) const = default;
};
struct KeyHash {
	size_t operator()(const Key &k) const
	{
		size_t h = k.vbo;
		h = h * 1000003u ^ k.ibo;
		h = h * 1000003u ^ k.offset;
		h = h * 1000003u ^ (size_t)k.count;
		return h * 1000003u ^ (size_t)k.base_vertex;
	}
};

/*
	What a brick holds can't be told from the buffers that exist: Luanti
	joins the small meshes of all the blocks in view in one buffer, made anew
	whenever other blocks come into view, and remakes the mesh of a block
	that changed even behind the camera, but uploads it only when it is next
	in view. So what is read from a buffer is kept brick by brick, whatever
	becomes of the buffer, until the block is next drawn without it: a block
	is drawn whole or not at all.

	The parts are known by a hash of their vertices: a joined buffer made
	anew has mostly parts that were read already.
*/
struct Brick;
struct Part {
	Brick *brick = nullptr;
	uint64_t hash = 0;
	std::vector<Cell> cells; // in order (cell_order())
	std::vector<uint32_t> tiles; // the ones its cells have
	// Whether it holds something of the brick's own block, not just the far
	// end of something in the next one, whose brick is `home`
	bool covers = false;
	uint64_t home = 0;
	bool in_brick = false;
	unsigned seen = 0; // g_epoch when it was last drawn
};
using PartPtr = std::shared_ptr<Part>;

struct Brick {
	uint64_t key = 0;
	std::vector<PartPtr> parts;
	unsigned version = 0; // grows when anything in it changes
	unsigned drawn = 0;   // g_epoch when its block was last drawn
	unsigned mark = 0;    // the rest: commit()
	unsigned count = 0, count_before = 0;
	bool covered = false, added = false;
	double suspect = 0; // since when it is in plain view and not drawn
};
static std::unordered_map<uint64_t, Brick> g_bricks; // its nodes don't move: see Part::brick
static unsigned g_versions = 0;

// What one draw call holds
struct Piece {
	unsigned long long vbo_generation = 0, ibo_generation = 0;
	uint64_t id = 0;
	std::vector<PartPtr> parts;
};
static std::unordered_map<Key, Piece, KeyHash> g_pieces;
static std::unordered_map<GLuint, std::vector<Key>> g_by_buffer; // vertex buffer -> its pieces
static uint64_t g_piece_ids = 0;
static unsigned long long g_frame = 0;

// This frame's draws. An epoch is a run of frames that draw the same
// pieces: nothing has to be looked at again until they change.
static std::vector<Key> g_drawn;
static uint64_t g_drawn_ids = 0, g_drawn_before = 0;
static bool g_incomplete = false; // a piece is still to be read
static unsigned g_epoch = 1;
static std::vector<uint32_t> g_new_evidence; // tiles to judge() again

static uint64_t brick_key(int bx, int by, int bz)
{
	auto part = [](int v) { return (uint64_t)(uint32_t)(v + (1 << 20)) & 0x1FFFFF; };
	return part(bx) << 42 | part(by) << 21 | part(bz);
}

static int floor_div(int a, int b)
{
	return a >= 0 ? a / b : -((-a + b - 1) / b);
}

// ---------------------------------------------------------------- uploads

static bool g_enabled = false;
static unsigned g_look_stamp = 1; // grows when textures are measured
static unsigned g_known_session = 0; // the nodes::session() the grid was begun for
// The grid as the last frame left it
static bool g_last_available = false;
constexpr Vec3 k_nowhere{-1e6f, -1e6f, -1e6f};
static Vec3 g_last_origin = k_nowhere, g_last_size;

// Uploads, until they are read: Luanti uploads a mesh right before drawing it
struct Upload {
	std::vector<unsigned char> bytes;
	unsigned long long frame = 0; // when it was last wanted
	bool read = false;
};
static std::unordered_map<GLuint, Upload> g_uploads;
static size_t g_uploads_bytes = 0;
constexpr size_t k_max_uploads = 128u << 20;

struct Stats {
	unsigned pieces = 0, parts = 0, new_parts = 0, waited = 0, triangles = 0, large = 0;
	unsigned read_back = 0, unreadable = 0, bricks = 0, emptied = 0;
	double cpu_ms = 0, worst_ms = 0, frame_ms = 0;
	unsigned frames = 0;
};
static Stats g_stats;
static double g_stats_time = 0;
static int g_dump_at = 0; // [debug] dump_world, seconds
static std::filesystem::path g_dump_file;
static bool g_dumping = false; // this frame

// Tells of what takes long, in developer mode
struct Watch {
	const char *what;
	double start = uptime();
	~Watch()
	{
		const double ms = (uptime() - start) * 1000;
		if (ms > 8 && developer::enabled())
			log::info("World grid: %.0f ms in one go (%s)", ms, what);
	}
};

struct Timer {
	double start = uptime();
	~Timer()
	{
		double ms = (uptime() - start) * 1000;
		g_stats.cpu_ms += ms;
		g_stats.frame_ms += ms;
	}
};

void init(const std::filesystem::path &ini)
{
	// [debug] dump_world = N: N seconds after the grid first has something,
	// its cells go to logs/world_cells.txt, to compare with the map.
	g_dump_at = ini::get_int(ini, "debug", "dump_world", 0);
	g_dump_file = ini.parent_path() / "logs" / "world_cells.txt";
}

void on_upload(GLenum target, GLsizeiptr size, const void *data, bool partial)
{
	if (!g_enabled || (target != GL_ARRAY_BUFFER_ && target != GL_ELEMENT_ARRAY_BUFFER_) || nodes::available())
		return;
	GLuint buffer = tracker::bound_buffer(target);
	if (!buffer)
		return;
	auto it = g_uploads.find(buffer);
	if (it != g_uploads.end()) {
		g_uploads_bytes -= it->second.bytes.size();
		g_uploads.erase(it);
	}
	// A part of a buffer: its draw reads the whole back (contents())
	if (partial || !data || size <= 0 || g_uploads_bytes + (size_t)size > k_max_uploads)
		return;
	const unsigned char *p = static_cast<const unsigned char *>(data);
	g_uploads.emplace(buffer, Upload{std::vector<unsigned char>(p, p + size), g_frame, false});
	g_uploads_bytes += (size_t)size;
}

// The contents of `buffer`: what was uploaded, or read back from
// the driver (blocks Luanti drew before the pack was switched on)
static const std::vector<unsigned char> *contents(GLuint buffer)
{
	auto it = g_uploads.find(buffer);
	if (it != g_uploads.end()) {
		it->second.read = true;
		return &it->second.bytes;
	}
	if (!gl::GetBufferSubData || (!gl::loaded() && !gl::load()))
		return nullptr;
	GLint previous = 0, size = 0;
	gl::GetIntegerv(GL_COPY_READ_BINDING_, &previous);
	gl::BindBuffer(GL_COPY_READ_BUFFER_, buffer);
	gl::GetBufferParameteriv(GL_COPY_READ_BUFFER_, 0x8764 /* GL_BUFFER_SIZE */, &size);
	std::vector<unsigned char> bytes;
	if (size > 0) {
		bytes.resize((size_t)size);
		gl::GetBufferSubData(GL_COPY_READ_BUFFER_, 0, size, bytes.data());
	}
	gl::BindBuffer(GL_COPY_READ_BUFFER_, (GLuint)previous);
	if (bytes.empty())
		return nullptr;
	g_stats.read_back++;
	g_uploads_bytes += bytes.size();
	return &(g_uploads[buffer] = Upload{std::move(bytes), g_frame, true}).bytes;
}

static void forget_pieces(GLuint vbo)
{
	auto it = g_by_buffer.find(vbo);
	if (it == g_by_buffer.end())
		return;
	for (const Key &key : it->second)
		g_pieces.erase(key);
	g_by_buffer.erase(it);
}

static void add_to_brick(const PartPtr &part)
{
	if (part->in_brick)
		return;
	part->in_brick = true;
	Brick &b = *part->brick;
	b.parts.push_back(part);
	b.version = ++g_versions;
	b.added = true;
}

// What this frame drew is what its bricks hold now, and nothing else. With
// some of it still to be read they keep what they had, too.
static void commit()
{
	const bool same = g_drawn_ids == g_drawn_before;
	if (g_incomplete || same)
		return;
	g_drawn_before = g_drawn_ids;
	g_epoch++;
	static std::vector<Brick *> bricks;
	bricks.clear();
	for (const Key &key : g_drawn) {
		auto it = g_pieces.find(key);
		if (it == g_pieces.end())
			continue;
		for (const PartPtr &part : it->second.parts) {
			if (part->seen == g_epoch)
				continue;
			part->seen = g_epoch;
			Brick &b = *part->brick;
			if (b.mark != g_epoch) {
				b.mark = g_epoch;
				b.count_before = b.count;
				b.count = 0;
				b.covered = false;
				bricks.push_back(&b);
			}
			b.count++;
			b.covered |= part->covers;
			add_to_brick(part);
		}
	}
	for (Brick *b : bricks)
		if (b->covered) {
			const bool check = b->added || b->drawn != g_epoch - 1 || b->count != b->count_before;
			b->drawn = g_epoch;
			b->added = false;
			if (!check)
				continue;
			// What its block no longer has
			const size_t before = b->parts.size();
			std::erase_if(b->parts, [](const PartPtr &part) {
				if (part->seen == g_epoch)
					return false;
				if (!part->covers) {
					auto home = g_bricks.find(part->home);
					if (home != g_bricks.end() && home->second.drawn != g_epoch)
						return false; // the block it is of isn't in view
				}
				part->in_brick = false;
				return true;
			});
			if (b->parts.size() != before)
				b->version = ++g_versions;
		}
}

void on_delete_buffer(GLuint buffer)
{
	if (!g_enabled)
		return;
	auto up = g_uploads.find(buffer);
	if (up != g_uploads.end()) {
		g_uploads_bytes -= up->second.bytes.size();
		g_uploads.erase(up);
	}
	forget_pieces(buffer); // the bricks keep their parts
}

void on_delete_texture(GLuint texture)
{
	if (!g_enabled || !texture)
		return;
	// Its number may come back for another texture: tiles seen from now on
	// are new ones. The cells keep the old tiles, with what is known of them.
	for (auto it = g_tile_ids.begin(); it != g_tile_ids.end();)
		it = (GLuint)(it->first >> 32) == texture ? g_tile_ids.erase(it) : std::next(it);
	for (Tile &t : g_tiles)
		if (t.texture == texture)
			t.texture = 0;
	if (g_measuring.texture == texture)
		g_measuring.texture = 0;
}

void set_enabled(bool on)
{
	if (on == g_enabled)
		return;
	g_enabled = on;
	g_uploads.clear();
	g_uploads_bytes = 0;
	g_pieces.clear();
	g_by_buffer.clear();
	g_drawn.clear();
	g_drawn_ids = g_drawn_before = 0;
	g_new_evidence.clear();
	g_even = g_uneven = 0;
	g_bricks.clear();
	g_tiles.clear();
	g_tile_ids.clear();
	g_look_stamp++;
	g_known_session = 0;
	g_versions++;
	g_last_available = false;
	g_last_origin = k_nowhere; // what the pack's buffers held is of no use
	g_stats = {};
	g_stats_time = 0;
}

// ---------------------------------------------------------------- reading a mesh

struct Vertex {
	float p[3], n[3];
	unsigned char color[4];
	int layer;
};

static Vertex read_vertex(const geometry::Draw &d, const unsigned char *data, size_t index)
{
	const unsigned char *at = data + index * (size_t)d.position.stride;
	Vertex v{};
	std::memcpy(v.p, at + d.position.offset, sizeof v.p);
	if (d.normal.enabled)
		std::memcpy(v.n, at + d.normal.offset, sizeof v.n);
	std::memcpy(v.color, at + d.color.offset, sizeof v.color);
	std::swap(v.color[0], v.color[2]); // blue first: Luanti's shaders turn it around (.bgra)
	if (d.array_texture && d.layer.enabled) {
		if (d.layer.type == 0x1403 /* GL_UNSIGNED_SHORT */) {
			uint16_t l;
			std::memcpy(&l, at + d.layer.offset, sizeof l);
			v.layer = l;
		} else {
			uint32_t l;
			std::memcpy(&l, at + d.layer.offset, sizeof l);
			v.layer = (int)l;
		}
	}
	return v;
}

static int kind_of(const geometry::Draw &d)
{
	switch (d.material) {
	case geometry::MATERIAL_LIQUID: return KIND_LIQUID;
	case geometry::MATERIAL_LIQUID_OPAQUE: return KIND_LIQUID;
	case geometry::MATERIAL_LEAVES: return KIND_LEAVES;
	case geometry::MATERIAL_PLANTS: return KIND_PARTIAL;
	default: return d.transparent ? KIND_TRANSLUCENT : KIND_SOLID;
	}
}

// What the light of a triangle says: Cell::flat and Cell::smooth
struct Evidence {
	uint32_t flat = 0xFFFF & ~FLAT_SURE, smooth = 0xFFFE;
	float brightness = 0; // the middle one, of the vertex colours
	bool colored = false; // by param2 or the node's colour: the light can't be told
	// What isn't the sun's, 0..255, times how bright that colour is; -1: not even
	float artificial = -1;
};

static Evidence evidence_of(const Vertex (&v)[3])
{
	Evidence r;
	int lo = 255, hi = 0, alo = 255, ahi = 0;
	for (const Vertex &q : v) {
		const int most = std::max({q.color[0], q.color[1], q.color[2]});
		const int least = std::min({q.color[0], q.color[1], q.color[2]});
		r.colored |= most - least > 2;
		lo = std::min(lo, most);
		hi = std::max(hi, most);
		alo = std::min(alo, (int)q.color[3]);
		ahi = std::max(ahi, (int)q.color[3]);
	}
	r.brightness = 0.5f * (float)(lo + hi);
	const bool even = lo == hi && ahi - alo <= 1;
	(even ? g_even : g_uneven)++;
	if (g_even + g_uneven > 400000) {
		g_even /= 2; // the player may change the setting
		g_uneven /= 2;
	}
	if (r.colored) {
		if (even)
			r.artificial = 2.f * (float)lo * (1.f - (float)ahi / 255.f);
		return r;
	}
	const float *n = v[0].n;
	const float shade = face_shade(n);
	// The directions of a cube's faces have their answers worked out once
	const int side = shade > 0.999f ? 3 : shade == 0.670820f ? 0 : shade == 0.836660f ? 1 : shade == 0.447213f ? 2 : -1;
	auto plain_value = [](int seen, float by) {
		for (int l = 0; l < 16; l++) {
			const int value = (int)std::lround((float)(k_light.curve[l] / 2) * by);
			if (seen == value || (by < 1 && seen == value + 1))
				return true;
		}
		return false;
	};
	static const auto k_plain = [&] {
		std::array<std::array<bool, 256>, 4> known{};
		const float shades[4] = {0.670820f, 0.836660f, 0.447213f, 1.f};
		for (int s = 0; s < 4; s++)
			for (int value = 0; value < 256; value++)
				known[(size_t)s][(size_t)value] = plain_value(value, shades[s]);
		return known;
	}();
	// Whether a node that gives no light can have this value
	const bool plain = side >= 0 ? k_plain[(size_t)side][(size_t)lo] : plain_value(lo, shade);
	// 2 lo is all the light, and alpha the share of it that is sunlight
	const float all = lo >= 127 ? 255.f : 2.f * (float)lo + 0.5f;
	if (ahi == 0) {
		r.flat = (uint32_t)k_light.fits[lo] | (plain ? 1u : 0u) | FLAT_SURE;
		for (int e = 1; e < 15; e++)
			if (k_light.glow[e] / 2 == lo) {
				r.flat |= 1u << (16 + e);
				if (even && !plain)
					r.smooth |= 1u << (16 + e);
			}
	} else if (alo > 0) {
		const uint32_t fits = k_light.sunlit[std::min(lo, 127)][ahi];
		static int8_t known[3][128][256] = {};
		bool dark;
		if (side == 3) {
			dark = fits & 1;
		} else if (side < 0) {
			dark = k_light.plain_sunlit(lo, ahi, shade);
		} else {
			int8_t &k = known[side][std::min(lo, 127)][ahi];
			if (!k)
				k = k_light.plain_sunlit(lo, ahi, shade) ? 1 : -1;
			dark = k > 0;
		}
		r.flat = (fits & 0x7FFE) | (dark ? 1u : 0u) | FLAT_SURE;
		r.flat |= (uint32_t)k_light.sunlit_own[std::min(lo, 127)][ahi] << 16;
	}
	if (!learning_smooth())
		return r;
	const float artificial = ahi ? all * (1.f - (float)ahi / 255.f) : 2.f * (float)lo;
	if (even && alo > 0) {
		float off_plain = 1e9f;
		for (int l = 0; l < 16; l++)
			off_plain = std::min(off_plain, std::fabs(artificial - (float)k_light.curve[l]));
		for (int e = 3; e < 15; e++)
			if (off_plain > 1.6f && std::fabs(artificial - (float)k_light.glow[e]) <= 1.6f)
				r.smooth |= 1u << (16 + e);
	}
	// Ambient occlusion can take a node below its own light, where it is
	// brighter around it: to 0.46 of what isn't its own
	for (int e = 1; e < 15; e++)
		if (artificial < 0.46f * (float)k_light.curve[e] + 2.5f * (float)e - 2.1f)
			r.smooth &= ~(1u << e);
	return r;
}

// By brick first, so that each brick's cells are together
template <class T> static uint64_t cell_order(const T &r)
{
	auto spread = [](int v) { return (uint64_t)(uint16_t)(v + 32768); };
	const uint64_t x = spread(r.x), y = spread(r.y), z = spread(r.z);
	return (x >> 4) << 52 | (y >> 4) << 40 | (z >> 4) << 28 | (x & 15) << 24 | (y & 15) << 20 | (z & 15) << 16 |
		(r.tile & 0xFFFF);
}

static uint64_t mix(uint64_t h, uint64_t v)
{
	h = (h ^ v) * 0x9E3779B97F4A7C15ull;
	return h ^ h >> 29;
}

// The parts of the mesh `d` draws, into `piece`: known ones as they are, and
// the others read
static bool read_piece(const geometry::Draw &d, const Key &key, Piece &piece)
{
	const std::vector<unsigned char> *vertices = contents(d.vbo);
	if (!vertices || d.position.stride <= 0 || !d.color.enabled)
		return false;
	const size_t stride = (size_t)d.position.stride;
	const size_t vertex_count = vertices->size() / stride;
	for (const tracker::VertexAttrib *a : {&d.position, &d.normal, &d.color, &d.layer})
		if (a->enabled && ((size_t)a->stride != stride || a->offset + 4 > stride))
			return false; // not Luanti's usual layout
	if (d.position.offset + 12 > stride || (d.normal.enabled && d.normal.offset + 12 > stride))
		return false;

	// Blended meshes are drawn with index lists Luanti sorts again as the
	// camera moves, each with a part of the mesh: their vertices are read
	// whole instead, four to a face as Luanti writes them.
	const std::vector<unsigned char> *indices = key.ibo ? contents(key.ibo) : nullptr;
	const size_t index_size = d.index_type == 0x1405 ? 4 : 2;
	size_t triangles;
	if (key.ibo) {
		if (!indices || d.index_offset + (size_t)d.count * index_size > indices->size())
			return false;
		triangles = (size_t)d.count / 3;
	} else {
		triangles = vertex_count / 4 * 2;
	}
	auto index = [&](size_t i) -> size_t {
		if (!key.ibo) {
			static const int quad[6] = {0, 1, 2, 2, 3, 0};
			return i / 6 * 4 + (size_t)quad[i % 6];
		}
		const unsigned char *at = indices->data() + d.index_offset + i * index_size;
		if (index_size == 4) {
			uint32_t v;
			std::memcpy(&v, at, 4);
			return (size_t)((long long)v + d.base_vertex);
		}
		uint16_t v;
		std::memcpy(&v, at, 2);
		return (size_t)((long long)v + d.base_vertex);
	};

	// First, which brick each pair of triangles is in, and a hash of each
	// brick's. This is all that is done with what is known already, so it is
	// kept short: nearly every pair is a quad (0 1 2, 2 3 0) no larger than
	// a node, which is in the brick of its middle.
	struct Local {
		uint64_t key, hash;
		PartPtr part;
		bool known;
	};
	static std::vector<Local> locals;
	static std::unordered_map<uint64_t, uint32_t> local_of;
	static std::vector<uint32_t> brick_of_triangle;
	static std::vector<bool> is_quad; // by pair
	constexpr uint32_t k_none = ~0u;
	locals.clear();
	local_of.clear();
	brick_of_triangle.assign(triangles, k_none);
	is_quad.assign(triangles / 2 + 1, false);
	uint64_t seed = mix(tile_id(d.texture, 0, d.array_texture), (uint64_t)kind_of(d) << 1 | (d.array_texture ? 1 : 0));
	for (int k = 0; k < 16; k++) {
		uint64_t bits;
		std::memcpy(&bits, &d.world.m[k], 8);
		seed = mix(seed, bits);
	}
	const double *const m = d.world.m;
	const bool straight = m[1] == 0 && m[2] == 0 && m[4] == 0 && m[6] == 0 && m[8] == 0 && m[9] == 0;
	int last[3] = {INT32_MIN, 0, 0};
	uint32_t local = k_none;
	const unsigned char *const data = vertices->data();
	const size_t at_p = d.position.offset, at_n = d.normal.offset, at_c = d.color.offset, at_l = d.layer.offset;
	const size_t layer_size = !d.layer.enabled ? 0 : d.layer.type == 0x1403 ? 2 : 4;
	const int kind = kind_of(d);
	const bool liquid = kind == KIND_LIQUID;
	// Sets `local` to the brick of the node at `middle`, behind a face of
	// normal `n`; false if that is nowhere
	auto find_brick = [&](const double middle[3], const float normal[3]) {
		// Luanti gives no normal to the underside of a liquid
		static constexpr float k_down[3] = {0, -1, 0};
		const float *n = liquid && !normal[0] && !normal[1] && !normal[2] ? k_down : normal;
		double centre[3];
		if (straight) {
			for (int k = 0; k < 3; k++)
				centre[k] = middle[k] * m[k * 5] + m[12 + k];
		} else {
			d.world.apply(middle, centre);
		}
		int b[3];
		for (int k = 0; k < 3; k++) {
			const double c = std::floor(centre[k] - 0.02 * n[k] + 0.5);
			if (!(std::fabs(c) <= 32000)) // NaN too
				return false;
			b[k] = (int)c >> 4;
		}
		if (b[0] != last[0] || b[1] != last[1] || b[2] != last[2]) {
			const uint64_t brick = brick_key(b[0], b[1], b[2]);
			auto [it, added] = local_of.try_emplace(brick, (uint32_t)locals.size());
			if (added)
				locals.push_back({brick, seed, nullptr, false});
			local = it->second;
			std::copy(b, b + 3, last);
		}
		return true;
	};
	auto word = [](const unsigned char *at, size_t size) {
		uint64_t v = 0;
		std::memcpy(&v, at, size);
		return v;
	};
	const float node = straight && m[0] != 0 ? (float)(1.01 / std::fabs(m[0])) : 0.f;
	for (size_t t = 0; t < triangles; t++) {
		float n[3] = {}, p[3][3];
		if (t % 2 == 0 && t + 1 < triangles) {
			const size_t q = t * 3, first = index(q);
			if (first + 3 < vertex_count && index(q + 1) == first + 1 && index(q + 2) == first + 2 &&
					index(q + 3) == first + 2 && index(q + 4) == first + 3 && index(q + 5) == first) {
				const unsigned char *const v = data + first * stride, *const o = v + 2 * stride;
				std::memcpy(p[0], v + at_p, 12);
				std::memcpy(p[2], o + at_p, 12);
				if (std::fabs(p[0][0] - p[2][0]) <= node && std::fabs(p[0][1] - p[2][1]) <= node &&
						std::fabs(p[0][2] - p[2][2]) <= node) {
					if (d.normal.enabled)
						std::memcpy(n, v + at_n, 12);
					const double middle[3] = {0.5 * (p[0][0] + p[2][0]), 0.5 * (p[0][1] + p[2][1]),
						0.5 * (p[0][2] + p[2][2])};
					if (find_brick(middle, n)) {
						is_quad[t / 2] = true;
						brick_of_triangle[t] = brick_of_triangle[t + 1] = local;
						uint64_t h = locals[local].hash;
						h = mix(h, word(v + at_p, 8));
						h = mix(h, word(v + at_p + 8, 4) << 32 | word(o + at_p + 8, 4));
						h = mix(h, word(o + at_p, 8));
						h = mix(h, word(v + at_c, 4) << 32 | word(v + stride + at_c, 4));
						h = mix(h, word(o + at_c, 4) << 32 | word(o + stride + at_c, 4));
						if (d.normal.enabled)
							h = mix(h, word(v + at_n, 8) + word(v + at_n + 8, 4) * 0x100000001B3ull);
						locals[local].hash = mix(h, layer_size ? word(v + at_l, layer_size) : 0);
					}
					t++;
					continue;
				}
			}
		}
		const unsigned char *at[3];
		bool ok = true;
		for (size_t i = 0; i < 3; i++) {
			const size_t v = index(t * 3 + i);
			ok &= v < vertex_count;
			at[i] = ok ? data + v * stride : data;
		}
		if (!ok)
			continue;
		if (d.normal.enabled)
			std::memcpy(n, at[0] + at_n, 12);
		double middle[3] = {};
		for (int i = 0; i < 3; i++) {
			std::memcpy(p[i], at[i] + at_p, 12);
			for (int k = 0; k < 3; k++)
				middle[k] += p[i][k] / 3.0;
		}
		if (!find_brick(middle, n))
			continue;
		brick_of_triangle[t] = local;
		uint64_t h = locals[local].hash;
		for (int i = 0; i < 3; i++) {
			h = mix(h, word(at[i] + at_p, 8));
			h = mix(h, word(at[i] + at_p + 8, 4) << 32 | word(at[i] + at_c, 4));
		}
		if (d.normal.enabled)
			h = mix(h, word(at[0] + at_n, 8) + word(at[0] + at_n + 8, 4) * 0x100000001B3ull);
		locals[local].hash = mix(h, layer_size ? word(at[0] + at_l, layer_size) : 0);
	}
	bool any_new = false;
	for (Local &l : locals) {
		Brick &brick = g_bricks[l.key];
		brick.key = l.key;
		for (const PartPtr &part : brick.parts)
			if (part->hash == l.hash)
				l.part = part;
		l.known = l.part != nullptr;
		if (!l.known) {
			l.part = std::make_shared<Part>();
			l.part->brick = &brick;
			l.part->hash = l.hash;
			any_new = true;
			g_stats.new_parts++;
		}
		piece.parts.push_back(l.part);
	}
	g_stats.parts += (unsigned)locals.size();
	if (!any_new)
		return true;

	struct Raw {
		int16_t x, y, z;
		uint8_t face; // direction of a whole cube's face, 255 if it isn't one
		uint8_t tint[3];
		uint32_t tile;
		float area;
		uint32_t local;
		uint8_t side; // 1: faces x, 2: faces z
		uint8_t shade; // bit: one of the four ways Luanti darkens a cube's faces
		bool day;     // brighter from the sky than from lamps
		Evidence light;
	};
	static std::vector<Raw> raw;
	raw.clear();
	for (size_t t = 0; t < triangles; t++) {
		if (brick_of_triangle[t] == k_none || locals[brick_of_triangle[t]].known)
			continue;
		Vertex v[3];
		for (int i = 0; i < 3; i++)
			v[i] = read_vertex(d, data, index(t * 3 + (size_t)i));
		double w[3][3];
		for (int i = 0; i < 3; i++) {
			const double local[3] = {v[i].p[0], v[i].p[1], v[i].p[2]};
			d.world.apply(local, w[i]);
		}
		double e1[3], e2[3], lo[3], hi[3], centre[3];
		for (int k = 0; k < 3; k++) {
			e1[k] = w[1][k] - w[0][k];
			e2[k] = w[2][k] - w[0][k];
			lo[k] = std::min({w[0][k], w[1][k], w[2][k]});
			hi[k] = std::max({w[0][k], w[1][k], w[2][k]});
			// As above: both triangles of a quad are where its middle is
			centre[k] = is_quad[t / 2] ? (w[0][k] + w[2][k]) / 2 : (w[0][k] + w[1][k] + w[2][k]) / 3;
		}
		double cross[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
		double area = 0.5 * std::sqrt(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
		if (!(area > 1e-7) || !std::isfinite(area))
			continue;
		g_stats.triangles++;
		if (std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]}) > 1.6)
			g_stats.large++; // bigger than a node: counted where its middle is

		Raw r{};
		r.area = (float)area;
		r.face = 255;
		// Half of a side of the cube of a node (centres at whole coordinates)
		const float *n = v[0].n;
		static constexpr float k_down[3] = {0, -1, 0}; // as above
		if (liquid && !n[0] && !n[1] && !n[2])
			n = k_down;
		for (int k = 0; k < 3; k++)
			if (std::fabs(n[k]) > 0.99f && hi[k] - lo[k] < 0.01 && area > 0.49 &&
					std::fabs(std::fabs(lo[k] - std::floor(lo[k])) - 0.5) < 0.02)
				r.face = (uint8_t)(k * 2 + (n[k] < 0));
		// The node behind the face, not the one in front
		int at[3];
		for (int k = 0; k < 3; k++)
			at[k] = (int)std::floor(centre[k] - 0.02 * n[k] + 0.5);
		r.x = (int16_t)at[0];
		r.y = (int16_t)at[1];
		r.z = (int16_t)at[2];
		r.tile = tile_id(d.texture, v[0].layer, d.array_texture);
		const int most = std::max({v[0].color[0], v[0].color[1], v[0].color[2]});
		for (int k = 0; k < 3; k++)
			r.tint[k] = most > 8 ? (uint8_t)(v[0].color[k] * 255 / most) : 255;
		r.light = evidence_of(v);
		r.day = v[0].color[3] || v[1].color[3] || v[2].color[3];
		r.side = std::fabs(n[0]) > 0.99f ? 1 : std::fabs(n[2]) > 0.99f ? 2 : 0;
		r.shade = r.side ? r.side : n[1] > 0.99f ? 4 : n[1] < -0.99f ? 8 : 0;
		r.local = brick_of_triangle[t];
		raw.push_back(r);
	}

	std::sort(raw.begin(), raw.end(), [](const Raw &a, const Raw &b) { return cell_order(a) < cell_order(b); });
	float area = 0, face_area[6] = {};
	Evidence light;
	float side_light[3] = {};
	int side_count[3] = {};
	float own_least = 1e9f, own_most = -1, own_seen = 0;
	int own_shades = 0;
	bool day = false;
	for (size_t i = 0; i < raw.size(); i++) {
		const Raw &r = raw[i];
		area += r.area;
		day |= r.day;
		light.flat = (light.flat & r.light.flat & 0x7FFF) | ((light.flat | r.light.flat) & (0xFFFF0000u | FLAT_SURE));
		light.smooth = (light.smooth & r.light.smooth & 0xFFFF) | ((light.smooth | r.light.smooth) & 0xFFFF0000u);
		light.colored |= r.light.colored;
		side_light[r.side] += r.light.brightness;
		side_count[r.side]++;
		if (r.shade && r.light.artificial >= 0) {
			own_least = std::min(own_least, r.light.artificial);
			own_most = std::max(own_most, r.light.artificial);
			own_seen = std::max(own_seen, r.light.brightness);
			own_shades |= r.shade;
		}
		if (r.face < 6)
			face_area[r.face] += r.area;
		if (i + 1 < raw.size() && raw[i + 1].x == r.x && raw[i + 1].y == r.y && raw[i + 1].z == r.z &&
				raw[i + 1].tile == r.tile)
			continue;
		Cell c{r.x, r.y, r.z, (uint8_t)kind, (uint8_t)std::clamp(area * 16.f, 1.f, 255.f),
			{r.tint[0], r.tint[1], r.tint[2]}, 0, 0, false, day, r.tile, light.flat, light.smooth};
		day = false;
		float loose = area;
		for (int f = 0; f < 6; f++) {
			if (face_area[f] > 0.98f) {
				c.faces |= (uint8_t)(1 << f);
				loose -= face_area[f];
			}
			face_area[f] = 0;
		}
		c.loose = (uint8_t)std::clamp(loose * 16.f + 0.5f, 0.f, 255.f);
		area = 0;
		if (light.colored) {
			c.flat = 0x7FFF; // anything, and nothing to learn from
			c.smooth = 0xFFFE;
			// But Luanti darkens the faces of a node that gives no light,
			// each way by another factor. One that does has the same of its
			// own on all. The colour takes some of it: how much isn't known,
			// and a dark one is taken for a weaker lamp.
			if (own_shades && own_least > 20)
				for (int e = 1; e < 15; e++)
					if (std::fabs((float)k_light.glow[e] - own_least) <= std::fabs((float)k_light.glow[c.own] - own_least))
						c.own = (uint8_t)e;
			if (own_shades & (own_shades - 1)) {
				Tile &t = g_tiles[r.tile];
				if (own_least > 20 && own_most - own_least <= 4)
					t.dyed_bare++;
				else if (own_seen > 10)
					t.dyed_shaded++;
			}
		} else {
			Tile &t = g_tiles[r.tile];
			auto count = [](std::vector<Tile::Count> &counts, uint32_t evidence) {
				for (Tile::Count &k : counts)
					if (k.evidence == evidence) {
						k.nodes++;
						return;
					}
				if (counts.size() < 256)
					counts.push_back({evidence, 1});
			};
			if (learning_flat())
				count(t.flat, c.flat);
			if (learning_smooth())
				count(t.smooth, c.smooth);
			t.nodes++;
			if (side_count[1] && side_count[2] && side_light[1] > 12.f * (float)side_count[1] &&
					side_light[2] > 12.f * (float)side_count[2]) {
				const float ratio = side_light[1] / (float)side_count[1] / (side_light[2] / (float)side_count[2]);
				(ratio > 0.905f && ratio < 1.105f ? t.bare : t.shaded)++;
			}
		}
		Part &part = *locals[r.local].part;
		if (std::find(part.tiles.begin(), part.tiles.end(), r.tile) == part.tiles.end()) {
			part.tiles.push_back(r.tile);
			g_new_evidence.push_back(r.tile);
		}
		light = {};
		own_least = 1e9f;
		own_most = -1;
		own_seen = 0;
		own_shades = 0;
		for (int k = 0; k < 3; k++) {
			side_light[k] = 0;
			side_count[k] = 0;
		}
		part.cells.push_back(c);
	}
	auto brick_of = [](int x, int y, int z) {
		return brick_key(floor_div(x, BRICK), floor_div(y, BRICK), floor_div(z, BRICK));
	};
	auto cell_at = [&](int x, int y, int z, uint32_t tile) -> const Cell * {
		auto l = local_of.find(brick_of(x, y, z));
		if (l == local_of.end())
			return nullptr;
		const std::vector<Cell> &cells = locals[l->second].part->cells;
		Cell wanted{};
		wanted.x = (int16_t)x;
		wanted.y = (int16_t)y;
		wanted.z = (int16_t)z;
		wanted.tile = tile;
		const uint64_t o = cell_order(wanted);
		auto it = std::lower_bound(cells.begin(), cells.end(), o,
			[](const Cell &c, uint64_t value) { return cell_order(c) < value; });
		return it != cells.end() && cell_order(*it) == o ? &*it : nullptr;
	};
	for (Local &l : locals) {
		if (l.known)
			continue;
		Part &part = *l.part;
		for (Cell &c : part.cells) {
			if (c.faces) {
				part.covers = true;
				continue;
			}
			// A torch on a wall reaches a little into the wall: what is small
			// beside the same tile in the next node belongs there, and gives
			// no light here. And something that goes on in the next brick may
			// be of either block.
			const bool border = (c.x & 15) % 15 == 0 || (c.y & 15) % 15 == 0 || (c.z & 15) % 15 == 0;
			bool shared = false;
			if (c.area <= 6 || (border && !part.covers))
				for (int n = 0; n < 27; n++) {
					const int dx = n % 3 - 1, dy = n / 3 % 3 - 1, dz = n / 9 - 1;
					if (n == 13)
						continue;
					const Cell *o = cell_at(c.x + dx, c.y + dy, c.z + dz, c.tile);
					if (!o || o->faces)
						continue;
					c.spill |= c.area <= 6 && o->area > c.area * 2 && std::abs(dx) + std::abs(dy) + std::abs(dz) <= 2;
					const uint64_t other = brick_of(o->x, o->y, o->z);
					if (other != l.key) {
						shared = true;
						part.home = other;
					}
				}
			if (!shared && !c.spill)
				part.covers = true;
		}
	}
	return true;
}

static double g_reading_ms = 0; // of this frame
// More while there is much to read, as when a world loads
constexpr double k_reading_least = 1.0, k_reading_most = 10.0;
static double g_reading_limit = k_reading_least;
// When the world appears, what is near is read whatever it takes: better a
// moment more of loading than light that comes in bit by bit
constexpr double k_hurry_seconds = 2.5, k_hurry_reading = 60.0, k_hurry_filling = 30.0;
static double g_hurry_from = -1e9;
static bool g_began = false, g_fresh = false;
// Runs of the passes with `#prisma catchup`: how many since the grid began, and
// how many more than one a frame are still wanted
static float g_age = 0;
static int g_debt = 0;
static bool g_burst = false; // many at once are wanted
static bool g_near_waits = false, g_near_waited = false; // this frame, the last one
static Vec3 g_camera;

static bool hurrying()
{
	return uptime() - g_hurry_from < k_hurry_seconds;
}

// Too far for the grid, for now
static bool is_far(const geometry::Draw &d)
{
	if (!d.has_bounds || !g_last_size.x)
		return false;
	const double camera[3] = {g_camera.x, g_camera.y, g_camera.z};
	const double half[3] = {g_last_size.x * 0.5 + BRICK, g_last_size.y * 0.5 + BRICK, g_last_size.z * 0.5 + BRICK};
	for (int r = 0; r < 3; r++) {
		double low = d.world.m[12 + r], high = low;
		for (int c = 0; c < 3; c++) {
			const double a = d.world.m[c * 4 + r] * d.bounds_min[c], b = d.world.m[c * 4 + r] * d.bounds_max[c];
			low += std::min(a, b);
			high += std::max(a, b);
		}
		if (low > camera[r] + half[r] || high < camera[r] - half[r])
			return true;
	}
	return false;
}

void on_block_draw(const geometry::Draw &d)
{
	if (!g_enabled || !d.vbo || !d.ibo || nodes::available())
		return;
	Key key;
	key.vbo = d.vbo;
	if (!d.transparent) {
		key.ibo = d.ibo;
		key.offset = d.index_offset;
		key.count = d.count;
		key.base_vertex = d.base_vertex;
	}
	auto found = g_pieces.find(key);
	if (found == g_pieces.end() || found->second.vbo_generation != d.vbo_generation ||
			(key.ibo && found->second.ibo_generation != d.ibo_generation)) {
		// Only so much of each frame goes to reading: the rest waits for the
		// next ones
		if (g_pieces.empty() && !hurrying()) {
			g_hurry_from = uptime();
			g_began = true;
		}
		const bool far = is_far(d);
		const double limit = far ? (g_near_waited ? -1.0 : k_reading_least) : hurrying() ? k_hurry_reading : g_reading_limit;
		if (g_reading_ms > limit) {
			// What is far has nothing in the grid that could be missed
			g_incomplete |= !far;
			g_near_waits |= !far;
			g_stats.waited++;
			for (GLuint buffer : {d.vbo, key.ibo})
				if (auto up = g_uploads.find(buffer); up != g_uploads.end())
					up->second.frame = g_frame;
			return;
		}
		Timer timer;
		Watch watch{"reading a mesh"};
		const double start = uptime();
		// Whatever was read from the buffer before its last upload is no more
		if (found != g_pieces.end())
			forget_pieces(d.vbo);
		Piece piece;
		piece.vbo_generation = d.vbo_generation;
		piece.ibo_generation = d.ibo_generation;
		piece.id = mix(++g_piece_ids, 0x51ED27);
		if (!read_piece(d, key, piece))
			g_stats.unreadable++; // kept empty, so it is not tried again every frame
		g_stats.pieces++;
		for (const PartPtr &part : piece.parts)
			add_to_brick(part);
		found = g_pieces.insert_or_assign(key, std::move(piece)).first;
		g_by_buffer[d.vbo].push_back(key);
		g_reading_ms += (uptime() - start) * 1000;
	}
	g_drawn.push_back(key);
	g_drawn_ids += found->second.id;
}

// Bricks far from the grid that no buffer has anything of
static void forget_far(const Vec3 &camera)
{
	if (g_frame % 240)
		return;
	nodes::forget_far(camera);
	auto far = [](uint64_t key, int shift, float at) {
		const int brick = (int)(key >> shift & 0x1FFFFF) - (1 << 20);
		return std::fabs((float)(brick * BRICK) - at) > 320;
	};
	std::erase_if(g_bricks, [&](const auto &item) {
		const Brick &b = item.second;
		return (far(b.key, 42, camera.x) || far(b.key, 21, camera.y) || far(b.key, 0, camera.z)) &&
			std::all_of(b.parts.begin(), b.parts.end(), [](const PartPtr &p) { return p.use_count() == 1; }) &&
			b.mark + 2 < g_epoch;
	});
}

void on_frame_end()
{
	nodes::collect();
	if (!g_enabled)
		return;
	commit();
	// No map at all: the player left the world, and the next may be another
	static int without_map = 0;
	without_map = g_pieces.empty() && !g_incomplete ? without_map + 1 : 0;
	if (without_map > 120 && !g_bricks.empty()) {
		g_bricks.clear();
		g_drawn_before = 0;
	}
	g_drawn.clear();
	g_drawn_ids = 0;
	g_reading_limit = std::clamp(g_reading_limit * (g_near_waits ? 1.3 : 0.9), k_reading_least, k_reading_most);
	g_near_waited = g_near_waits;
	g_near_waits = false;
	g_incomplete = false;
	g_reading_ms = 0;
	for (auto it = g_uploads.begin(); it != g_uploads.end();) {
		if (it->second.read || it->second.frame + 5 < g_frame) {
			g_uploads_bytes -= it->second.bytes.size();
			it = g_uploads.erase(it);
		} else {
			++it;
		}
	}
	g_frame++;
	g_stats.frames++;
	g_stats.worst_ms = std::max(g_stats.worst_ms, g_stats.frame_ms);
	g_stats.frame_ms = 0;
	double now = uptime();
	if (g_stats_time <= 0)
		g_stats_time = now;
	if (!developer::enabled() || now - g_stats_time < 5.0)
		return;
	size_t cells = 0;
	for (const auto &[key, brick] : g_bricks)
		for (const PartPtr &part : brick.parts)
			cells += part->cells.size();
	unsigned lights = 0;
	for (const Tile &t : g_tiles)
		lights += t.levels != 0;
	log::info("World grid: %zu pieces, %zu bricks, %zu cells, %zu tiles (%u give light); in %u frames: %u pieces read "
		"(%u parts, %u new; %u waits; %u triangles, %u large, %u buffers read back, %u unreadable), %u bricks sent, "
		"%u found empty, CPU %.3f ms per frame, worst %.2f ms", g_pieces.size(), g_bricks.size(), cells, g_tiles.size(),
		lights, g_stats.frames, g_stats.pieces, g_stats.parts, g_stats.new_parts, g_stats.waited, g_stats.triangles,
		g_stats.large, g_stats.read_back, g_stats.unreadable, g_stats.bricks, g_stats.emptied,
		g_stats.cpu_ms / std::max(g_stats.frames, 1u), g_stats.worst_ms);
	g_stats = {};
	g_stats_time = now;
}

// ---------------------------------------------------------------- tiles' colours

static GLuint g_vao = 0, g_measure_fbo = 0, g_measure_tex = 0;
static GLuint g_measure_program[2] = {}; // plain, array
static bool g_measure_failed = false;
constexpr int k_measure_w = 256, k_measure_h = 64; // two rows per 256 layers

static const char *const k_measure_vs = R"(#version 150
void main()
{
	vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
	gl_Position = vec4(p, 0.0, 1.0);
}
)";

// Row 2 n: average colour of the opaque texels (square root of linear) and
// how many there are. Row 2 n + 1: colour of the brightest ones, and their
// share. Those with a colour count more than white ones, and the edge less than
// the middle: many lamps have a frame.
static const char *const k_measure_fs = R"(
uniform int uLayers;
out vec4 result;
#ifdef ARRAY
uniform sampler2DArray uTexture;
#define FETCH(uv, l) textureLod(uTexture, vec3(uv, float(l)), 0.0)
#else
uniform sampler2D uTexture;
#define FETCH(uv, l) textureLod(uTexture, uv, 0.0)
#endif
void main()
{
	ivec2 at = ivec2(gl_FragCoord.xy);
	int layer = at.x + at.y / 2 * 256;
	if (layer >= uLayers)
		discard;
	vec3 sum = vec3(0.0), bright = vec3(0.0);
	float opaque = 0.0, seen = 0.0, weight = 0.0;
	for (int y = 0; y < 16; y++)
		for (int x = 0; x < 16; x++) {
			vec4 c = FETCH((vec2(x, y) + 0.5) / 16.0, layer);
			vec3 lin = pow(c.rgb, vec3(2.2));
			float a = step(0.5, c.a);
			float m = max(lin.r, max(lin.g, lin.b));
			float hue = 1.0 - min(lin.r, min(lin.g, lin.b)) / max(m, 1e-4);
			bool edge = min(min(x, y), min(15 - x, 15 - y)) < 2;
			float w = a * m * m * m * (0.2 + smoothstep(0.8, 0.98, hue)) * (edge ? 0.25 : 1.0);
			sum += lin * c.a;
			seen += c.a;
			opaque += a;
			bright += lin * w;
			weight += w;
		}
	vec3 mean = seen > 0.0 ? sum / seen : vec3(0.0);
	result = at.y % 2 == 0 ? vec4(sqrt(mean), opaque / 256.0) :
		vec4(sqrt(weight > 0.0 ? bright / weight : mean), pow(min(weight / 256.0, 1.0), 0.25));
}
)";

static GLuint measure_program(bool array)
{
	GLuint &program = g_measure_program[array];
	if (program || g_measure_failed)
		return program;
	std::string fs = std::string("#version 150\n") + (array ? "#define ARRAY 1\n" : "") + k_measure_fs;
	const char *sources[2] = {k_measure_vs, fs.c_str()};
	GLuint p = gl::CreateProgram();
	for (int i = 0; i < 2; i++) {
		GLuint s = gl::CreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
		gl::ShaderSource(s, 1, &sources[i], nullptr);
		gl::CompileShader(s);
		gl::AttachShader(p, s);
		gl::DeleteShader(s);
	}
	gl::LinkProgram(p);
	GLint linked = 0;
	gl::GetProgramiv(p, GL_LINK_STATUS, &linked);
	if (!linked) {
		log::error("World grid: the shader that measures the textures does not link");
		gl::DeleteProgram(p);
		g_measure_failed = true;
		return 0;
	}
	return program = p;
}

// Averages every layer of `texture`: read_measure() gives the result to its tiles
static void measure_texture(GLuint texture, bool array)
{
	auto give_up = [&] {
		for (Tile &t : g_tiles)
			if (t.texture == texture)
				t.measured = true; // grey
	};
	GLuint program = measure_program(array);
	if (!program || !gl::GetTexLevelParameteriv) {
		give_up();
		return;
	}
	if (!g_vao)
		gl::GenVertexArrays(1, &g_vao);
	const GLenum target = array ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
	gl::ActiveTexture(GL_TEXTURE0);
	if (!g_measure_tex) {
		gl::GenTextures(1, &g_measure_tex);
		gl::BindTexture(GL_TEXTURE_2D, g_measure_tex);
		gl::TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, k_measure_w, k_measure_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
		gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		gl::GenFramebuffers(1, &g_measure_fbo);
		gl::BindFramebuffer(GL_FRAMEBUFFER, g_measure_fbo);
		gl::FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_measure_tex, 0);
	}
	gl::BindFramebuffer(GL_FRAMEBUFFER, g_measure_fbo);
	gl::BindTexture(array ? GL_TEXTURE_2D : GL_TEXTURE_2D_ARRAY, 0);
	gl::BindTexture(target, texture);
	GLint layers = 1;
	if (array)
		gl::GetTexLevelParameteriv(target, 0, GL_TEXTURE_DEPTH_, &layers);
	layers = std::clamp(layers, 0, k_measure_w * k_measure_h / 2);
	if (gl::CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || layers == 0) {
		give_up();
		return;
	}
	const int rows = (layers + k_measure_w - 1) / k_measure_w * 2;
	gl::Viewport(0, 0, k_measure_w, rows);
	gl::ColorMask(1, 1, 1, 1);
	gl::Disable(GL_BLEND);
	gl::Disable(GL_DEPTH_TEST);
	gl::Disable(GL_CULL_FACE);
	gl::Disable(GL_SCISSOR_TEST);
	gl::BindVertexArray(g_vao);
	gl::UseProgram(program);
	gl::Uniform1i(gl::GetUniformLocation(program, "uTexture"), 0);
	gl::Uniform1i(gl::GetUniformLocation(program, "uLayers"), layers);
	gl::DrawArrays(GL_TRIANGLES, 0, 3);
	GLint pack[std::size(k_pack)];
	for (size_t i = 0; i < std::size(k_pack); i++) {
		gl::GetIntegerv(k_pack[i], &pack[i]);
		gl::PixelStorei(k_pack[i], k_pack_plain[i]);
	}
	// SavedState puts the game's buffer back
	if (!g_measuring.pbo) {
		gl::GenBuffers(1, &g_measuring.pbo);
		gl::BindBuffer(GL_PIXEL_PACK_BUFFER, g_measuring.pbo);
		gl::BufferData(GL_PIXEL_PACK_BUFFER, k_measure_w * k_measure_h * 4, nullptr, GL_STREAM_READ);
	}
	gl::BindBuffer(GL_PIXEL_PACK_BUFFER, g_measuring.pbo);
	gl::ReadPixels(0, 0, k_measure_w, rows, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
	gl::BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
	for (size_t i = 0; i < std::size(k_pack); i++)
		gl::PixelStorei(k_pack[i], pack[i]);
	gl::BindTexture(target, 0);
	g_measuring.texture = texture;
	g_measuring.layers = layers;
	g_measuring.rows = rows;
	g_measuring.frame = g_frame;
}

// The result, once it is there. Returns whether tiles got their colours.
static bool read_measure()
{
	if (!g_measuring.rows || (g_measuring.frame + 5 > g_frame && !hurrying()))
		return false;
	const GLuint texture = g_measuring.texture;
	const int layers = g_measuring.layers;
	std::vector<unsigned char> px((size_t)k_measure_w * (size_t)g_measuring.rows * 4);
	g_measuring.rows = 0;
	gl::BindBuffer(GL_PIXEL_PACK_BUFFER, g_measuring.pbo);
	const void *mapped = gl::MapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)px.size(), GL_MAP_READ_BIT);
	if (mapped) {
		std::memcpy(px.data(), mapped, px.size());
		gl::UnmapBuffer(GL_PIXEL_PACK_BUFFER);
	}
	gl::BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
	if (!mapped || !texture)
		return false;
	auto square = [](unsigned char c) { return (c / 255.f) * (c / 255.f); };
	for (Tile &t : g_tiles) {
		if (t.texture != texture)
			continue;
		t.measured = true;
		if (t.layer >= layers)
			continue;
		const unsigned char *mean = &px[(size_t)(t.layer / k_measure_w * 2 * k_measure_w + t.layer % k_measure_w) * 4];
		const unsigned char *bright = mean + k_measure_w * 4;
		for (int k = 0; k < 3; k++) {
			t.albedo[k] = square(mean[k]);
			t.glow[k] = square(bright[k]);
		}
		t.coverage = mean[3] / 255.f;
		t.strength = std::pow(bright[3] / 255.f, 4.f);
	}
	return true;
}

// ---------------------------------------------------------------- the grid

static GLuint g_tex = 0, g_light_tex = 0, g_surface_tex = 0, g_skin_tex = 0;
static int g_w = 0, g_h = 0;
// The brick each part of the textures holds, and its version. The textures
// wrap around: a brick keeps its place while the camera moves.
struct Slot {
	uint64_t brick = ~0ull;
	unsigned version = 0;
	uint64_t content = 0; // hash of what was sent
	std::vector<Lamp> lamps;
};
static std::vector<Slot> g_slots;
static std::vector<uint8_t> g_kinds; // the kinds of the cells, laid out like the textures

std::filesystem::path dump_file(const std::string &buffer)
{
	return g_dumping ? g_dump_file.parent_path() / ("world_buffer_" + buffer + ".bin") : std::filesystem::path();
}

GLuint texture()
{
	return g_tex;
}

GLuint light_texture()
{
	return g_light_tex;
}

GLuint surface_texture()
{
	return g_surface_tex;
}

GLuint skin_texture()
{
	return g_skin_tex;
}

// A hash of what goes to the textures for a brick
static uint64_t hash(uint64_t content, const unsigned char *bytes, size_t size)
{
	for (size_t i = 0; i < size; i += 8) {
		uint64_t eight;
		std::memcpy(&eight, bytes + i, 8);
		content = (content ^ eight) * 1099511628211ull;
		content ^= content >> 32;
	}
	return content;
}
constexpr uint64_t k_hash = 1469598103934665603ull;

static uint64_t g_nothing = 0; // the hash of a brick with nothing in it

// Empties the grid in one go: brick by brick it takes a while
static void clear_grid()
{
	const std::vector<unsigned char> zeros((size_t)g_w * (size_t)g_h * (size_t)g_w * 4);
	for (GLuint t : {g_tex, g_light_tex}) {
		gl::BindTexture(GL_TEXTURE_3D_, t);
		gl::TexSubImage3D(GL_TEXTURE_3D_, 0, 0, 0, 0, g_w, g_h, g_w, GL_RGBA, GL_UNSIGNED_BYTE, zeros.data());
	}
	gl::BindTexture(GL_TEXTURE_3D_, g_surface_tex);
	gl::TexSubImage3D(GL_TEXTURE_3D_, 0, 0, 0, 0, g_w, g_h, g_w, GL_RED, GL_UNSIGNED_BYTE, zeros.data());
	gl::BindTexture(GL_TEXTURE_3D_, g_skin_tex);
	gl::TexSubImage3D(GL_TEXTURE_3D_, 0, 0, 0, 0, g_w, g_h, g_w, GL_RG, GL_UNSIGNED_BYTE, zeros.data());
	Slot empty;
	empty.content = g_nothing = hash(k_hash, zeros.data(), BRICK_CELLS * 11);
	std::fill(g_slots.begin(), g_slots.end(), empty);
	std::fill(g_kinds.begin(), g_kinds.end(), (uint8_t)0);
}

static bool targets(const Request &r)
{
	if (g_tex && g_w == r.width && g_h == r.height)
		return true;
	if (!gl::TexImage3D || !gl::TexSubImage3D) {
		static bool warned = false;
		if (!warned)
			log::error("World grid: the driver has no 3D textures");
		warned = true;
		return false;
	}
	for (GLuint *t : {&g_tex, &g_light_tex, &g_surface_tex, &g_skin_tex}) {
		if (*t)
			gl::DeleteTextures(1, t);
		gl::GenTextures(1, t);
		gl::BindTexture(GL_TEXTURE_3D_, *t);
		const GLenum format = t == &g_surface_tex ? GL_RED : t == &g_skin_tex ? GL_RG : GL_RGBA;
		gl::TexImage3D(GL_TEXTURE_3D_, 0, format == GL_RED ? GL_R8 : format == GL_RG ? GL_RG8 : GL_RGBA8, r.width,
			r.height, r.width, 0, format, GL_UNSIGNED_BYTE, nullptr);
		gl::TexParameteri(GL_TEXTURE_3D_, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		gl::TexParameteri(GL_TEXTURE_3D_, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		for (GLenum wrap : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R_})
			gl::TexParameteri(GL_TEXTURE_3D_, wrap, GL_REPEAT_);
	}
	g_w = r.width;
	g_h = r.height;
	g_slots.assign((size_t)(g_w / BRICK) * (size_t)(g_h / BRICK) * (size_t)(g_w / BRICK), Slot{});
	g_kinds.assign((size_t)g_w * (size_t)g_h * (size_t)g_w, 0);
	restart();
	log::info("World grid: %dx%dx%d nodes around the camera", g_w, g_h, g_w);
	return true;
}

// What one node ends up as, from everything drawn in it
struct Node {
	float rgb[3] = {}, area = 0;
	float solid_area = 0, clear_area = 0; // of its area, by the tiles' coverage
	float loose = 0; // of its area, not whole faces
	uint8_t kind = 0, faces = 0, surface = 0;
	bool ends = false; // a liquid, with something else right below it
	uint16_t skin = 0;
	int level = 0;
	float glow[3] = {};
	float shine[3] = {}, shining = 0; // the same of all its faces, by their strength
};

static std::array<Node, BRICK_CELLS> g_nodes;
static bool g_dark; // no light from the sky gets to anything drawn in the brick

// The average colours of a node: the palette dyes one part of them
struct Look {
	unsigned stamp = 0;
	struct Color {
		float own[3] = {}, dyed[3] = {};
	};
	Color sides[6], all, glow;
};
static std::vector<Look> g_looks;

static const Look &look_of(uint16_t id, const nodes::Definition &d)
{
	if (g_looks.size() < 65536)
		g_looks.resize(65536);
	Look &look = g_looks[id];
	if (look.stamp == g_look_stamp)
		return look;
	look = {};
	look.stamp = g_look_stamp;
	auto linear = [](uint8_t c) { return c / 255.f * (c / 255.f); };
	float shining = 0;
	auto add = [&](Look::Color &color, const nodes::Tile &tile, const float rgb[3], float share) {
		const bool dyed = d.dyed && !tile.has_color;
		const uint8_t *tint = tile.has_color ? tile.color : d.color;
		for (int k = 0; k < 3; k++)
			(dyed ? color.dyed : color.own)[k] += rgb[k] * share * (dyed ? 1.f : linear(tint[k]));
	};
	auto find = [](const nodes::Tile &tile) -> const Tile * {
		const nodes::Place place = nodes::place_of(tile);
		return place.texture ? &g_tiles[tile_id(place.texture, place.layer, place.array)] : nullptr;
	};
	// Luanti's: top, bottom, right, left, back, front
	static constexpr int k_tile[6] = {2, 3, 0, 1, 4, 5};
	for (int side = 0; side < 6; side++) {
		const nodes::Tile &base = d.tiles[k_tile[side]], &over = d.overlay[k_tile[side]];
		const Tile *b = find(base);
		const Tile base_tile = b ? *b : Tile{}; // a copy: find() may move them
		const Tile *o = over.name.empty() ? nullptr : find(over);
		const float covered = o && o->measured ? o->coverage : 0.f;
		add(look.sides[side], base, base_tile.albedo, 1 - covered);
		if (covered > 0)
			add(look.sides[side], over, o->albedo, covered);
		for (int k = 0; k < 3; k++) {
			look.all.own[k] += look.sides[side].own[k] / 6;
			look.all.dyed[k] += look.sides[side].dyed[k] / 6;
		}
		if (d.light && b) {
			add(look.glow, base, base_tile.glow, base_tile.strength);
			shining += base_tile.strength;
		}
		if (d.light && o) {
			add(look.glow, over, o->glow, o->strength);
			shining += o->strength;
		}
	}
	if (const Tile *s = d.special.name.empty() || d.kind == KIND_LIQUID ? nullptr : find(d.special); s && d.light) {
		add(look.glow, d.special, s->glow, s->strength);
		shining += s->strength;
	}
	for (int k = 0; k < 3; k++) {
		look.glow.own[k] = shining > 1e-6f ? look.glow.own[k] / shining : d.light ? 1.f : 0.f;
		look.glow.dyed[k] = shining > 1e-6f ? look.glow.dyed[k] / shining : 0.f;
	}
	return look;
}

static void fill_known(int bx, int by, int bz)
{
	const nodes::Block *block = nodes::block(bx, by, bz);
	if (!block)
		return;
	g_dark = block->dark;
	const nodes::Block *below = nullptr;
	bool looked = false;
	uint16_t last = 0;
	const nodes::Definition *d = &nodes::definition(0);
	for (int i = 0; i < BRICK_CELLS; i++) {
		const uint16_t id = block->id((size_t)i);
		if (id != last) {
			last = id;
			d = &nodes::definition(id);
		}
		if (d->kind == KIND_EMPTY && !d->light)
			continue;
		Node &n = g_nodes[(size_t)i];
		n.kind = d->kind;
		n.level = d->light;
		n.area = 1;
		const uint8_t shown = block->shown.empty() ? 0 : block->shown[(size_t)i];
		if (d->liquid) {
			uint16_t under = nodes::ID_NOTHING;
			if (i / BRICK % BRICK > 0) {
				under = block->id((size_t)(i - BRICK));
			} else {
				if (!looked)
					below = nodes::block(bx, by - 1, bz);
				looked = true;
				if (below)
					under = below->id((size_t)(i + BRICK * (BRICK - 1)));
			}
			const nodes::Definition &u = nodes::definition(under);
			n.ends = under != nodes::ID_NOTHING && !u.liquid && !u.opaque;
		}
		if (!shown && !d->light) {
			for (float &c : n.rgb)
				c = 0.1f;
			continue;
		}
		n.surface = d->surface;
		const uint8_t param2 = block->param2.empty() ? 0 : block->param2[(size_t)i];
		if (d->kind != KIND_EMPTY && d->skinned)
			n.skin = nodes::skin_of(id, param2);
		const Look &look = look_of(id, *d);
		float dye[3] = {1, 1, 1};
		if (d->dyed)
			if (const uint32_t *palette = nodes::palette(d->palette)) {
				const uint32_t c = palette[param2];
				for (int k = 0; k < 3; k++) {
					const float v = (float)(c >> (16 - 8 * k) & 255) / 255.f;
					dye[k] = v * v;
				}
			}
		float weight = 0;
		if (!d->turn && d->kind != KIND_PARTIAL)
			for (int side = 0; side < 6; side++)
				if (shown >> side & 1) {
					weight++;
					for (int k = 0; k < 3; k++)
						n.rgb[k] += look.sides[side].own[k] + look.sides[side].dyed[k] * dye[k];
				}
		for (int k = 0; k < 3; k++) {
			n.rgb[k] = weight > 0 ? n.rgb[k] / weight : look.all.own[k] + look.all.dyed[k] * dye[k];
			n.glow[k] = look.glow.own[k] + look.glow.dyed[k] * dye[k];
		}
	}
}

static void fill(uint64_t key)
{
	g_nodes.fill(Node{});
	g_dark = false;
	if (nodes::available()) {
		auto part = [&](int shift) { return (int)(key >> shift & 0x1FFFFF) - (1 << 20); };
		fill_known(part(42), part(21), part(0));
		return;
	}
	auto it = g_bricks.find(key);
	if (it == g_bricks.end())
		return;
	bool any = false, day = false;
	for (const PartPtr &part : it->second.parts) {
		for (const Cell &c : part->cells) {
			any = true;
			day |= c.day;
			const Tile &t = g_tiles[c.tile];
			Node &n = g_nodes[(size_t)((c.z & 15) * BRICK * BRICK + (c.y & 15) * BRICK + (c.x & 15))];
			const float area = c.area / 16.f;
			for (int k = 0; k < 3; k++) {
				float tint = c.tint[k] / 255.f;
				n.rgb[k] += t.albedo[k] * tint * tint * area;
			}
			n.area += area;
			(t.coverage > 0.6f ? n.solid_area : n.clear_area) += area;
			n.faces |= c.faces;
			n.loose += c.loose / 16.f;
			// Liquids and glass around or inside other things give way to them
			auto rank = [](int kind) { return kind == KIND_LIQUID ? 1 : kind == KIND_TRANSLUCENT ? 2 : 3; };
			if (!n.kind || rank(c.kind) > rank(n.kind))
				n.kind = c.kind;
			int level = c.spill ? 0 : light_level(t, c.flat, c.smooth);
			if (!c.spill && t.dyed)
				level = std::max(level, (int)c.own);
			if (!c.spill)
				for (int k = 0; k < 3; k++) {
					float tint = c.tint[k] / 255.f;
					n.shine[k] += t.glow[k] * tint * tint * t.strength * area;
					n.shining += t.strength * area / 3;
				}
			if (level > n.level) {
				n.level = level;
				for (int k = 0; k < 3; k++) {
					float tint = c.tint[k] / 255.f;
					n.glow[k] = t.glow[k] * tint * tint;
				}
			}
		}
	}
	// The colour of a lamp is that of all its faces together: a furnace's fire
	// is on one, and the others are dark stone
	for (Node &n : g_nodes)
		if (n.level && n.shining > 1e-6f)
			for (int k = 0; k < 3; k++)
				n.glow[k] = n.shine[k] / n.shining;
	g_dark = any && !day;
	for (Node &n : g_nodes)
		if (n.kind == KIND_SOLID) {
			const bool clear = n.clear_area > n.solid_area;
			if (!n.faces || n.loose > 0.1f)
				n.kind = n.faces && !clear ? KIND_SLAB : KIND_PARTIAL;
			else if (clear)
				n.kind = KIND_TRANSLUCENT; // glass: holes with a frame
		}
}

static unsigned char to_byte(float linear)
{
	return (unsigned char)(std::sqrt(std::clamp(linear, 0.f, 1.f)) * 255.f + 0.5f);
}

static int wrap(int b, int count)
{
	return b - floor_div(b, count) * count;
}

static void send(uint64_t key, int bx, int by, int bz, Slot &slot)
{
	static std::array<unsigned char, BRICK_CELLS * 4> color, light;
	static std::array<unsigned char, BRICK_CELLS> surface;
	static std::array<unsigned char, BRICK_CELLS * 2> skin;
	fill(key);
	for (size_t i = 0; i < g_nodes.size(); i++) {
		const Node &n = g_nodes[i];
		for (int k = 0; k < 3; k++) {
			color[i * 4 + (size_t)k] = n.area > 0 ? to_byte(n.rgb[k] / n.area) : 0;
			light[i * 4 + (size_t)k] = to_byte(n.glow[k]);
		}
		// A liquid is drawn from below only where it ends (face 3: -y)
		const bool ends = n.ends || (n.kind == KIND_LIQUID && (n.faces & 8));
		surface[i] = n.surface;
		skin[i * 2] = (unsigned char)n.skin;
		skin[i * 2 + 1] = (unsigned char)(n.skin >> 8);
		color[i * 4 + 3] = (unsigned char)(n.kind | (ends ? 64 : 0) | (g_dark ? 128 : 0));
		light[i * 4 + 3] = (unsigned char)(n.level * 17);
	}
	uint64_t content = hash(hash(k_hash, color.data(), color.size()), light.data(), light.size());
	content = hash(hash(content, surface.data(), surface.size()), skin.data(), skin.size());
	const bool same = slot.content == content;
	slot.brick = key;
	slot.content = content;
	if (same)
		return;
	slot.lamps.clear();
	for (int i = 0; i < BRICK_CELLS && slot.lamps.size() < 256; i++) {
		const Node &n = g_nodes[(size_t)i];
		if (n.level && n.kind != KIND_EMPTY && n.kind != KIND_LIQUID)
			slot.lamps.push_back({bx * BRICK + i % BRICK, by * BRICK + i / BRICK % BRICK, bz * BRICK + i / (BRICK * BRICK), n.level});
	}
	const int x = wrap(bx, g_w / BRICK) * BRICK, y = wrap(by, g_h / BRICK) * BRICK, z = wrap(bz, g_w / BRICK) * BRICK;
	for (int i = 0; i < BRICK_CELLS; i++)
		g_kinds[(size_t)(((z + i / (BRICK * BRICK)) * g_h + y + i / BRICK % BRICK) * g_w + x + i % BRICK)] =
			g_nodes[(size_t)i].kind;
	gl::BindTexture(GL_TEXTURE_3D_, g_tex);
	gl::TexSubImage3D(GL_TEXTURE_3D_, 0, x, y, z, BRICK, BRICK, BRICK, GL_RGBA, GL_UNSIGNED_BYTE, color.data());
	gl::BindTexture(GL_TEXTURE_3D_, g_light_tex);
	gl::TexSubImage3D(GL_TEXTURE_3D_, 0, x, y, z, BRICK, BRICK, BRICK, GL_RGBA, GL_UNSIGNED_BYTE, light.data());
	gl::BindTexture(GL_TEXTURE_3D_, g_surface_tex);
	gl::TexSubImage3D(GL_TEXTURE_3D_, 0, x, y, z, BRICK, BRICK, BRICK, GL_RED, GL_UNSIGNED_BYTE, surface.data());
	gl::BindTexture(GL_TEXTURE_3D_, g_skin_tex);
	gl::TexSubImage3D(GL_TEXTURE_3D_, 0, x, y, z, BRICK, BRICK, BRICK, GL_RG, GL_UNSIGNED_BYTE, skin.data());
	g_stats.bricks++;
}

void lamps_near(const Vec3 &place, float reach, std::vector<Lamp> &out)
{
	out.clear();
	if (!g_last_available || g_slots.empty())
		return;
	const int nx = g_w / BRICK, ny = g_h / BRICK;
	auto brick = [](float v) { return floor_div((int)std::floor(v + 0.5f), BRICK); };
	for (int z = brick(place.z - reach); z <= brick(place.z + reach); z++)
		for (int y = brick(place.y - reach); y <= brick(place.y + reach); y++)
			for (int x = brick(place.x - reach); x <= brick(place.x + reach); x++) {
				const Slot &slot = g_slots[(size_t)((wrap(z, nx) * ny + wrap(y, ny)) * nx + wrap(x, nx))];
				if (slot.brick != brick_key(x, y, z))
					continue;
				for (const Lamp &l : slot.lamps)
					if ((Vec3{(float)l.x, (float)l.y, (float)l.z} - place).length() < reach)
						out.push_back(l);
			}
}

bool open_way(const Vec3 &lamp, const Vec3 &place)
{
	const Vec3 way = place - lamp;
	const int steps = (int)std::ceil(way.length() * 4);
	auto node = [](float v) { return (int)std::floor(v + 0.5f); };
	const int own[3] = {node(lamp.x), node(lamp.y), node(lamp.z)};
	for (int i = 1; i < steps; i++) {
		const Vec3 at = lamp + way * ((float)i / (float)steps);
		const int x = node(at.x), y = node(at.y), z = node(at.z);
		if ((x != own[0] || y != own[1] || z != own[2]) &&
				g_kinds[(size_t)((wrap(z, g_w) * g_h + wrap(y, g_h)) * g_w + wrap(x, g_w))] == KIND_SOLID)
			return false;
	}
	return true;
}

// Every node of the grid that isn't empty: x y z kind level r g b, and the
// tiles with what they were told by
static void dump(int ox, int oy, int oz)
{
	std::ofstream out(g_dump_file, std::ios::binary);
	char line[200];
	std::snprintf(line, sizeof line, "grid %d %d %d %d %d\n", ox, oy, oz, g_w, g_h);
	out << line;
	for (int bz = 0; bz < g_w / BRICK; bz++)
		for (int by = 0; by < g_h / BRICK; by++)
			for (int bx = 0; bx < g_w / BRICK; bx++) {
				const int x0 = ox + bx * BRICK, y0 = oy + by * BRICK, z0 = oz + bz * BRICK;
				fill(brick_key(floor_div(x0, BRICK), floor_div(y0, BRICK), floor_div(z0, BRICK)));
				for (int i = 0; i < BRICK_CELLS; i++) {
					const Node &n = g_nodes[(size_t)i];
					if (!n.kind && !n.level)
						continue;
					std::snprintf(line, sizeof line, "cell %d %d %d %d %d %d %d %d %d %d %d %d %s\n", x0 + i % BRICK,
						y0 + i / BRICK % BRICK, z0 + i / (BRICK * BRICK), n.kind, n.level, to_byte(n.rgb[0] / std::max(n.area, 1e-6f)),
						to_byte(n.rgb[1] / std::max(n.area, 1e-6f)), to_byte(n.rgb[2] / std::max(n.area, 1e-6f)), n.faces, to_byte(n.glow[0]),
						to_byte(n.glow[1]), to_byte(n.glow[2]), nodes::k_surface_names[n.surface]);
					out << line;
				}
			}
	for (const Tile &t : g_tiles) {
		std::snprintf(line, sizeof line, "tile %u %d levels %x mostly %d nodes %u bare %u shaded %u coverage %.2f "
			"albedo %d %d %d glow %d %d %d dyed %d (%u %u)\n", t.texture, t.layer, t.levels, t.mostly, t.nodes, t.bare, t.shaded,
			t.coverage, to_byte(t.albedo[0]), to_byte(t.albedo[1]), to_byte(t.albedo[2]), to_byte(t.glow[0]),
			to_byte(t.glow[1]), to_byte(t.glow[2]), t.dyed, t.dyed_bare, t.dyed_shaded);
		out << line;
	}
	if (gl::GetTexImage) { // and what the graphics card has of it
		std::vector<unsigned char> texels((size_t)g_w * (size_t)g_h * (size_t)g_w * 4);
		gl::BindTexture(GL_TEXTURE_3D_, g_tex);
		gl::GetTexImage(GL_TEXTURE_3D_, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
		std::ofstream(g_dump_file.parent_path() / "world_buffer_grid.bin", std::ios::binary)
			.write(reinterpret_cast<const char *>(texels.data()), (std::streamsize)texels.size());
	}
	log::info("World grid written to %s", to_utf8(g_dump_file).c_str());
}

// Whether the camera sees the brick of `cell` in a straight line to it, near
// and well inside the screen: Luanti would be drawing it
static bool in_plain_view(const GameState &s, const Cell &cell)
{
	const float d[3] = {cell.x - s.camera_pos.x, cell.y - s.camera_pos.y, cell.z - s.camera_pos.z};
	const float distance = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
	if (distance < 2 || distance > std::min(56.f, s.fog_distance * 0.5f))
		return false;
	const Mat4 clip = s.proj * s.view;
	float p[4];
	for (int r = 0; r < 4; r++)
		p[r] = clip.at(r, 0) * d[0] + clip.at(r, 1) * d[1] + clip.at(r, 2) * d[2] + clip.at(r, 3);
	if (p[3] <= 0 || std::fabs(p[0]) > 0.8f * p[3] || std::fabs(p[1]) > 0.8f * p[3])
		return false;
	auto node = [](float v) { return (int)std::floor(v + 0.5f); };
	const int own[3] = {node(s.camera_pos.x), node(s.camera_pos.y), node(s.camera_pos.z)};
	for (float t = 0; t < distance; t += 0.2f) {
		const float f = t / distance;
		const int x = node(s.camera_pos.x + d[0] * f), y = node(s.camera_pos.y + d[1] * f),
			z = node(s.camera_pos.z + d[2] * f);
		if (floor_div(x, BRICK) == floor_div(cell.x, BRICK) && floor_div(y, BRICK) == floor_div(cell.y, BRICK) &&
				floor_div(z, BRICK) == floor_div(cell.z, BRICK))
			return true;
		if (x == own[0] && y == own[1] && z == own[2])
			continue;
		if (g_kinds[(size_t)((wrap(z, g_w) * g_h + wrap(y, g_h)) * g_w + wrap(x, g_w))] != KIND_EMPTY)
			return false;
	}
	return true;
}

// Nothing is drawn for a block that lost its last node, so nothing says so:
// it is one that isn't drawn though it is in plain view. A few bricks a frame.
static void find_emptied(const GameState &s, int bx0, int by0, int bz0)
{
	if (nodes::available())
		return;
	static size_t turn = 0;
	const int nx = g_w / BRICK, ny = g_h / BRICK;
	const double now = uptime();
	for (int n = 0; n < 24; n++) {
		const size_t i = turn++ % g_slots.size();
		const uint64_t key = brick_key(bx0 + (int)(i % (size_t)nx), by0 + (int)(i / (size_t)nx % (size_t)ny),
			bz0 + (int)(i / (size_t)(nx * ny)));
		auto it = g_bricks.find(key);
		if (it == g_bricks.end())
			continue;
		Brick &brick = it->second;
		const Cell *cell = nullptr;
		if (brick.drawn != g_epoch)
			for (const PartPtr &part : brick.parts)
				if (part->covers && !part->cells.empty())
					cell = &part->cells[turn * 7919 % part->cells.size()];
		// While something near waits to be read, not all that is drawn is known
		if (!cell || g_near_waits || g_near_waited || !in_plain_view(s, *cell)) {
			brick.suspect = 0;
		} else if (brick.suspect <= 0) {
			brick.suspect = now;
		} else if (now - brick.suspect > 0.7) {
			brick.suspect = 0;
			std::erase_if(brick.parts, [](const PartPtr &part) {
				part->in_brick = !part->covers;
				return part->covers;
			});
			brick.version = ++g_versions;
			g_stats.emptied++;
		}
	}
}

void restart()
{
	g_hurry_from = uptime();
	g_began = true;
}

void previous_world(GameState &s)
{
	s.world_available = g_last_available && g_enabled;
	s.world_origin = s.prev_world_origin = g_last_origin;
	s.world_size = g_last_size;
	s.world_age = g_age;
}

void render(const Request &request, GameState &s)
{
	s.world_available = g_last_available = false;
	g_dumping = false;
	if (!request.world || !g_enabled)
		return;
	Timer timer;
	gl::ActiveTexture(GL_TEXTURE0);
	GLint previous = 0;
	gl::GetIntegerv(GL_TEXTURE_BINDING_3D_, &previous);
	if (!targets(request)) {
		gl::BindTexture(GL_TEXTURE_3D_, (GLuint)previous);
		return;
	}

	forget_far(s.camera_pos);
	const bool known = nodes::available();
	if (known) {
		static bool waiting = false;
		if (g_known_session != nodes::session()) {
			g_known_session = nodes::session();
			waiting = true;
			g_looks.clear();
			g_look_stamp++;
			nodes::forget_skins();
			for (Slot &slot : g_slots)
				slot.version = ~0u;
		}
		if (waiting && nodes::newest() != 0 &&
				nodes::block((int)std::floor(s.camera_pos.x / BRICK), (int)std::floor(s.camera_pos.y / BRICK),
					(int)std::floor(s.camera_pos.z / BRICK))) {
			waiting = false;
			g_hurry_from = uptime();
			g_began = true;
		}
	}

	// Tiles from textures not seen before, one texture at a time. Their cells
	// are grey until then.
	bool measured = false;
	// In a hurry they are waited for
	for (int k = hurrying() ? 16 : 1; k > 0; k--) {
		{
			Watch watch{"reading a texture's colours"};
			measured |= read_measure();
		}
		if (g_measuring.rows)
			break;
		for (const Tile &t : g_tiles)
			if (!t.measured && t.texture) {
				Watch watch{"measuring a texture"};
				measure_texture(t.texture, t.array);
				break;
			}
		if (!g_measuring.rows)
			break;
	}
	static std::vector<bool> changed;
	changed.assign(g_tiles.size(), measured);
	bool any = measured;
	const bool smooth = smooth_lighting();
	static bool smooth_before = false;
	if (smooth != smooth_before)
		for (uint32_t t = 0; t < g_tiles.size(); t++) {
			g_tiles[t].judged = 0;
			g_new_evidence.push_back(t);
		}
	smooth_before = smooth;
	std::erase_if(g_new_evidence, [&](uint32_t i) {
		Tile &t = g_tiles[i];
		// Again only once there is something to add to what it knew
		if (t.nodes > t.judged + t.judged / 8 && judge(t))
			any = changed[i] = true;
		if (judge_dyed(t))
			any = changed[i] = true;
		return true;
	});
	if (measured && known) {
		g_look_stamp++;
		for (Slot &slot : g_slots)
			slot.version = ~0u;
	}
	if (any)
		// A tile's light or colour is now known, or known better: again
		// every brick that has it
		for (auto &[key, brick] : g_bricks)
			for (const PartPtr &part : brick.parts)
				if (std::any_of(part->tiles.begin(), part->tiles.end(), [&](uint32_t i) { return changed[i]; })) {
					brick.version = ++g_versions;
					break;
				}

	GLint unpack[std::size(k_unpack)], unpack_buffer = 0;
	gl::GetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING_, &unpack_buffer);
	gl::BindBuffer(GL_PIXEL_UNPACK_BUFFER_, 0);
	for (size_t i = 0; i < std::size(k_unpack); i++) {
		gl::GetIntegerv(k_unpack[i], &unpack[i]);
		gl::PixelStorei(k_unpack[i], k_unpack_plain[i]);
	}

	const int nx = g_w / BRICK, ny = g_h / BRICK, nz = nx;
	auto first = [](float cam, int count) { return floor_div((int)std::floor(cam + 0.5f) + BRICK / 2, BRICK) - count / 2; };
	const int bx0 = first(s.camera_pos.x, nx), by0 = first(s.camera_pos.y, ny), bz0 = first(s.camera_pos.z, nz);
	// Taken elsewhere: nothing of the grid is of use
	auto jumped = [](int brick, float before, float size) { return std::fabs((float)(brick * BRICK) - before) >= size * 0.5f; };
	if (g_last_size.x > 0 && (jumped(bx0, g_last_origin.x, g_last_size.x) || jumped(by0, g_last_origin.y, g_last_size.y) ||
				jumped(bz0, g_last_origin.z, g_last_size.z))) {
		g_hurry_from = uptime();
		g_began = true;
	}
	if (g_began)
		clear_grid();
	g_camera = s.camera_pos;
	g_fresh = false;
	Watch watch{"filling bricks"};
	find_emptied(s, bx0, by0, bz0);
	struct Work {
		int distance, x, y, z;
		uint64_t key;
		Slot *slot;
		unsigned version;
	};
	static std::vector<Work> work;
	work.clear();
	for (int z = bz0; z < bz0 + nz; z++)
		for (int y = by0; y < by0 + ny; y++)
			for (int x = bx0; x < bx0 + nx; x++) {
				Slot &slot = g_slots[(size_t)((wrap(z, nz) * ny + wrap(y, ny)) * nx + wrap(x, nx))];
				const uint64_t key = brick_key(x, y, z);
				unsigned version = 0;
				if (known) {
					const nodes::Block *block = nodes::block(x, y, z);
					version = block ? block->version : 0;
				} else if (auto it = g_bricks.find(key); it != g_bricks.end()) {
					version = it->second.version;
				}
				if (slot.brick == key && slot.version == version)
					continue;
				if (!version && slot.content == g_nothing) {
					// Nothing before and nothing now: most of a big grid is
					// so, and would keep the others waiting
					slot.brick = key;
					slot.version = 0;
					continue;
				}
				const int dx = 2 * (x - bx0) + 1 - nx, dy = 2 * (y - by0) + 1 - ny, dz = 2 * (z - bz0) + 1 - nz;
				work.push_back({dx * dx + dy * dy + dz * dz, x, y, z, key, &slot, version});
			}
	// The nearest first, and only so much of each frame
	constexpr int k_near = 27; // about 40 nodes
	std::sort(work.begin(), work.end(), [](const Work &a, const Work &b) { return a.distance < b.distance; });
	const double filling = uptime();
	static double last_frame = 0;
	const double frame_ms = std::min((filling - last_frame) * 1000, 200.0);
	last_frame = filling;
	// More of a long frame, where nobody notices it
	const double k_ms_to_fill = hurrying() ? k_hurry_filling : std::max(g_near_waited ? 3.0 : 1.0, frame_ms * 0.05);
	size_t sent = 0;
	for (; sent < work.size() && (uptime() - filling) * 1000 < k_ms_to_fill; sent++) {
		const size_t i = sent;
		// Within 40 nodes, where there was nothing yet
		g_fresh |= work[i].version && (work[i].slot->brick != work[i].key || !work[i].slot->version) && work[i].distance <= k_near;
		send(work[i].key, work[i].x, work[i].y, work[i].z, *work[i].slot);
		work[i].slot->version = work[i].version;
	}

	nodes::draw_skins();
	for (size_t i = 0; i < std::size(k_unpack); i++)
		gl::PixelStorei(k_unpack[i], unpack[i]);
	gl::BindBuffer(GL_PIXEL_UNPACK_BUFFER_, (GLuint)unpack_buffer);
	gl::BindTexture(GL_TEXTURE_3D_, (GLuint)previous);

	s.world_available = true;
	s.world_origin = {(float)(bx0 * BRICK), (float)(by0 * BRICK), (float)(bz0 * BRICK)};
	s.world_size = {(float)g_w, (float)g_h, (float)g_w};
	s.prev_world_origin = g_last_origin;
	g_last_origin = s.world_origin;
	g_last_size = s.world_size;

	if (g_began) {
		g_began = false;
		g_age = 0;
		g_burst = true;
	}
	if (g_fresh)
		g_burst = true;
	// Nothing before what is near is there; then, all at once
	const bool waits = g_near_waited || std::any_of(work.begin() + (ptrdiff_t)sent, work.end(),
		[](const Work &w) { return w.distance <= k_near && w.version; });
	static double last_burst = 0;
	int more = std::min(g_debt, 7);
	if (g_burst && !waits && (g_age == 0 || uptime() - last_burst > 0.15)) {
		g_burst = false;
		if (hurrying()) {
			more = 63;
			g_debt = 42;
			last_burst = uptime();
		} else {
			g_debt = 70; // nobody should notice it while playing
		}
	}
	if (more != 63)
		g_debt -= more;
	g_age = std::min(g_age + 1.f + (float)more, 1e6f);
	s.world_age = g_age;
	static unsigned turn = 0;
	s.world_runs = 1 + more;
	s.world_turn = (int)(turn & 0xFFFFFF);
	turn += 1 + (unsigned)more;
	g_last_available = true;

	static double since = -1;
	if (since < 0 && (known ? nodes::newest() != 0 : !g_pieces.empty()))
		since = uptime();
	if (g_dump_at > 0 && since >= 0 && uptime() - since >= g_dump_at) {
		g_dump_at = 0;
		g_dumping = true;
		dump(bx0 * BRICK, by0 * BRICK, bz0 * BRICK);
	}
}

} // namespace prisma::voxels
