// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/nodes/nodes.hpp"
#include "core/nodes/relief.hpp"
#include "core/dev/developer.hpp"
#include "core/hooks/glapi.hpp"
#include "core/nodes/surfaces.hpp"
#include "core/platform/platform.hpp"
#include "core/render/voxels.hpp"
#include "common/log.hpp"
#include "common/util.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_map>

namespace prisma::nodes {

const char *const k_surface_names[SURFACE_COUNT] = {"unknown", "stone", "wood", "metal", "glass", "earth", "grass",
	"sand", "snow", "ice", "cloth", "foliage", "water", "lava", "gem"};

constexpr uint16_t ID_UNKNOWN = 125, ID_AIR = 126, ID_IGNORE = 127;

// Luanti's nodedef.h
enum DrawType : uint8_t {
	NORMAL, AIRLIKE, LIQUID, FLOWINGLIQUID, GLASSLIKE, ALLFACES, ALLFACES_OPTIONAL, TORCHLIKE, SIGNLIKE, PLANTLIKE,
	FENCELIKE, RAILLIKE, NODEBOX, GLASSLIKE_FRAMED, FIRELIKE, GLASSLIKE_FRAMED_OPTIONAL, MESH, PLANTLIKE_ROOTED
};
enum Param2 : uint8_t {
	P2_FACEDIR = 3, P2_WALLMOUNTED = 4, P2_COLOR = 8, P2_COLORED_FACEDIR = 9, P2_COLORED_WALLMOUNTED = 10,
	P2_COLORED_DEGROTATE = 12, P2_4DIR = 13, P2_COLORED_4DIR = 14
};
constexpr uint8_t ALPHA_OPAQUE = 2;

// ---------------------------------------------------------------- definitions

static std::vector<Definition> g_definitions;
static unsigned g_session = 0;
static std::thread::id g_reader; // the thread that reads the definitions: the client's
static bool g_hooked = false;
static std::filesystem::path g_log_dir;

// Read by the mesh threads: Luanti stops them while the definitions change
enum Prop : uint8_t {
	PROP_OPAQUE = 1,
	PROP_HAS_LIGHT = 2, // param1 is light
};
static std::array<uint8_t, 65536> g_props{};

struct Reader {
	const unsigned char *at, *end;
	bool ok = true;

