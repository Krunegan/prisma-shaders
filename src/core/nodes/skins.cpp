// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/nodes/skins.hpp"
#include "core/nodes/nodes.hpp"
#include "core/hooks/glapi.hpp"
#include "common/log.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <unordered_map>
#include <vector>

namespace prisma::nodes {

// Also in world.glsl
constexpr int TILE = 16, TILES_WIDE = 128, ATLAS = TILE * TILES_WIDE, LEVELS = 5;
constexpr int SKIN = 8, SKINS_WIDE = 128, SKINS_HIGH = 512; // texels of a skin, one for each side

struct Layer {
	Place place;
	std::array<uint8_t, 3> tint = {255, 255, 255};
	uint8_t spans = 1;
};
struct Drawing {
	int tile;
	Layer base, overlay;
};

static std::unordered_map<uint32_t, uint16_t> g_skins;
static std::unordered_map<std::string, uint16_t> g_tiles;
static std::vector<Drawing> g_waiting;
static std::vector<uint8_t> g_table;
static int g_skin_count = 1, g_tile_count = 1;
static int g_first_row = SKINS_HIGH, g_last_row = -1; // changed since they were sent
static GLuint g_skins_tex = 0, g_tiles_tex = 0, g_fbo = 0, g_vao = 0, g_program = 0;
static bool g_failed = false;

struct Axis {
	int x, y, z;
};
static int dot(Axis a, Axis b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}
static Axis cross(Axis a, Axis b)
{
	return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

// By side (+x -x +y -y +z -z): where it looks, and the way its texture goes
static constexpr Axis k_normal[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
static constexpr Axis k_right[6] = {{0, 0, 1}, {0, 0, -1}, {1, 0, 0}, {1, 0, 0}, {-1, 0, 0}, {1, 0, 0}};
static constexpr Axis k_down[6] = {{0, -1, 0}, {0, -1, 0}, {0, 0, -1}, {0, 0, 1}, {0, -1, 0}, {0, -1, 0}};

struct Turn {
	Axis x, y, z; // where the node's own axes are in the world
	Axis operator()(Axis a) const
	{
		return {x.x * a.x + y.x * a.y + z.x * a.z, x.y * a.x + y.y * a.y + z.y * a.z, x.z * a.x + y.z * a.y + z.z * a.z};
	}
};

// As facedir_to_dir() has it: the way up, and where the back of the node is
static Turn turn_of(int facedir)
{
	static constexpr int up[6] = {2, 4, 5, 0, 1, 3};
	static constexpr int back[24] = {4, 0, 5, 1, 3, 0, 2, 1, 2, 0, 3, 1, 4, 3, 5, 2, 4, 2, 5, 3, 4, 1, 5, 0};
	Turn t;
	t.y = k_normal[up[facedir / 4]];
	t.z = k_normal[back[facedir]];
	t.x = cross(t.y, t.z);
	return t;
}

static uint16_t tile_of(const Tile &base, const Tile &overlay, const std::array<uint8_t, 3> &color)
{
	auto layer = [&](const Tile &t) {
		Layer l;
		l.place = place_of(t);
		l.spans = t.spans;
		l.tint = t.has_color ? std::array<uint8_t, 3>{t.color[0], t.color[1], t.color[2]} : color;
		return l;
	};
	Drawing d{0, layer(base), layer(overlay)};
	if (!d.base.place.texture)
		return 0;
	std::string key;
	for (const Layer *l : {&d.base, &d.overlay}) {
		key.append(reinterpret_cast<const char *>(&l->place.texture), sizeof l->place.texture);
		key.append(reinterpret_cast<const char *>(&l->place.layer), sizeof l->place.layer);
		key.append(reinterpret_cast<const char *>(l->tint.data()), 3);
	}
	auto [it, fresh] = g_tiles.try_emplace(std::move(key), 0);
	if (fresh && g_tile_count < TILES_WIDE * TILES_WIDE) {
		it->second = (uint16_t)(d.tile = g_tile_count++);
		g_waiting.push_back(d);
	}
	return it->second;
}

uint16_t skin_of(uint16_t id, uint8_t param2)
{
	const Definition &d = definition(id);
	const bool turns = d.turn == TURN_FACEDIR || d.turn == TURN_4DIR;
	auto [it, fresh] = g_skins.try_emplace((uint32_t)id << 8 | (turns || d.dyed ? param2 : 0), 0);
	if (!fresh || g_skin_count >= SKINS_WIDE * SKINS_HIGH)
		return it->second;
	std::array<uint8_t, 3> color = {d.color[0], d.color[1], d.color[2]};
	if (d.dyed)
		if (const uint32_t *colors = palette(d.palette))
			for (int k = 0; k < 3; k++)
				color[(size_t)k] = (uint8_t)(colors[param2] >> (16 - 8 * k));
	const Turn turn = turn_of(d.turn == TURN_FACEDIR ? (param2 & 31) % 24 : d.turn == TURN_4DIR ? param2 & 3 : 0);
	const int skin = g_skin_count++, row = skin / SKINS_WIDE;
	g_table.resize((size_t)(SKIN * SKINS_WIDE * SKINS_HIGH) * 4);
	uint8_t *texel = &g_table[(size_t)skin * SKIN * 4];
	static constexpr int k_tile[6] = {2, 3, 0, 1, 4, 5}; // Luanti's: top, bottom, right, left, back, front
	for (int own = 0; own < 6; own++) {
		const Axis normal = turn(k_normal[own]), right = turn(k_right[own]), down = turn(k_down[own]);
		int side = 0;
		while (dot(normal, k_normal[side]) != 1)
			side++;
		const bool swapped = dot(right, k_right[side]) == 0;
		const int along = dot(right, swapped ? k_down[side] : k_right[side]);
		const int across = dot(down, swapped ? k_right[side] : k_down[side]);
		const Tile &base = d.tiles[k_tile[own]];
		const uint16_t tile = tile_of(base, d.overlay[k_tile[own]], color);
		texel[side * 4] = (uint8_t)tile;
		texel[side * 4 + 1] = (uint8_t)(tile >> 8);
		texel[side * 4 + 2] = base.aligned ? 0 :
			(uint8_t)((swapped ? 1 : 0) | (along < 0 ? 2 : 0) | (across < 0 ? 4 : 0));
		texel[side * 4 + 3] = 255;
	}
	g_first_row = std::min(g_first_row, row);
	g_last_row = std::max(g_last_row, row);
	return it->second = (uint16_t)skin;
}

void forget_skins()
{
	g_skins.clear();
	g_tiles.clear();
	g_waiting.clear();
	g_skin_count = g_tile_count = 1;
}

static const char *const k_vs = R"(#version 150
void main()
{
	gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0);
}
)";

// Colours times their opacity, so that the smaller levels are right
static const char *const k_fs = R"(#version 150
uniform sampler2D uPlain[2];
uniform sampler2DArray uArray[2];
uniform ivec4 uLayers; // of the base and the overlay: which one (-1: a plain texture, -2: none)
uniform vec4 uTint[2];
uniform vec2 uCorner, uSpans;
out vec4 result;
vec4 part(sampler2D plain, sampler2DArray array, int layer, vec4 tint, float spans)
{
	if (layer < -1)
		return vec4(0.0);
	vec2 at = gl_FragCoord.xy - uCorner - 0.5;
	vec4 sum = vec4(0.0);
	for (int i = 0; i < 16; i++) {
		vec2 uv = (at + (vec2(i % 4, i / 4) + 0.5) / 4.0) / (16.0 * spans);
		vec4 c = layer < 0 ? texelFetch(plain, ivec2(uv * vec2(textureSize(plain, 0))), 0) :
			texelFetch(array, ivec3(uv * vec2(textureSize(array, 0).xy), layer), 0);
		sum += vec4(c.rgb * c.a, c.a);
	}
	return sum / 16.0 * tint;
}
void main()
{
	vec4 over = part(uPlain[1], uArray[1], uLayers.y, uTint[1], uSpans.y);
	result = over + part(uPlain[0], uArray[0], uLayers.x, uTint[0], uSpans.x) * (1.0 - over.a);
}
)";