	const unsigned char *take(size_t n)
	{
		static constexpr unsigned char zeros[16] = {};
		if ((size_t)(end - at) < n) {
			ok = false;
			at = end;
			return n <= sizeof zeros ? zeros : nullptr;
		}
		at += n;
		return at - n;
	}
	uint8_t u8() { return *take(1); }
	uint16_t u16()
	{
		const unsigned char *p = take(2);
		return (uint16_t)(p[0] << 8 | p[1]);
	}
	uint32_t u32()
	{
		const unsigned char *p = take(4);
		return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
	}
	float f32()
	{
		const uint32_t bits = u32();
		float f;
		std::memcpy(&f, &bits, 4);
		return f;
	}
	std::string_view bytes(size_t n)
	{
		const unsigned char *p = take(n);
		return ok ? std::string_view(reinterpret_cast<const char *>(p), n) : std::string_view();
	}
	std::string_view string16() { return bytes(u16()); }
};

// TileDef::deSerialize()
static Tile read_tile(Reader &r)
{
	Tile t;
	r.u8(); // version
	t.name = r.string16();
	const uint8_t animation = r.u8();
	if (animation == 1) // vertical frames
		r.take(8);
	else if (animation == 2) // a sheet
		r.take(6);
	t.animated = animation == 1 || animation == 2;
	const uint16_t flags = r.u16();
	t.has_color = flags & 8;
	if (t.has_color)
		for (uint8_t &c : t.color)
			c = r.u8();
	const uint8_t scale = flags & 16 ? r.u8() : 0;
	t.aligned = flags & 32 && r.u8() == 1;
	t.spans = t.aligned && scale ? scale : 1;
	return t;
}

struct Box {
	float low[3], high[3];
};

struct Boxes {
	bool regular = true;
	std::vector<Box> fixed;
};

// NodeBox::deSerialize()
static Boxes read_boxes(Reader &r)
{
	constexpr float BS = 10;
	auto box = [&] {
		Box b{};
		for (float &v : b.low)
			v = r.f32() / BS;
		for (float &v : b.high)
			v = r.f32() / BS;
		return b;
	};
	Boxes out;
	r.u8(); // version
	const uint8_t type = r.u8();
	out.regular = type == 0 || type > 4;
	if (type == 1 || type == 3) { // fixed, leveled
		for (int n = r.u16(); n > 0 && r.ok; n--)
			out.fixed.push_back(box());
	} else if (type == 2) { // wallmounted: top, bottom, side
		for (int i = 0; i < 3; i++)
			box();
	} else if (type == 4) { // connected: the fixed ones, and what each neighbour adds
		for (int n = r.u16(); n > 0 && r.ok; n--)
			out.fixed.push_back(box());
		for (int list = 0; list < 14; list++)
			for (int n = r.u16(); n > 0 && r.ok; n--)
				box();
	}
	return out;
}

static uint8_t sides_of(const Boxes &boxes)
{
	if (boxes.regular)
		return 63;
	uint8_t sides = 0;
	for (const Box &b : boxes.fixed)
		for (int f = 0; f < 6; f++) {
			const int k = f / 2;
			bool whole = f % 2 ? b.low[k] < -0.49f : b.high[k] > 0.49f;
			for (int o = 0; o < 3; o++)
				whole &= o == k || (b.low[o] < -0.49f && b.high[o] > 0.49f);
			sides |= (uint8_t)(whole << f);
		}
	return sides;
}

static bool whole_cube(const Boxes &boxes)
{
	return boxes.regular || std::any_of(boxes.fixed.begin(), boxes.fixed.end(), [](const Box &b) {
		return b.low[0] < -0.49f && b.low[1] < -0.49f && b.low[2] < -0.49f && b.high[0] > 0.49f && b.high[1] > 0.49f &&
			b.high[2] > 0.49f;
	});
}

// ContentFeatures::deSerialize()
static bool read_definition(Reader &r, Definition &d, uint8_t &props)
{
	if (r.u8() < 13)
		return false;
	d.name = r.string16();
	std::vector<std::pair<std::string_view, int>> groups;
	for (int n = r.u16(); n > 0 && r.ok; n--) {
		std::string_view group = r.string16();
		groups.emplace_back(group, (int16_t)r.u16());
	}
	const bool has_light = r.u8() == 1;
	const uint8_t param2 = r.u8();
	d.drawtype = r.u8();
	r.string16(); // mesh
	r.f32();      // visual scale
	if (r.u8() != 6)
		return false;
	for (Tile &t : d.tiles)
		t = read_tile(r);
	for (Tile &t : d.overlay)
		t = read_tile(r);
	if (r.u8() != 6)
		return false;
	for (int i = 0; i < 6; i++) {
		Tile t = read_tile(r);
		if (i == 0)
			d.special = std::move(t);
	}
	const bool clear = r.u8() != 255;
	for (uint8_t &c : d.color)
		c = r.u8();
	d.palette = r.string16();
	r.take(2); // waving, connect sides
	for (int n = r.u16(); n > 0 && r.ok; n--)
		r.u16();
	r.take(5); // post effect colour, level
	const bool light_goes_through = r.u8();
	r.u8(); // sunlight propagates
	d.light = std::min<uint8_t>(r.u8(), 14);
	r.take(6); // ground content, walkable, pointable, diggable, climbable, buildable to
	r.take(5); // rightclickable, damage
	const bool flows = r.u8() != 0;
	r.string16();
	r.string16();
	r.take(5); // viscosity, renewable, range, drowning, floodable
	const Boxes shape = read_boxes(r);
	read_boxes(r);
	const Boxes collision = read_boxes(r);
	std::string_view sounds[3]; // footstep, dig, dug
	for (std::string_view &s : sounds) {
		s = r.string16();
		r.take(12); // gain, pitch, fade
	}
	if (!r.ok)
		return false;
	r.take(2); // legacy directions
	r.string16();
	r.u8(); // highest level
	uint8_t alpha = r.u8();
	if (!r.ok) // an old server
		alpha = clear ? 0 : ALPHA_OPAQUE;
	const bool solid = alpha == ALPHA_OPAQUE;

	d.known = true;
	d.liquid = flows && (d.drawtype == LIQUID || d.drawtype == FLOWINGLIQUID);
	d.turn = param2 == P2_FACEDIR || param2 == P2_COLORED_FACEDIR ? TURN_FACEDIR :
		param2 == P2_4DIR || param2 == P2_COLORED_4DIR ? TURN_4DIR :
		param2 == P2_WALLMOUNTED || param2 == P2_COLORED_WALLMOUNTED ? TURN_WALL : TURN_NONE;
	d.skinned = d.drawtype != MESH && d.turn != TURN_WALL;
	d.dyed = (param2 == P2_COLOR || param2 == P2_COLORED_FACEDIR || param2 == P2_COLORED_WALLMOUNTED ||
		param2 == P2_COLORED_DEGROTATE || param2 == P2_COLORED_4DIR) && !d.palette.empty();
	switch (d.drawtype) {
	case NORMAL:
		d.kind = solid ? voxels::KIND_SOLID : voxels::KIND_TRANSLUCENT;
		d.sides = 63;
		break;
	case AIRLIKE: d.kind = voxels::KIND_EMPTY; break;
	case LIQUID:
	case FLOWINGLIQUID:
		// Some games draw their ice as a liquid
		d.kind = d.liquid ? voxels::KIND_LIQUID : solid ? voxels::KIND_SOLID : voxels::KIND_TRANSLUCENT;
		if (!d.liquid)
			d.sides = 63;
		break;
	case GLASSLIKE:
	case GLASSLIKE_FRAMED:
	case GLASSLIKE_FRAMED_OPTIONAL:
		d.kind = voxels::KIND_TRANSLUCENT;
		d.sides = 63;
		break;
	case ALLFACES:
	case ALLFACES_OPTIONAL:
		d.kind = voxels::KIND_LEAVES;
		d.sides = 63;
		break;
	case PLANTLIKE_ROOTED:
		d.kind = voxels::KIND_SOLID;
		d.sides = 63;
		break;
	case NODEBOX:
	case MESH: {
		// The shape of a mesh isn't in its definition: the collision box is close
		const Boxes &boxes = d.drawtype == MESH ? collision : shape;
		const bool cube = whole_cube(boxes) && (d.drawtype == NODEBOX || !light_goes_through);
		d.sides = d.drawtype == MESH && boxes.regular && light_goes_through ? 0 : sides_of(boxes);
		d.kind = cube ? (solid ? voxels::KIND_SOLID : voxels::KIND_TRANSLUCENT) :
			d.sides && solid ? voxels::KIND_SLAB : voxels::KIND_PARTIAL;
		break;
	}
	default: d.kind = voxels::KIND_PARTIAL;
	}
	d.opaque = d.kind == voxels::KIND_SOLID && d.drawtype != MESH;
	d.surface = guess_surface({d.name, sounds[0], sounds[2].empty() ? sounds[1] : sounds[2], groups, d.kind});
	props = (uint8_t)((d.opaque ? PROP_OPAQUE : 0) | (has_light ? PROP_HAS_LIGHT : 0));
	if (developer::enabled()) {
		d.sound = sounds[0];
		for (const auto &[group, value] : groups)
			d.groups += std::string(d.groups.empty() ? "" : " ") + std::string(group) + "=" + std::to_string(value);
	}
	return true;
}

static void forget_blocks();
static void find_tile_surfaces();

// NodeDefManager::deSerialize(), of what the server sent
static void read_definitions(const std::string &data)
{
	Reader all{reinterpret_cast<const unsigned char *>(data.data()),
		reinterpret_cast<const unsigned char *>(data.data()) + data.size()};
	all.u8(); // version
	const int count = all.u16();
	std::string_view list = all.bytes(all.u32());
	Reader r{reinterpret_cast<const unsigned char *>(list.data()),
		reinterpret_cast<const unsigned char *>(list.data()) + list.size()};
	std::vector<Definition> definitions(65536);
	std::array<uint8_t, 65536> props{};
	auto builtin = [&](uint16_t id, const char *name, uint8_t kind, uint8_t p) {
		definitions[id].known = true;
		definitions[id].name = name;
		definitions[id].kind = kind;
		definitions[id].opaque = p & PROP_OPAQUE;
		props[id] = p;
	};
	int read = 0, bad = 0, lights = 0, unknown = 0;
	for (int n = 0; n < count && r.ok; n++) {
		const uint16_t id = r.u16();
		std::string_view one = r.string16();
		Reader o{reinterpret_cast<const unsigned char *>(one.data()),
			reinterpret_cast<const unsigned char *>(one.data()) + one.size()};
		Definition d;
		uint8_t p = 0;
		if (!r.ok || !read_definition(o, d, p)) {
			bad++;
			continue;
		}
		lights += d.light > 0;
		unknown += d.surface == SURFACE_UNKNOWN && d.kind != voxels::KIND_EMPTY;
		definitions[id] = std::move(d);
		props[id] = p;
		read++;
	}
	builtin(ID_UNKNOWN, "unknown", voxels::KIND_SOLID, PROP_OPAQUE);
	builtin(ID_AIR, "air", voxels::KIND_EMPTY, PROP_HAS_LIGHT);
	builtin(ID_IGNORE, "ignore", voxels::KIND_EMPTY, 0);
	if (!read || bad > read) {
		log::error("Nodes: the definitions the server sent can't be read (%d of %d): the world grid is worked out from "
			"what Luanti draws", read, count);
		g_definitions.clear();
		return;
	}
	g_definitions = std::move(definitions);
	g_reader = std::this_thread::get_id();
	g_props = props;
	forget_blocks();
	find_tile_surfaces();
	g_session++;
	log::info("Nodes: %d definitions (%d unreadable), %d give light, %d of an unknown material", read, bad, lights,
		unknown);
	if (!developer::enabled())
		return;
	static const char *const kinds[] = {"empty", "solid", "partial", "leaves", "translucent", "liquid", "slab"};
	std::ofstream out(g_log_dir / "nodes.txt", std::ios::binary);
	for (size_t id = 0; id < g_definitions.size(); id++) {
		const Definition &d = g_definitions[id];
		if (d.known)
			out << id << '\t' << d.name << '\t' << kinds[d.kind] << '\t' << k_surface_names[d.surface] << '\t' << (int)d.light
				<< '\t' << (int)d.sides << '\t' << (int)d.drawtype << '\t' << d.sound << '\t' << d.groups << '\t' << d.tiles[0].name
				<< '\t' << d.palette << '\n';
	}
}

const Definition &definition(uint16_t id)
{
	static const Definition none;
	return id < g_definitions.size() ? g_definitions[id] : none;
}

static std::atomic<bool> g_bad_layout = false;

bool available()
{
	return g_hooked && !g_definitions.empty() && !g_bad_layout;
}

unsigned session()
{
	return g_session;
}

// ---------------------------------------------------------------- textures

// libc++'s layout
static std::string_view luanti_string(const void *string)
{
	const auto *p = static_cast<const unsigned char *>(string);
	if (!(p[0] & 1))
		return {reinterpret_cast<const char *>(p + 1), (size_t)(p[0] >> 1)};
	size_t size;
	const char *text;
	std::memcpy(&size, p + 8, 8);
	std::memcpy(&text, p + 16, 8);
	return {text, size};
}
constexpr size_t STRING_SIZE = 24;

struct LuantiVector {
	const unsigned char *begin, *end, *capacity;
};

static std::unordered_map<std::string, Place> g_places, g_first_frames;
static std::unordered_map<std::string, std::vector<uint32_t>> g_palettes;

static std::unordered_map<std::string, Surface> g_tile_surfaces;
static std::unordered_map<std::string, uint8_t> g_tile_spans;
struct Row {
	int base = 0;
	std::vector<std::string> names;
};
static std::unordered_map<GLuint, Row> g_rows;
static std::vector<uint8_t> g_surfaces;
static bool g_surfaces_changed = false;
constexpr size_t k_most_surfaces = SURFACE_WIDTH * 256;

// Without what Luanti adds to the name in the definition
static std::string_view tile_name(std::string_view name)
{
	for (bool again = true; again;) {
		again = false;
		for (std::string_view end : {std::string_view("^[applyfiltersformesh"), std::string_view("^[noalpha")})
			if (name.ends_with(end)) {
				name.remove_suffix(end.size());
				again = true;
			}
	}
	for (std::string_view frame : {std::string_view("^[verticalframe:"), std::string_view("^[sheet:")}) {
		const size_t at = name.rfind(frame);
		if (at != std::string_view::npos && name.find('^', at + 1) == std::string_view::npos)
			return name.substr(0, at);
	}
	return name;
}

static Surface surface_of(const std::string &texture)
{
	auto it = g_tile_surfaces.find(std::string(tile_name(texture)));
	return it == g_tile_surfaces.end() ? SURFACE_UNKNOWN : it->second;
}

// Nodes share tiles: each is of what most of its nodes are made of
static void find_tile_surfaces()
{
	std::unordered_map<std::string, std::array<float, SURFACE_COUNT>> votes;
	g_tile_spans.clear();
	for (const Definition &d : g_definitions) {
		for (int i = 0; i < 6 && d.known; i++)
			for (const Tile *t : {&d.tiles[i], &d.overlay[i]})
				if (t->spans > 1)
					g_tile_spans[t->name] = t->spans;
		if (!d.known || d.surface == SURFACE_UNKNOWN)
			continue;
		auto vote = [&](const Tile &t, float weight) {
			if (!t.name.empty())
				votes[t.name][d.surface] += weight;
		};
		const bool covered = d.surface == SURFACE_GRASS || d.surface == SURFACE_SNOW;
		for (int i = 0; i < 6; i++) {
			vote(d.tiles[i], covered && i ? 0.05f : i ? 0.2f : 1.f);
			vote(d.overlay[i], covered && i ? 0.05f : i ? 0.2f : 1.f);
		}
		vote(d.special, 1.f);
	}
	g_tile_surfaces.clear();
	for (const auto &[name, weights] : votes)
		g_tile_surfaces[name] = (Surface)(std::max_element(weights.begin(), weights.end()) - weights.begin());
	for (const auto &[texture, row] : g_rows)
		for (size_t i = 0; i < row.names.size(); i++)
			g_surfaces[(size_t)row.base + i] = surface_of(row.names[i]);
	g_surfaces_changed = true;
}

static void add_texture(GLuint texture, std::vector<std::string> names, bool array)
{
	on_delete_texture(texture);
	for (size_t i = 0; i < names.size(); i++) {
		const Place place{texture, (int)i, array};
		g_places[names[i]] = place;
		const std::string &n = names[i];
		if (n.find("^[verticalframe:") != std::string::npos || n.find("^[sheet:") != std::string::npos) {
			const std::string_view tile = tile_name(n);
			std::string_view frame = std::string_view(n).substr(tile.size());
			// "^[verticalframe:16:0", "^[sheet:4x4:0,0"
			const size_t colon = frame.rfind(':', frame.find("^[applyfilters"));
			if (colon != std::string_view::npos && frame.substr(colon + 1, 1) == "0" && (frame.size() == colon + 2 ||
					frame[colon + 2] == '^' || frame.substr(colon + 2, 2) == ",0"))
				g_first_frames[std::string(tile)] = place;
		}
	}
	if (g_surfaces.size() + names.size() > k_most_surfaces)
		return;
	Row row{(int)g_surfaces.size(), std::move(names)};
	for (const std::string &n : row.names)
		g_surfaces.push_back(surface_of(n));
	g_surfaces_changed = true;
	g_rows[texture] = std::move(row);
}

void on_delete_texture(GLuint texture)
{
	forget_relief(texture);
	auto row = g_rows.find(texture);
	if (row == g_rows.end())
		return;
	g_rows.erase(row);
	std::erase_if(g_places, [&](const auto &item) { return item.second.texture == texture; });
	std::erase_if(g_first_frames, [&](const auto &item) { return item.second.texture == texture; });
	if (g_rows.empty())
		g_surfaces.clear();
}

static thread_local const LuantiVector *g_making_array = nullptr;
static thread_local const void *g_making = nullptr;

void on_new_texture(GLuint texture)
{
	if (!g_hooked || !texture)
		return;
	std::vector<std::string> names;
	if (g_making_array)
		for (const unsigned char *at = g_making_array->begin; at < g_making_array->end; at += STRING_SIZE)
			names.emplace_back(luanti_string(at));
	else if (g_making)
		names.emplace_back(luanti_string(g_making));
	if (names.empty())
		return;
	const bool array = names.size() > 1; // of one image, Luanti makes a plain texture
	add_texture(texture, std::move(names), array);
}

Place place_of(const Tile &tile)
{
	if (tile.name.empty())
		return {};
	if (tile.animated) {
		auto it = g_first_frames.find(tile.name);
		if (it != g_first_frames.end())
			return it->second;
	}
	for (const char *end : {"", "^[applyfiltersformesh", "^[noalpha", "^[noalpha^[applyfiltersformesh"}) {
		auto it = g_places.find(tile.name + end);
		if (it != g_places.end())
			return it->second;
	}
	return {};
}

std::string texture_name(GLuint texture)
{
	auto row = g_rows.find(texture);
	return row == g_rows.end() || row->second.names.empty() ? std::string() : std::string(tile_name(row->second.names[0]));
}

int spans_of(GLuint texture, int layer)
{
	auto row = g_rows.find(texture);
	if (row == g_rows.end() || layer >= (int)row->second.names.size())
		return 1;
	auto it = g_tile_spans.find(std::string(tile_name(row->second.names[(size_t)layer])));
	return it == g_tile_spans.end() ? 1 : it->second;
}

const uint32_t *palette(const std::string &name)
{
	auto it = g_palettes.find(name);
	return it == g_palettes.end() ? nullptr : it->second.data();
}

int surface_base(GLuint texture)
{
	auto it = g_rows.find(texture);
	return it == g_rows.end() ? -1 : it->second.base;
}

GLuint surface_texture()
{
	static GLuint texture = 0;
	if (texture && !g_surfaces_changed)
		return texture;
	g_surfaces_changed = false;
	std::vector<uint8_t> texels(k_most_surfaces);
	std::copy(g_surfaces.begin(), g_surfaces.end(), texels.begin());
	if (!texture)
		gl::GenTextures(1, &texture);
	gl::BindTexture(GL_TEXTURE_2D, texture);
	gl::TexImage2D(GL_TEXTURE_2D, 0, GL_R8, SURFACE_WIDTH, (GLsizei)(k_most_surfaces / SURFACE_WIDTH), 0, GL_RED,
		GL_UNSIGNED_BYTE, texels.data());
	for (GLenum filter : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER})
		gl::TexParameteri(GL_TEXTURE_2D, filter, GL_NEAREST);
	return texture;
}

// ---------------------------------------------------------------- map blocks

constexpr int SIDE = 16, NODES = SIDE * SIDE * SIDE;

static std::mutex g_mutex;
static std::vector<std::unique_ptr<Block>> g_arrived;
static std::unordered_map<uint64_t, std::unique_ptr<Block>> g_blocks;
static unsigned g_versions = 0;

static uint64_t block_key(int x, int y, int z)
{
	auto part = [](int v) { return (uint64_t)(uint32_t)(v + (1 << 20)) & 0x1FFFFF; };
	return part(x) << 42 | part(y) << 21 | part(z);
}

static void forget_blocks()
{
	std::lock_guard lock(g_mutex);
	g_arrived.clear();
	g_blocks.clear();
	g_versions++;
}

// The start of Luanti's MeshMakeData: the nodes of the mesh and one block more all around
struct MeshData {
	const void *vtable;
	int16_t low[3], high[3];
	int32_t extent[3];
	const unsigned char *nodes; // MapNode: param0 (2 bytes), param1, param2
	const unsigned char *flags; // 1: nothing is known of the node
	int16_t block[3];
	uint16_t side; // nodes
};
static_assert(offsetof(MeshData, nodes) == 0x20 && offsetof(MeshData, block) == 0x30);

static std::unique_ptr<Block> read_block(const MeshData &m, int bx, int by, int bz)
{
	const int row = m.extent[0], layer = m.extent[0] * m.extent[1];
	const int first = (bz * SIDE - m.low[2]) * layer + (by * SIDE - m.low[1]) * row + bx * SIDE - m.low[0];
	const int beside[6] = {1, -1, row, -row, layer, -layer};
	auto id_at = [&](int i) {
		uint16_t id;
		std::memcpy(&id, m.nodes + (size_t)i * 4, 2);
		return id;
	};
	if (m.flags[first] & 1)
		return nullptr;
	auto block = std::make_unique<Block>();
	block->x = bx;
	block->y = by;
	block->z = bz;
	block->ids.resize(NODES);
	block->param2.resize(NODES);
	block->shown.resize(NODES);
	bool same = true, plain = true, hidden = true, day = false;
	for (int n = 0; n < NODES; n++) {
		const int at = first + (n >> 8) * layer + (n >> 4 & 15) * row + (n & 15);
		const uint16_t id = id_at(at);
		const uint8_t light = m.nodes[(size_t)at * 4 + 2], param2 = m.nodes[(size_t)at * 4 + 3];
		block->ids[(size_t)n] = id;
		block->param2[(size_t)n] = param2;
		same &= id == block->ids[0];
		plain &= param2 == 0;
		const uint8_t props = g_props[id];
		if (id == ID_AIR) {
			day |= (light & 15) != 0;
			continue;
		}
		uint8_t shown = 0;
		if (props & PROP_HAS_LIGHT)
			day |= (light & 15) != 0;
		for (int f = 0; f < 6; f++) {
			const int next = at + beside[f];
			if (m.flags[next] & 1)
				continue;
			const uint8_t other = g_props[id_at(next)];
			if (other & PROP_OPAQUE)
				continue;
			shown |= (uint8_t)(1 << f);
			day |= other & PROP_HAS_LIGHT && (m.nodes[(size_t)next * 4 + 2] & 15) != 0;
		}
		block->shown[(size_t)n] = shown;
		hidden &= shown == 0;
	}
	if (same)
		block->ids.assign(1, block->ids[0]);
	if (plain)
		block->param2.clear();
	if (hidden)
		block->shown.clear();
	block->ids.shrink_to_fit();
	block->param2.shrink_to_fit();
	block->shown.shrink_to_fit();
	block->dark = !day;
	return block;
}