static bool prepare()
{
	if (g_program || g_failed)
		return g_program != 0;
	const char *const sources[2] = {k_vs, k_fs};
	const GLuint p = gl::CreateProgram();
	for (int i = 0; i < 2; i++) {
		const GLuint s = gl::CreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
		gl::ShaderSource(s, 1, &sources[i], nullptr);
		gl::CompileShader(s);
		gl::AttachShader(p, s);
		gl::DeleteShader(s);
	}
	gl::LinkProgram(p);
	GLint linked = 0;
	gl::GetProgramiv(p, GL_LINK_STATUS, &linked);
	auto texture = [](GLuint &tex, int w, int h, int levels) {
		gl::GenTextures(1, &tex);
		gl::BindTexture(GL_TEXTURE_2D, tex);
		for (int l = 0; l < levels; l++)
			gl::TexImage2D(GL_TEXTURE_2D, l, GL_RGBA8, w >> l, h >> l, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
		gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
		gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, levels > 1 ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST);
		gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	};
	texture(g_skins_tex, SKIN * SKINS_WIDE, SKINS_HIGH, 1);
	texture(g_tiles_tex, ATLAS, ATLAS, gl::has_mipmaps() ? LEVELS : 1);
	gl::GenVertexArrays(1, &g_vao);
	gl::GenFramebuffers(1, &g_fbo);
	gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_fbo);
	gl::FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_tiles_tex, 0);
	if (!linked || gl::CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		log::error("Nodes: their textures can't be drawn: packs get their average colours");
		g_failed = true;
		return false;
	}
	g_program = p;
	return true;
}