static void read_mesh_data(const MeshData &m)
{
	bool fits = m.nodes && m.flags && m.side >= SIDE && m.side <= 16 * SIDE && m.side % SIDE == 0;
	for (int k = 0; k < 3; k++)
		fits = fits && m.extent[k] == m.high[k] - m.low[k] + 1 && m.low[k] == m.block[k] * SIDE - SIDE &&
			m.extent[k] == m.side + 2 * SIDE;
	if (!fits) {
		if (!g_bad_layout.exchange(true))
			log::error("Nodes: Luanti's map data isn't as expected");
		return;
	}
	const int count = m.side / SIDE;
	std::vector<std::unique_ptr<Block>> read;
	for (int z = 0; z < count; z++)
		for (int y = 0; y < count; y++)
			for (int x = 0; x < count; x++)
				if (auto block = read_block(m, m.block[0] + x, m.block[1] + y, m.block[2] + z))
					read.push_back(std::move(block));
	std::lock_guard lock(g_mutex);
	for (auto &block : read)
		g_arrived.push_back(std::move(block));
}

void collect()
{
	std::vector<std::unique_ptr<Block>> arrived;
	{
		std::lock_guard lock(g_mutex);
		arrived.swap(g_arrived);
	}
	for (auto &block : arrived) {
		std::unique_ptr<Block> &slot = g_blocks[block_key(block->x, block->y, block->z)];
		if (slot && slot->ids == block->ids && slot->param2 == block->param2 && slot->shown == block->shown &&
				slot->dark == block->dark)
			continue;
		block->version = ++g_versions;
		slot = std::move(block);
	}
}

void forget_far(const Vec3 &camera)
{
	constexpr size_t MOST = 20000; // some 120 MB
	if (g_blocks.size() <= MOST)
		return;
	std::vector<std::pair<float, uint64_t>> far;
	far.reserve(g_blocks.size());
	for (const auto &[key, b] : g_blocks) {
		const float x = (float)(b->x * SIDE) - camera.x, y = (float)(b->y * SIDE) - camera.y,
					z = (float)(b->z * SIDE) - camera.z;
		far.emplace_back(x * x + y * y + z * z, key);
	}
	const auto keep = far.begin() + MOST * 3 / 4;
	std::nth_element(far.begin(), keep, far.end());
	for (auto it = keep; it != far.end(); ++it)
		g_blocks.erase(it->second);
}

const Block *block(int x, int y, int z)
{
	auto it = g_blocks.find(block_key(x, y, z));
	return it == g_blocks.end() ? nullptr : it->second.get();
}

unsigned newest()
{
	return g_versions;
}

// ---------------------------------------------------------------- Luanti's functions

static std::string g_received;
static thread_local bool g_receiving = false;

struct ZstdBuffer {
	void *data;
	size_t size, at;
};
using DecompressStream = size_t (*)(void *, ZstdBuffer *, void *);
static DecompressStream o_decompress = nullptr;