void draw_skins()
{
	if ((g_waiting.empty() && g_last_row < 0) || !prepare())
		return;
	gl::ActiveTexture(GL_TEXTURE0);
	if (g_last_row >= 0) {
		gl::BindTexture(GL_TEXTURE_2D, g_skins_tex);
		gl::TexSubImage2D(GL_TEXTURE_2D, 0, 0, g_first_row, SKIN * SKINS_WIDE, g_last_row - g_first_row + 1, GL_RGBA,
			GL_UNSIGNED_BYTE, &g_table[(size_t)(g_first_row * SKIN * SKINS_WIDE) * 4]);
		g_first_row = SKINS_HIGH;
		g_last_row = -1;
	}
	if (g_waiting.empty())
		return;
	// Units 0 and 1 for plain textures, 2 and 3 for arrays
	GLint arrays[2] = {};
	for (int i = 0; i < 2; i++) {
		gl::ActiveTexture(GL_TEXTURE0 + 2 + (GLenum)i);
		gl::GetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &arrays[i]);
	}
	gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_fbo);
	gl::ColorMask(1, 1, 1, 1);
	for (GLenum cap : {GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_SCISSOR_TEST, GL_STENCIL_TEST})
		gl::Disable(cap);
	gl::BindVertexArray(g_vao);
	gl::UseProgram(g_program);
	auto uniform = [](const char *name) { return gl::GetUniformLocation(g_program, name); };
	gl::Uniform1i(uniform("uPlain[0]"), 0);
	gl::Uniform1i(uniform("uPlain[1]"), 1);
	gl::Uniform1i(uniform("uArray[0]"), 2);
	gl::Uniform1i(uniform("uArray[1]"), 3);
	const GLint layers = uniform("uLayers"), corner = uniform("uCorner"), spans = uniform("uSpans");
	const GLint tints[2] = {uniform("uTint[0]"), uniform("uTint[1]")};
	for (const Drawing &d : g_waiting) {
		GLint layer[4] = {};
		for (int i = 0; i < 2; i++) {
			const Layer &l = i ? d.overlay : d.base;
			layer[i] = !l.place.texture ? -2 : l.place.array ? l.place.layer : -1;
			if (l.place.texture) {
				gl::ActiveTexture(GL_TEXTURE0 + (GLenum)(i + (l.place.array ? 2 : 0)));
				gl::BindTexture(l.place.array ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D, l.place.texture);
			}
			gl::Uniform4f(tints[i], l.tint[0] / 255.f, l.tint[1] / 255.f, l.tint[2] / 255.f, 1.f);
		}
		const int x = d.tile % TILES_WIDE * TILE, y = d.tile / TILES_WIDE * TILE;
		gl::Uniform4iv(layers, 1, layer);
		gl::Uniform2f(corner, (float)x, (float)y);
		gl::Uniform2f(spans, d.base.spans, d.overlay.spans);
		gl::Viewport(x, y, TILE, TILE);
		gl::DrawArrays(GL_TRIANGLES, 0, 3);
	}
	g_waiting.clear();
	for (int i = 0; i < 2; i++) {
		gl::ActiveTexture(GL_TEXTURE0 + 2 + (GLenum)i);
		gl::BindTexture(GL_TEXTURE_2D_ARRAY, (GLuint)arrays[i]);
	}
	gl::ActiveTexture(GL_TEXTURE0);
	if (gl::has_mipmaps()) {
		gl::BindTexture(GL_TEXTURE_2D, g_tiles_tex);
		gl::GenerateMipmap(GL_TEXTURE_2D);
	}
}

GLuint skins_texture()
{
	return g_skins_tex;
}

GLuint tiles_texture()
{
	return g_tiles_tex;
}

} // namespace prisma::nodes