static size_t hk_decompress(void *stream, ZstdBuffer *output, void *input)
{
	const size_t before = output->at;
	const size_t result = o_decompress(stream, output, input);
	if (g_receiving && output->at > before)
		g_received.append(static_cast<const char *>(output->data) + before, output->at - before);
	return result;
}

// z_stream. Servers older than protocol 48 send the definitions with zlib
struct ZlibStream {
	const unsigned char *next_in;
	uint32_t avail_in, total_in;
	unsigned char *next_out;
	uint32_t avail_out, total_out;
};
using Inflate = int (*)(ZlibStream *, int);
static Inflate o_inflate = nullptr;

static int hk_inflate(ZlibStream *stream, int flush)
{
	const unsigned char *before = stream->next_out;
	const int result = o_inflate(stream, flush);
	if (g_receiving && stream->next_out > before)
		g_received.append(reinterpret_cast<const char *>(before), (size_t)(stream->next_out - before));
	return result;
}

// Luanti may throw through these: nothing in them may need undoing

using HandlePacket = void (*)(void *, void *);
static HandlePacket o_node_definitions = nullptr;

static void hk_node_definitions(void *client, void *packet)
{
	g_received.clear();
	g_receiving = true;
	o_node_definitions(client, packet);
	g_receiving = false;
	read_definitions(g_received);
	g_received = {};
}

// Luanti's TextureOverride: a line of the override.txt of a texture pack. The
// server doesn't know them, unless it is this very program
struct TextureOverride {
	unsigned char node[STRING_SIZE], texture[STRING_SIZE];
	uint32_t targets;
	uint8_t spans;
};
static_assert(sizeof(TextureOverride) == 56);
using ApplyOverrides = void (*)(void *, const LuantiVector *);
static ApplyOverrides o_apply_overrides = nullptr;

static void hk_apply_overrides(void *manager, const LuantiVector *overrides)
{
	o_apply_overrides(manager, overrides);
	const size_t size = (size_t)(overrides->end - overrides->begin);
	if (!size || size % sizeof(TextureOverride) || g_definitions.empty() || g_reader != std::this_thread::get_id())
		return;
	std::unordered_map<std::string_view, Definition *> named;
	for (Definition &d : g_definitions)
		if (d.known)
			named[d.name] = &d;
	int applied = 0;
	for (const unsigned char *at = overrides->begin; at < overrides->end; at += sizeof(TextureOverride)) {
		TextureOverride o;
		std::memcpy(&o, at, sizeof o);
		auto it = named.find(luanti_string(at));
		if (it == named.end())
			continue;
		const std::string_view texture = luanti_string(at + offsetof(TextureOverride, texture));
		auto apply = [&](int bit, Tile &t) {
			if (!(o.targets >> bit & 1))
				return;
			t.name = texture;
			if (o.spans) {
				t.aligned = true;
				t.spans = o.spans;
			}
		};
		static constexpr int k_bits[6] = {0, 1, 3, 2, 5, 4}, k_overlay_bits[6] = {14, 15, 16, 17, 19, 18};
		for (int i = 0; i < 6; i++) {
			apply(k_bits[i], it->second->tiles[i]);
			apply(k_overlay_bits[i], it->second->overlay[i]);
		}
		apply(8, it->second->special);
		applied++;
	}
	if (!applied)
		return;
	find_tile_surfaces();
	g_session++;
	log::info("Nodes: %d changed by the texture pack", applied);
}

using AddArrayTexture = void *(*)(void *, const LuantiVector *, uint32_t *);
static AddArrayTexture o_add_array_texture = nullptr;

static void *hk_add_array_texture(void *source, const LuantiVector *images, uint32_t *id)
{
	g_making_array = images;
	void *texture = o_add_array_texture(source, images, id);
	g_making_array = nullptr;
	return texture;
}

using GetTexture = void *(*)(void *, const void *, uint32_t *);
static GetTexture o_get_texture = nullptr;

static void *hk_get_texture(void *source, const void *name, uint32_t *id)
{
	const void *before = g_making;
	g_making = name;
	void *texture = o_get_texture(source, name, id);
	g_making = before;
	return texture;
}

using GetPalette = const LuantiVector *(*)(void *, const void *);
static GetPalette o_get_palette = nullptr;

static const LuantiVector *hk_get_palette(void *source, const void *name)
{
	const LuantiVector *colors = o_get_palette(source, name);
	if (colors && colors->end - colors->begin >= 256 * 4) {
		std::vector<uint32_t> &palette = g_palettes[std::string(luanti_string(name))];
		palette.resize(256);
		std::memcpy(palette.data(), colors->begin, 256 * 4);
	}
	return colors;
}

using MakeMesh = void (*)(void *, void *, const MeshData *);
static MakeMesh o_make_mesh = nullptr;

static void hk_make_mesh(void *mesh, void *client, const MeshData *data)
{
	read_mesh_data(*data);
	o_make_mesh(mesh, client, data);
}

void install(const std::filesystem::path &log_dir)
{
	g_log_dir = log_dir;
	const double start = uptime();
#define STRING_ARGUMENT "RKNSt3__112basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEE"
	platform::Symbol symbols[] = {
		{"toClientCommandTable"},
		{"_ZN6Client21handleCommand_NodeDefEP13NetworkPacket"},
		{"_ZTV13TextureSource"},
		{"_ZN13TextureSource15addArrayTextureERKNSt3__16vectorINS0_12basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEE"
		 "NS5_IS7_EEEEPj"},
		{"_ZN13TextureSource10getTextureE" STRING_ARGUMENT "Pj"},
		{"_ZN13TextureSource10getPaletteE" STRING_ARGUMENT},
		{"_ZN12MapBlockMeshC1EP6ClientP12MeshMakeData"},
	};
	platform::Symbol overrides[] = {
		{"_ZN14NodeDefManager21applyTextureOverridesERKNSt3__16vectorI15TextureOverrideNS0_9allocatorIS2_EEEE"},
	};
#undef STRING_ARGUMENT
	if (!platform::find_symbols(symbols, (int)std::size(symbols))) {
		std::string missing;
		for (const platform::Symbol &s : symbols)
			if (!s.address)
				missing += std::string(missing.empty() ? "" : ", ") + s.name;
		log::info("Nodes: this Luanti doesn't have the names of its functions: the world grid is worked out from what it "
			"draws (missing: %s)", missing.c_str());
		return;
	}
	const platform::Symbol &commands = symbols[0], &textures = symbols[2];
	o_node_definitions = reinterpret_cast<HandlePacket>(symbols[1].address);
	o_add_array_texture = reinterpret_cast<AddArrayTexture>(symbols[3].address);
	o_get_texture = reinterpret_cast<GetTexture>(symbols[4].address);
	o_get_palette = reinterpret_cast<GetPalette>(symbols[5].address);
	o_make_mesh = reinterpret_cast<MakeMesh>(symbols[6].address);

	platform::Interpose libraries[] = {
		{platform::Library::zstd, "ZSTD_decompressStream", (void *)&hk_decompress, (void **)&o_decompress},
		{platform::Library::zlib, "inflate", (void *)&hk_inflate, (void **)&o_inflate, false},
	};
	auto entry = [](const platform::Symbol &table, const platform::Symbol &function, void *detour) {
		const bool ok = platform::redirect_entry(table, function.address, detour);
		if (!ok)
			log::error("Nodes: %s isn't where it was expected", function.name);
		return ok;
	};
	bool ok = platform::interpose(libraries);
	ok = ok && entry(commands, symbols[1], (void *)&hk_node_definitions);
	ok = ok && entry(textures, symbols[3], (void *)&hk_add_array_texture);
	ok = ok && entry(textures, symbols[4], (void *)&hk_get_texture);
	ok = ok && entry(textures, symbols[5], (void *)&hk_get_palette);
	ok = ok && platform::redirect_calls(symbols[6].address, (void *)&hk_make_mesh, 1);
	g_hooked = ok;
	if (ok && platform::find_symbols(overrides, 1)) {
		o_apply_overrides = reinterpret_cast<ApplyOverrides>(overrides[0].address);
		if (!platform::redirect_calls(overrides[0].address, (void *)&hk_apply_overrides, 2))
			log::error("Nodes: the override.txt of texture packs can't be read");
	}
	log::info("Nodes: %s (%.0f ms)", ok ? "Luanti's own data is read" : "Luanti's own data can't be read: the world grid "
		"is worked out from what it draws", (uptime() - start) * 1000);
}

} // namespace prisma::nodes
