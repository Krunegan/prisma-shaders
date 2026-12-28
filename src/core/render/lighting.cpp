// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/render/lighting.hpp"
#include "core/ui/debugview.hpp"
#include "core/render/geometry.hpp"
#include "core/render/lamps.hpp"
#include "core/nodes/nodes.hpp"
#include "core/nodes/relief.hpp"
#include "core/hooks/glapi.hpp"
#include "core/render/lighting_glsl.hpp"
#include "common/log.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace prisma::lighting {

// ---------------------------------------------------------------- shaders

struct Program {
	GLuint id = 0;
	GLint mvp = -1, normal_matrix = -1, texture = -1, alpha_ref = -1, has_normal = -1, has_color = -1, material = -1;
	GLint surfaces = -1, surface_base = -1;
	GLint has_light = -1, light = -1;
	GLint has_tint = -1, relief = -1, has_relief = -1;
	GLint range = -1, clip = -1;
};

// Variants: + ARRAY_BIT for array textures, + SKINNED_BIT for animated meshes
// (LAYERS, GLASS: the G-buffer with gbuffer_layers and what is in front of it;
// LAMP: the shadows from the lamps; MIRROR: the world mirrored in the water)
enum { ARRAY_BIT = 1, SKINNED_BIT = 2, CASTER = 0, GBUFFER = 4, LAYERS = 8, GLASS = 12, LAMP = 16, MIRROR = 20, PROGRAM_COUNT = 24 };
constexpr GLenum GL_CW_ = 0x0900, GL_CCW_ = 0x0901;
constexpr GLuint k_joint_binding = 15; // uniform block binding point for the copied poses
static Program g_programs[PROGRAM_COUNT];
static bool g_programs_tried = false, g_programs_ok = false;
static bool g_layers_tried = false, g_layers_ok = false;
static bool g_lamps_tried = false, g_lamps_ok = false;
static bool g_mirror_tried = false, g_mirror_ok = false;
static float g_range[2] = {}; // of the shadow from a lamp being drawn
static float g_clip[4] = {};  // of the piece being mirrored: the plane of the water, local

static GLuint compile(GLenum type, const std::string &source)
{
	GLuint sh = gl::CreateShader(type);
	const char *src = source.c_str();
	gl::ShaderSource(sh, 1, &src, nullptr);
	gl::CompileShader(sh);
	GLint ok = 0;
	gl::GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char info[2048] = "";
		gl::GetShaderInfoLog(sh, sizeof info, nullptr, info);
		log::error("Prisma: an internal lighting shader does not compile: %s", info);
		gl::DeleteShader(sh);
		return 0;
	}
	return sh;
}

static bool build(Program &p, const char *vs, const char *fs, int variant, const char *defines = "")
{
	std::string header = std::string("#version 150\n") + defines + (variant & ARRAY_BIT ? "#define ARRAY 1\n" : "") +
		(variant & SKINNED_BIT ? "#define SKINNED 1\n" : "");
	GLuint v = compile(GL_VERTEX_SHADER, header + vs);
	GLuint f = compile(GL_FRAGMENT_SHADER, header + fs);
	if (!v || !f) {
		if (v)
			gl::DeleteShader(v);
		if (f)
			gl::DeleteShader(f);
		return false;
	}
	p.id = gl::CreateProgram();
	gl::AttachShader(p.id, v);
	gl::AttachShader(p.id, f);
	// Luanti's attribute numbers, so the recorded layouts apply as they are
	gl::BindAttribLocation(p.id, 0, "inPosition");
	gl::BindAttribLocation(p.id, 1, "inNormal");
	gl::BindAttribLocation(p.id, 2, "inColor");
	gl::BindAttribLocation(p.id, 3, "inLayer");
	gl::BindAttribLocation(p.id, 4, "inTexCoord");
	gl::BindAttribLocation(p.id, 8, "inWeights");
	gl::BindAttribLocation(p.id, 9, "inJointIDs");
	// The G-buffer's targets (the casters write none)
	gl::BindFragDataLocation(p.id, 0, "fragData");
	gl::BindFragDataLocation(p.id, 1, "fragLight");
	gl::BindFragDataLocation(p.id, 2, "fragMaterial");
	gl::BindFragDataLocation(p.id, 3, "fragAlbedo");
	gl::BindFragDataLocation(p.id, 4, "fragRelief");
	gl::BindFragDataLocation(p.id, 0, "fragGlass");
	gl::BindFragDataLocation(p.id, 1, "fragGlassLight");
	gl::LinkProgram(p.id);
	gl::DeleteShader(v);
	gl::DeleteShader(f);
	GLint ok = 0;
	gl::GetProgramiv(p.id, GL_LINK_STATUS, &ok);
	if (!ok) {
		char info[2048] = "";
		gl::GetProgramInfoLog(p.id, sizeof info, nullptr, info);
		log::error("Prisma: an internal lighting shader does not link: %s", info);
		gl::DeleteProgram(p.id);
		p.id = 0;
		return false;
	}
	p.mvp = gl::GetUniformLocation(p.id, "uMVP");
	p.normal_matrix = gl::GetUniformLocation(p.id, "uNormalMatrix");
	p.texture = gl::GetUniformLocation(p.id, "uTexture");
	p.alpha_ref = gl::GetUniformLocation(p.id, "uAlphaRef");
	p.has_normal = gl::GetUniformLocation(p.id, "uHasNormal");
	p.has_color = gl::GetUniformLocation(p.id, "uHasColor");
	p.material = gl::GetUniformLocation(p.id, "uMaterial");
	p.surfaces = gl::GetUniformLocation(p.id, "uSurfaces");
	p.surface_base = gl::GetUniformLocation(p.id, "uSurfaceBase");
	p.has_light = gl::GetUniformLocation(p.id, "uHasLight");
	p.light = gl::GetUniformLocation(p.id, "uLight");
	p.has_tint = gl::GetUniformLocation(p.id, "uHasTint");
	p.relief = gl::GetUniformLocation(p.id, "uRelief");
	p.has_relief = gl::GetUniformLocation(p.id, "uHasRelief");
	p.range = gl::GetUniformLocation(p.id, "uRange");
	p.clip = gl::GetUniformLocation(p.id, "uClip");
	GLuint block = gl::GetUniformBlockIndex(p.id, "JointMatrices");
	if (block != GL_INVALID_INDEX)
		gl::UniformBlockBinding(p.id, block, k_joint_binding);
	return true;
}

static bool programs()
{
	if (g_programs_tried)
		return g_programs_ok;
	g_programs_tried = true;
	g_programs_ok = true;
	for (int v = 0; v < 4; v++) {
		g_programs_ok &= build(g_programs[CASTER + v], glsl::CASTER_VS, glsl::CASTER_FS, v);
		g_programs_ok &= build(g_programs[GBUFFER + v], glsl::GBUFFER_VS, glsl::GBUFFER_FS, v);
	}
	return g_programs_ok;
}

static bool layer_programs()
{
	if (g_layers_tried)
		return g_layers_ok;
	g_layers_tried = g_layers_ok = true;
	for (int v = 0; v < 4; v++) {
		g_layers_ok &= build(g_programs[LAYERS + v], glsl::GBUFFER_VS, glsl::GBUFFER_FS, v, glsl::LAYERS);
		g_layers_ok &= build(g_programs[GLASS + v], glsl::GBUFFER_VS, glsl::GBUFFER_FS, v, glsl::GLASS);
	}
	return g_layers_ok;
}

static bool lamp_programs()
{
	if (g_lamps_tried)
		return g_lamps_ok;
	g_lamps_tried = g_lamps_ok = true;
	for (int v = 0; v < 4; v++)
		g_lamps_ok &= build(g_programs[LAMP + v], glsl::CASTER_VS, glsl::CASTER_FS, v, glsl::LAMP);
	return g_lamps_ok;
}

static bool mirror_programs()
{
	if (g_mirror_tried)
		return g_mirror_ok;
	g_mirror_tried = g_mirror_ok = true;
	for (int v = 0; v < 4; v++)
		g_mirror_ok &= build(g_programs[MIRROR + v], glsl::GBUFFER_VS, glsl::GBUFFER_FS, v, glsl::MIRROR);
	return g_mirror_ok;
}

// ---------------------------------------------------------------- targets

static GLuint g_vao = 0;
// Per slot: the terrain alone (g_terrain_*, redrawn now and then) and the
// map the passes read (g_shadow_*: that terrain plus this frame's entities)
static GLuint g_shadow_fbo[2] = {}, g_shadow_tex[2] = {};
static GLuint g_terrain_fbo[2] = {}, g_terrain_tex[2] = {};
static int g_slot_prev = 0, g_slot_latest = 1;
static int g_shadow_size = 0;
static GLuint g_gbuffer_fbo = 0, g_glass_fbo = 0;
static GLuint g_targets[GBUFFER_TEXTURES] = {};
static int g_gbuffer_w = 0, g_gbuffer_h = 0;
static bool g_gbuffer_layers = false, g_gbuffer_relief = false;
static GLuint g_overhead_fbo = 0, g_overhead_tex = 0;
static int g_overhead_size = 0;
static bool g_shadow_drawn = false, g_gbuffer_drawn = false, g_overhead_drawn = false;
// The shadow fields of the last maps drawn, for previous_shadow()
static GameState g_last_shadow;
// The same for the overhead map, for previous_overhead()
static GameState g_last_overhead;

static void texture_params(GLenum filter)
{
	gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
	gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
	gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

// What each map was drawn with: its light space and the camera position at
// that moment (maps are not redrawn every frame, see draw_shadow_maps).
struct MapView {
	DMat4 lv;            // player space (of `cam`) -> light clip space
	double cam[3] = {};
	bool valid = false;
	bool point = false; // from a light that stands somewhere: in perspective
};
static MapView g_map_view[2];

// Two maps: the sun's previous and latest direction (see draw_shadow_maps),
// each with its terrain-only copy.
static bool shadow_target(int size)
{
	if (g_shadow_tex[0] && g_shadow_size == size)
		return true;
	if (!g_shadow_fbo[0]) {
		gl::GenFramebuffers(2, g_shadow_fbo);
		gl::GenFramebuffers(2, g_terrain_fbo);
	}
	if (g_shadow_tex[0]) {
		gl::DeleteTextures(2, g_shadow_tex);
		gl::DeleteTextures(2, g_terrain_tex);
	}
	gl::GenTextures(2, g_shadow_tex);
	gl::GenTextures(2, g_terrain_tex);
	for (int i = 0; i < 4; i++) {
		GLuint fbo = i < 2 ? g_shadow_fbo[i] : g_terrain_fbo[i - 2];
		GLuint tex = i < 2 ? g_shadow_tex[i] : g_terrain_tex[i - 2];
		gl::ActiveTexture(GL_TEXTURE0);
		gl::BindTexture(GL_TEXTURE_2D, tex);
		gl::TexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, size, size, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT,
			nullptr);
		texture_params(GL_NEAREST);
		gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
		// Both bindings: glReadBuffer changes the *read* framebuffer, which
		// would otherwise be whatever the game (or the stand-in screen) had.
		gl::BindFramebuffer(GL_FRAMEBUFFER, fbo);
		gl::FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, tex, 0);
		gl::DrawBuffer(GL_NONE);
		gl::ReadBuffer(GL_NONE);
		if (gl::CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
			log::error("Prisma: the shadow map framebuffer is incomplete");
			gl::DeleteTextures(2, g_shadow_tex);
			gl::DeleteTextures(2, g_terrain_tex);
			g_shadow_tex[0] = g_shadow_tex[1] = g_terrain_tex[0] = g_terrain_tex[1] = 0;
			g_shadow_size = 0;
			return false;
		}
	}
	g_shadow_size = size;
	g_map_view[0].valid = g_map_view[1].valid = false;
	log::info("Own shadow maps: 2 of %dx%d (and their terrain separately)", size, size);
	return true;
}

// The overhead map: the world seen from straight above (see draw_overhead)
static MapView g_overhead_view;

static bool overhead_target(int size)
{
	if (g_overhead_tex && g_overhead_size == size)
		return true;
	if (!g_overhead_fbo)
		gl::GenFramebuffers(1, &g_overhead_fbo);
	if (g_overhead_tex)
		gl::DeleteTextures(1, &g_overhead_tex);
	gl::GenTextures(1, &g_overhead_tex);
	gl::ActiveTexture(GL_TEXTURE0);
	gl::BindTexture(GL_TEXTURE_2D, g_overhead_tex);
	gl::TexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, size, size, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
	texture_params(GL_NEAREST);
	gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
	gl::BindFramebuffer(GL_FRAMEBUFFER, g_overhead_fbo);
	gl::FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, g_overhead_tex, 0);
	gl::DrawBuffer(GL_NONE);
	gl::ReadBuffer(GL_NONE);
	if (gl::CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		log::error("Prisma: the overhead map framebuffer is incomplete");
		gl::DeleteTextures(1, &g_overhead_tex);
		g_overhead_tex = 0;
		g_overhead_size = 0;
		return false;
	}
	g_overhead_size = size;
	g_overhead_view.valid = false;
	log::info("Prisma's overhead map: %dx%d", size, size);
	return true;
}

static void forget_gbuffer()
{
	for (GLuint &tex : g_targets) {
		if (tex)
			gl::DeleteTextures(1, &tex);
		tex = 0;
	}
}

static bool gbuffer_target(int w, int h, bool layers, bool relief)
{
	if (g_targets[GBUFFER_DATA] && g_gbuffer_w == w && g_gbuffer_h == h && g_gbuffer_layers == layers &&
			g_gbuffer_relief == relief)
		return true;
	if (!g_gbuffer_fbo) {
		gl::GenFramebuffers(1, &g_gbuffer_fbo);
		gl::GenFramebuffers(1, &g_glass_fbo);
	}
	forget_gbuffer();
	gl::ActiveTexture(GL_TEXTURE0);
	for (int i = 0; i < GBUFFER_TEXTURES; i++) {
		if (i == GBUFFER_RELIEF ? !relief : i >= GBUFFER_ALBEDO && i != GBUFFER_DEPTH && !layers)
			continue;
		gl::GenTextures(1, &g_targets[i]);
		gl::BindTexture(GL_TEXTURE_2D, g_targets[i]);
		if (i == GBUFFER_DEPTH)
			gl::TexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, w, h, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
		else if (i == GBUFFER_MATERIAL)
			gl::TexImage2D(GL_TEXTURE_2D, 0, GL_RG8, w, h, 0, GL_RG, GL_UNSIGNED_BYTE, nullptr);
		else
			gl::TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
		texture_params(GL_NEAREST);
	}
	bool ok = true;
	for (int glass = 0; glass < (layers ? 2 : 1); glass++) {
		gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, glass ? g_glass_fbo : g_gbuffer_fbo);
		const int first = glass ? GBUFFER_GLASS : GBUFFER_DATA, count = glass ? 2 : 5;
		for (int i = 0; i < count; i++)
			gl::FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + (GLenum)i, GL_TEXTURE_2D,
				g_targets[first + i], 0);
		gl::FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, g_targets[GBUFFER_DEPTH], 0);
		const GLenum all[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT0 + 1};
		gl::DrawBuffers(2, all);
		ok &= gl::CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	}
	if (!ok) {
		log::error("Prisma: the G-buffer framebuffer is incomplete");
		forget_gbuffer();
		return false;
	}
	g_gbuffer_w = w;
	g_gbuffer_h = h;
	g_gbuffer_layers = layers;
	g_gbuffer_relief = relief;
	return true;
}

// ---------------------------------------------------------------- replay

static std::vector<const geometry::Draw *> g_draws;

// Draws the recorded geometry with program `base` (+ the draw's variant).
// `matrix(d, mvp, normal3x3)` returns false to skip a draw.
// `in_order`: as the game drew them, for blending.
template <class MatrixFn>
static unsigned replay(int base, float alpha_ref, bool use_normals, MatrixFn matrix, bool in_order = false)
{
	// Only the camera view culls faces like the game did (otherwise the
	// inside of the player's own head shows up); casters keep both sides.
	const bool cull = use_normals;
	// Fewer state changes: group by texture kind, texture and buffer
	std::sort(g_draws.begin(), g_draws.end(), [in_order](const geometry::Draw *a, const geometry::Draw *b) {
		if (in_order)
			return a->order < b->order;
		if (a->overlay != b->overlay)
			return a->overlay < b->overlay;
		if (a->array_texture != b->array_texture)
			return a->array_texture < b->array_texture;
		if (a->skinned != b->skinned)
			return a->skinned < b->skinned;
		if (a->texture != b->texture)
			return a->texture < b->texture;
		return a->vbo < b->vbo;
	});

	gl::BindVertexArray(g_vao);
	gl::ActiveTexture(GL_TEXTURE0);
	const Program *current = nullptr;
	GLuint texture = ~0u, vbo = 0, ibo = 0;
	int relieved = -1;
	bool array = false;
	unsigned drawn = 0;
	tracker::Culling culling;
	culling.enabled = false;
	culling.face = culling.front = 0;
	gl::Disable(GL_CULL_FACE);
	float mvp[16], normal[9];
	auto attrib = [](GLuint index, const tracker::VertexAttrib &a) {
		if (!a.enabled) {
			gl::DisableVertexAttribArray(index);
			return;
		}
		gl::EnableVertexAttribArray(index);
		if (a.integer)
			gl::VertexAttribIPointer(index, a.size, a.type, a.stride, reinterpret_cast<const void *>(a.offset));
		else
			gl::VertexAttribPointer(index, a.size, a.type, a.normalized, a.stride,
				reinterpret_cast<const void *>(a.offset));
	};

	for (const geometry::Draw *d : g_draws) {
		if (!matrix(*d, mvp, normal))
			continue;
		const Program &p = g_programs[base + (d->array_texture ? ARRAY_BIT : 0) + (d->skinned ? SKINNED_BIT : 0)];
		if (&p != current) {
			current = &p;
			gl::UseProgram(p.id);
			if (p.texture >= 0)
				gl::Uniform1i(p.texture, 0);
			if (p.alpha_ref >= 0)
				gl::Uniform1f(p.alpha_ref, alpha_ref);
			if (p.surfaces >= 0)
				gl::Uniform1i(p.surfaces, 1);
			if (p.relief >= 0)
				gl::Uniform1i(p.relief, 2);
			if (p.range >= 0)
				gl::Uniform2f(p.range, g_range[0], g_range[1]);
			texture = ~0u;
			vbo = 0; // attribute 3 differs between variants
		}
		if (d->texture != texture || d->array_texture != array) {
			// Unbind the other kind so a texture-less draw samples nothing
			gl::BindTexture(d->array_texture ? GL_TEXTURE_2D : GL_TEXTURE_2D_ARRAY, 0);
			gl::BindTexture(d->array_texture ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D, d->texture);
			texture = d->texture;
			array = d->array_texture;
			relieved = -1;
		}
		if (p.has_relief >= 0 && relieved != (d->object ? 0 : 1)) { // an entity may share its texture with nodes
			relieved = d->object ? 0 : 1;
			const GLuint relief = g_gbuffer_relief && relieved ? nodes::relief_texture(d->texture) : 0;
			gl::Uniform1i(p.has_relief, relief ? 1 : 0);
			gl::ActiveTexture(GL_TEXTURE0 + 2);
			gl::BindTexture(GL_TEXTURE_2D_ARRAY, relief);
			gl::ActiveTexture(GL_TEXTURE0);
		}
		if (cull && (d->culling.enabled != culling.enabled || d->culling.face != culling.face ||
				d->culling.front != culling.front)) {
			culling = d->culling;
			culling.enabled ? gl::Enable(GL_CULL_FACE) : gl::Disable(GL_CULL_FACE);
			gl::CullFace(culling.face);
			gl::FrontFace(base != MIRROR ? culling.front : culling.front == GL_CCW_ ? GL_CW_ : GL_CCW_);
		}
		if (d->vbo != vbo) {
			vbo = d->vbo;
			gl::BindBuffer(GL_ARRAY_BUFFER, vbo);
		}
		// Layouts can differ between draws of one buffer: always set them.
		attrib(0, d->position);
		attrib(4, d->uv);
		attrib(3, d->array_texture ? d->layer : tracker::VertexAttrib{});
		if (use_normals) {
			attrib(1, d->normal);
			attrib(2, d->color);
			gl::Uniform1i(p.has_normal, d->normal.enabled ? 1 : 0);
			// Opaque entities drawn from buffers keep reading as under the
			// open sky, as packs have always seen them.
			const bool own_light = d->has_light && (d->transparent || d->client);
			gl::Uniform1i(p.has_color, own_light || d->color.enabled ? 1 : 0);
			gl::Uniform1i(p.has_light, own_light ? 1 : 0);
			if (own_light)
				gl::Uniform4f(p.light, d->light[0], d->light[1], d->light[2], d->light[3]);
			gl::Uniform1i(p.material, d->material);
			if (p.has_tint >= 0)
				gl::Uniform1i(p.has_tint, d->color.enabled ? 1 : 0);
			gl::Uniform1i(p.surface_base, nodes::surface_base(d->texture));
			gl::UniformMatrix3fv(p.normal_matrix, 1, 0, normal);
		}
		if (d->skinned) {
			gl::BindBuffer(GL_ARRAY_BUFFER, d->skin_vbo);
			attrib(8, d->weights);
			attrib(9, d->joint_ids);
			vbo = d->skin_vbo;
			gl::BindBufferRange(GL_UNIFORM_BUFFER, k_joint_binding, geometry::joint_buffer(), d->joint_offset,
				geometry::JOINT_SLOT);
		}
		if (d->ibo != ibo) {
			ibo = d->ibo;
			gl::BindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
		}
		gl::UniformMatrix4fv(p.mvp, 1, 0, mvp);
		if (p.clip >= 0)
			gl::Uniform4f(p.clip, g_clip[0], g_clip[1], g_clip[2], g_clip[3]);
		const void *indices = reinterpret_cast<const void *>(d->index_offset);
		if (d->base_vertex)
			gl::DrawElementsBaseVertex(GL_TRIANGLES, d->count, d->index_type, indices, d->base_vertex);
		else
			gl::DrawElements(GL_TRIANGLES, d->count, d->index_type, indices);
		drawn++;
	}
	for (GLuint i = 0; i < 10; i++)
		gl::DisableVertexAttribArray(i);
	gl::BindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0); // part of our VAO only
	return drawn;
}

static void to_float(const DMat4 &m, float out[16])
{
	for (int i = 0; i < 16; i++)
		out[i] = (float)m.m[i];
}

static void normal_matrix(const DMat4 &w, float out[9])
{
	for (int c = 0; c < 3; c++)
		for (int r = 0; r < 3; r++)
			out[c * 3 + r] = (float)w.at(r, c);
}

// Is the box (local bounds of `d`, through `m` into clip space with w = 1)
// entirely outside the unit cube?
static bool outside(const geometry::Draw &d, const DMat4 &m, double margin)
{
	if (!d.has_bounds) {
		// Map blocks are at most a few mesh chunks wide; entities are small.
		const double origin[3] = {0, 0, 0};
		double o[3];
		m.apply(origin, o);
		for (int k = 0; k < 3; k++)
			if (o[k] < -1 - margin || o[k] > 1 + margin)
				return true;
		return false;
	}
	double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
	for (int i = 0; i < 8; i++) {
		double c[3] = {(i & 1) ? d.bounds_max[0] : d.bounds_min[0], (i & 2) ? d.bounds_max[1] : d.bounds_min[1],
			(i & 4) ? d.bounds_max[2] : d.bounds_min[2]};
		double o[3];
		m.apply(c, o);
		for (int k = 0; k < 3; k++) {
			lo[k] = std::min(lo[k], o[k]);
			hi[k] = std::max(hi[k], o[k]);
		}
	}
	for (int k = 0; k < 3; k++)
		if (hi[k] < -1 || lo[k] > 1)
			return true;
	return false;
}

// The same in perspective: no part of the box is in front, or all of it is past one side
static bool outside_cone(const geometry::Draw &d, const DMat4 &m)
{
	if (!d.has_bounds)
		return false;
	int out[6] = {};
	for (int i = 0; i < 8; i++) {
		const double c[3] = {(i & 1) ? d.bounds_max[0] : d.bounds_min[0], (i & 2) ? d.bounds_max[1] : d.bounds_min[1],
			(i & 4) ? d.bounds_max[2] : d.bounds_min[2]};
		double o[4];
		for (int r = 0; r < 4; r++)
			o[r] = m.at(r, 0) * c[0] + m.at(r, 1) * c[1] + m.at(r, 2) * c[2] + m.at(r, 3);
		for (int k = 0; k < 3; k++) {
			out[k * 2] += o[k] > o[3];
			out[k * 2 + 1] += o[k] < -o[3];
		}
	}
	return std::any_of(std::begin(out), std::end(out), [](int n) { return n == 8; });
}

// ---------------------------------------------------------------- shadow map

static double angle_between(const Vec3 &a, const Vec3 &b)
{
	Vec3 x{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
	return std::atan2(x.length(), a.x * b.x + a.y * b.y + a.z * b.z);
}


// Player space of the camera now -> [0, 1] texture coordinates and depth of map `m`.
static Mat4 map_matrix(const MapView &m, const GameState &s)
{
	DMat4 bias = DMat4::scale(0.5);
	bias.at(0, 3) = bias.at(1, 3) = bias.at(2, 3) = 0.5;
	DMat4 shift = DMat4::translation(s.camera_pos.x - m.cam[0], s.camera_pos.y - m.cam[1], s.camera_pos.z - m.cam[2]);
	return (bias * m.lv * shift).to_float();
}

// Nodes between depth 0 and depth 1 of a map reaching `R` nodes from its centre
static double depth_range(double R)
{
	return 2.0 * std::max(2.0 * R, 256.0);
}

// Draws g_draws into the depth map of `fbo` as seen by `view` (`resolution`
// texels, `R` nodes from the centre to the edge), over what it holds unless
// `clear`. Returns how many draws fell in it.
static unsigned draw_into(GLuint fbo, int resolution, double R, const MapView &view, bool clear)
{
	// Absolute world -> light clip space
	DMat4 world_to_light = view.lv * DMat4::translation(-view.cam[0], -view.cam[1], -view.cam[2]);

	gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
	gl::Viewport(0, 0, resolution, resolution);
	gl::Enable(GL_DEPTH_TEST);
	gl::DepthFunc(GL_LESS);
	gl::DepthMask(1);
	if (clear) {
		gl::ClearDepth(1.0);
		gl::Clear(GL_DEPTH_BUFFER_BIT);
	}
	const double margin = 48.0 / R;
	return replay(CASTER, 0.70f, false, [&](const geometry::Draw &d, float *mvp, float *) {
		DMat4 m = world_to_light * d.world;
		if (view.point ? outside_cone(d, m) : outside(d, m, margin))
			return false;
		to_float(m, mvp);
		return true;
	});
}

// Draws g_draws into the depth map of `fbo` (`resolution` texels, `R`
// nodes from the centre to the edge) looking along -dir, and records how
// in `view`. Returns how many draws fell in it.
static unsigned draw_depth_map(GLuint fbo, int resolution, double R, const Vec3 &dir, const GameState &s,
	MapView &view)
{
	const double Dz = depth_range(R) / 2; // casters far above still count
	const double texel = 2.0 * R / resolution;

	// Light space: looking along -dir.
	double f[3] = {-dir.x, -dir.y, -dir.z};
	double fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
	for (double &v : f)
		v /= fl;
	double hint[3] = {0, 1, 0};
	if (std::fabs(f[1]) > 0.9) {
		hint[1] = 0;
		hint[2] = 1;
	}
	double rt[3] = {hint[1] * f[2] - hint[2] * f[1], hint[2] * f[0] - hint[0] * f[2], hint[0] * f[1] - hint[1] * f[0]};
	double rl = std::sqrt(rt[0] * rt[0] + rt[1] * rt[1] + rt[2] * rt[2]);
	for (double &v : rt)
		v /= rl;
	double up[3] = {f[1] * rt[2] - f[2] * rt[1], f[2] * rt[0] - f[0] * rt[2], f[0] * rt[1] - f[1] * rt[0]};

	// Keep the texel grid fixed to the world, so shadows don't crawl as the
	// camera moves. It is anchored to a point near the camera, not to the
	// world origin, which can be thousands of nodes away.
	const double cam[3] = {s.camera_pos.x, s.camera_pos.y, s.camera_pos.z};
	const double cell = 32.0;
	double rel[3];
	for (int k = 0; k < 3; k++)
		rel[k] = cam[k] - std::floor(cam[k] / cell) * cell;
	double cx = rt[0] * rel[0] + rt[1] * rel[1] + rt[2] * rel[2];
	double cy = up[0] * rel[0] + up[1] * rel[1] + up[2] * rel[2];
	double tx = cx - std::floor(cx / texel) * texel;
	double ty = cy - std::floor(cy / texel) * texel;

	// Player space (origin at the camera) -> light clip space
	DMat4 lv;
	for (int c = 0; c < 3; c++) {
		lv.at(0, c) = rt[c] / R;
		lv.at(1, c) = up[c] / R;
		lv.at(2, c) = f[c] / Dz;
	}
	lv.at(0, 3) = tx / R;
	lv.at(1, 3) = ty / R;
	lv.at(2, 3) = 0;
	view.lv = lv;
	for (int k = 0; k < 3; k++)
		view.cam[k] = cam[k];
	view.valid = true;
	view.point = false;
	return draw_into(fbo, resolution, R, view, true);
}

// The same from a light that stands at `at`, straight down: `spread` nodes to
// each side for each one down
constexpr double POINT_NEAR = 2, POINT_FAR = 1024;

static unsigned draw_point_map(GLuint fbo, int resolution, const Vec3 &at, double spread, const GameState &s,
	MapView &view)
{
	const double rel[3] = {(double)at.x - s.camera_pos.x, (double)at.y - s.camera_pos.y, (double)at.z - s.camera_pos.z};
	DMat4 lv = DMat4::scale(0);
	lv.at(0, 0) = 1 / spread;
	lv.at(0, 3) = -rel[0] / spread;
	lv.at(1, 2) = 1 / spread;
	lv.at(1, 3) = -rel[2] / spread;
	const double slope = (POINT_FAR + POINT_NEAR) / (POINT_FAR - POINT_NEAR);
	lv.at(2, 1) = -slope;
	lv.at(2, 3) = rel[1] * slope - 2 * POINT_FAR * POINT_NEAR / (POINT_FAR - POINT_NEAR);
	lv.at(3, 1) = -1;
	lv.at(3, 3) = rel[1];
	view.lv = lv;
	view.cam[0] = s.camera_pos.x;
	view.cam[1] = s.camera_pos.y;
	view.cam[2] = s.camera_pos.z;
	view.valid = view.point = true;
	return draw_into(fbo, resolution, 1, view, true);
}

// A rectangle of texels of a map, [x0, x1) x [y0, y1)
struct TexelRect {
	int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
	bool empty() const { return x0 >= x1 || y0 >= y1; }
	TexelRect join(const TexelRect &o) const
	{
		if (empty())
			return o;
		if (o.empty())
			return *this;
		return {std::min(x0, o.x0), std::min(y0, o.y0), std::max(x1, o.x1), std::max(y1, o.y1)};
	}
};

// The texels of the map seen by `view` that the draws in g_draws (the
// entities) can cover. Without bounds (animated meshes: the pose moves
// their vertices) a generous box around the entity's origin.
static TexelRect entity_rect(const MapView &view, int resolution, double R)
{
	if (g_draws.empty() || !view.valid)
		return {};
	if (view.point)
		return {0, 0, resolution, resolution};
	const DMat4 world_to_light = view.lv * DMat4::translation(-view.cam[0], -view.cam[1], -view.cam[2]);
	const double unbounded = 8.0 / R; // nodes, in clip units
	double lo[2] = {1e30, 1e30}, hi[2] = {-1e30, -1e30};
	auto add = [&](const double o[3], double pad) {
		for (int k = 0; k < 2; k++) {
			lo[k] = std::min(lo[k], o[k] - pad);
			hi[k] = std::max(hi[k], o[k] + pad);
		}
	};
	for (const geometry::Draw *d : g_draws) {
		const DMat4 m = world_to_light * d->world;
		if (d->has_bounds) {
			for (int i = 0; i < 8; i++) {
				double c[3] = {(i & 1) ? d->bounds_max[0] : d->bounds_min[0],
					(i & 2) ? d->bounds_max[1] : d->bounds_min[1], (i & 4) ? d->bounds_max[2] : d->bounds_min[2]};
				double o[3];
				m.apply(c, o);
				add(o, 0);
			}
		} else {
			const double origin[3] = {0, 0, 0};
			double o[3];
			m.apply(origin, o);
			add(o, unbounded);
		}
	}
	// Clip space to texels, with a texel to spare on each side
	auto texel = [&](double v, bool up) {
		double t = (v * 0.5 + 0.5) * resolution;
		return std::clamp((int)(up ? std::ceil(t) + 1 : std::floor(t) - 1), 0, resolution);
	};
	return {texel(lo[0], false), texel(lo[1], false), texel(hi[0], true), texel(hi[1], true)};
}

/*
	Following the sun with a single map makes shadow edges shimmer: every
	time the map turns, each edge is rounded to the texel grid again, and
	that rounding can go back as well as forward (by about a texel), so an
	edge moving smoothly as a whole bobs up and down.

	Instead there are two maps that stay still: one at the sun's previous
	"key" direction (A) and one at the latest (B). The passes blend from A to
	B as the sun moves on; when it has moved one more step, A <- B and B <-
	the sun, exactly when the blend has reached B, so nothing jumps. The
	direction shown lags the sun by about one step (a fraction of a degree).

	The terrain of each map is drawn into a map of its own, and only now and
	then: when the keys advance (the old B map simply becomes A) and every 8
	frames. Entities can't wait a frame:
	moving fast, their shadow would trail behind. So every frame each map the
	passes read gets its terrain back where the entities were and then this
	frame's entities drawn on top (like Luanti, which keeps them in a map of
	their own every frame and merges it with its slower terrain map). Only
	the texels around the entities are copied, not the whole map.
*/
static void draw_shadow_maps(const Request &r, GameState &s)
{
	if (!(s.sun_available || r.hidden_light) || !shadow_target(r.resolution))
		return;
	const double R = r.distance;
	const double texel = 2.0 * R / r.resolution;
	// One step moves a shadow cast from 16 nodes up by about one texel.
	const double step = std::clamp(texel / 16.0, 0.05 / 57.29578, 1.0 / 57.29578);

	static Vec3 key[2]; // A, B
	static bool have_keys = false;
	static int slot[2] = {0, 1}; // which texture holds A and B
	static unsigned turn = 0;
	static int resolution = 0;
	static Vec3 point;
	static float point_spread = 0;
	bool redraw[2] = {false, false};
	// The body itself, not s.light_dir: before this, previous_shadow() set that
	// to the direction last frame's maps showed, so the keys never moved and
	// the sun stayed where it was when the game started
	const bool stands = r.point_spread > 0;
	const Vec3 L = stands ? Vec3{0, 1, 0} : s.light_body;
	float len = L.length();
	if (!(len > 0.5f) || !std::isfinite(len))
		return; // no usable light this frame
	double ahead = have_keys ? angle_between(key[1], L) : 1e9;
	if (!std::isfinite(ahead))
		ahead = 1e9;
	const bool other = point_spread != r.point_spread || (stands && (r.point - point).length() > 0);
	point = r.point;
	point_spread = r.point_spread;
	if (ahead > step * 8 || resolution != r.resolution || other) { // first time, sun/moon swap, /time, new size
		key[0] = key[1] = L;
		ahead = 0;
		redraw[0] = redraw[1] = true;
	} else if (ahead >= step) {
		key[0] = key[1];
		key[1] = L;
		std::swap(slot[0], slot[1]); // the old B map is the new A
		ahead = 0;
		redraw[1] = true;
	}
	have_keys = true;
	resolution = r.resolution;
	// The terrain stands still: each map is redrawn every 8 frames (as
	// Luanti's shadow_update_frames), enough to follow the camera and the
	// nodes that are dug or placed. They take turns, so a frame redraws one
	// at most.
	static unsigned since = 0;
	if (redraw[0] || redraw[1])
		since = 0;
	else if (++since >= 4) {
		redraw[turn++ & 1] = true;
		since = 0;
	}
	float blend = (float)std::clamp(ahead / step, 0.0, 1.0);

	geometry::collect(g_draws, false);
	static std::vector<const geometry::Draw *> entities;
	entities.clear();
	for (const geometry::Draw *d : g_draws)
		if (d->object && !d->client) // not sprites or floating text
			entities.push_back(d);
	// Water lets the sunlight through: with it in the map, everything under
	// a lake would be in its shadow (and the shadows of trees on the bottom lost).
	g_draws.erase(std::remove_if(g_draws.begin(), g_draws.end(),
					  [&](const geometry::Draw *d) { return d->object || d->liquid || (d->transparent && !r.glass); }),
		g_draws.end());
	// The terrain each final map was last copied from in full, and the
	// texels the entities drawn on it since then cover.
	static unsigned long long terrain_generation[2] = {1, 1}, copied[2] = {0, 0};
	static TexelRect stamped[2];
	unsigned drawn = 0;
	for (int k = 0; k < 2; k++) {
		int i = slot[k];
		if (redraw[k] || !g_map_view[i].valid) {
			drawn = stands ? draw_point_map(g_terrain_fbo[i], r.resolution, r.point, r.point_spread, s, g_map_view[i])
				: draw_depth_map(g_terrain_fbo[i], r.resolution, R, key[k], s, g_map_view[i]);
			terrain_generation[i]++;
		}
	}
	const size_t terrain_draws = g_draws.size();
	g_draws.swap(entities);
	gl::DepthMask(1);
	for (int i = 0; i < 2; i++) {
		const TexelRect now = entity_rect(g_map_view[i], r.resolution, R);
		// Back to the bare terrain where the entities were and are now:
		// the whole map only after the terrain was redrawn.
		TexelRect restore = stamped[i].join(now);
		if (copied[i] != terrain_generation[i]) {
			restore = {0, 0, r.resolution, r.resolution};
			copied[i] = terrain_generation[i];
		}
		if (!restore.empty()) {
			gl::BindFramebuffer(GL_READ_FRAMEBUFFER, g_terrain_fbo[i]);
			gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_shadow_fbo[i]);
			gl::BlitFramebuffer(restore.x0, restore.y0, restore.x1, restore.y1, restore.x0, restore.y0, restore.x1,
				restore.y1, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
		}
		if (!now.empty())
			draw_into(g_shadow_fbo[i], r.resolution, R, g_map_view[i], false);
		stamped[i] = now;
	}
	g_slot_prev = slot[0];
	g_slot_latest = slot[1];
	s.shadow_matrix_prev = map_matrix(g_map_view[slot[0]], s);
	s.shadow_matrix = map_matrix(g_map_view[slot[1]], s);
	s.shadow_blend = blend;
	// The passes light the world from the direction the maps show.
	if (stands) {
		s.shadow_point = r.point - s.camera_pos;
		s.light_dir = s.light_body;
	} else {
		s.light_dir = (key[0] * (1.f - blend) + key[1] * blend).normalized();
	}
	s.shadow_point_spread = r.point_spread;
	s.shadow_available = true;
	s.shadow_distance = (float)R;
	s.shadow_depth_range = (float)depth_range(R);
	s.shadow_size = r.resolution;
	g_shadow_drawn = true;
	g_last_shadow = s;

	static bool logged = false;
	if (!logged && drawn > 0) {
		logged = true;
		log::info("Own shadows: %u of %zu terrain draws fall in the shadow map, plus %zu entities",
			drawn, terrain_draws, g_draws.size());
	}
}

// ---------------------------------------------------------------- G-buffer

// Is any part of map block `d` within `distance` nodes of `cam`? Entities
// and blocks without bounds count as near.
static bool within(const geometry::Draw &d, const double cam[3], double distance)
{
	if (d.object || !d.has_bounds)
		return true;
	double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
	for (int i = 0; i < 8; i++) {
		double c[3] = {(i & 1) ? d.bounds_max[0] : d.bounds_min[0], (i & 2) ? d.bounds_max[1] : d.bounds_min[1],
			(i & 4) ? d.bounds_max[2] : d.bounds_min[2]};
		double o[3];
		d.world.apply(c, o);
		for (int k = 0; k < 3; k++) {
			lo[k] = std::min(lo[k], o[k]);
			hi[k] = std::max(hi[k], o[k]);
		}
	}
	double sq = 0;
	for (int k = 0; k < 3; k++) {
		double e = std::max({lo[k] - cam[k], 0.0, cam[k] - hi[k]});
		sq += e * e;
	}
	return sq <= distance * distance;
}

struct BlendState {
	static constexpr GLenum k_state[6] = {GL_BLEND_SRC_RGB, GL_BLEND_DST_RGB, GL_BLEND_SRC_ALPHA, GL_BLEND_DST_ALPHA,
		GL_BLEND_EQUATION_RGB, GL_BLEND_EQUATION_ALPHA};
	GLint was[6];
	BlendState()
	{
		for (int i = 0; i < 6; i++)
			gl::GetIntegerv(k_state[i], &was[i]);
	}
	void restore() const
	{
		gl::BlendFuncSeparate(was[0], was[1], was[2], was[3]);
		gl::BlendEquationSeparate(was[4], was[5]);
	}
};

// Glass and liquids over the depth of what is behind: their colours blended
// as Luanti does, and the light of the nearest (its alpha is 1)
template <class MatrixFn>
static void draw_glass(MatrixFn matrix)
{
	gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_glass_fbo);
	gl::ClearColor(0.f, 0.f, 0.f, 0.f);
	gl::Clear(GL_COLOR_BUFFER_BIT);
	if (g_draws.empty())
		return;
	const BlendState blend;
	gl::Enable(GL_BLEND);
	gl::BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	gl::BlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
	gl::DepthMask(0);
	replay(GLASS, -1.f, true, matrix, true);
	gl::Disable(GL_BLEND);
	blend.restore();
	gl::DepthMask(1);
}

static void draw_gbuffer(const Request &r, GameState &s)
{
	const bool layers = r.gbuffer_layers && layer_programs();
	const bool relief = layers && r.gbuffer_relief;
	if (s.width <= 0 || s.height <= 0 || !gbuffer_target(s.width, s.height, layers, relief))
		return;
	const double cam[3] = {s.camera_pos.x, s.camera_pos.y, s.camera_pos.z};
	DMat4 view_proj = DMat4::from(s.proj * s.view);
	DMat4 world_to_clip_rel = DMat4::translation(-cam[0], -cam[1], -cam[2]);

	geometry::collect(g_draws, true);
	// Luanti writes the depth of blended surfaces too. Translucent nodes
	// (stained glass) and entities are drawn like the opaque ones, and the
	// alpha test keeps what is at least half opaque: otherwise a pass would
	// light them with what is behind. Liquids are only marked in
	// gbufferLightTex, afterwards.
	std::vector<const geometry::Draw *> liquids, translucent;
	for (const geometry::Draw *d : g_draws) {
		if (d->liquid)
			liquids.push_back(d);
		if (d->transparent)
			translucent.push_back(d);
	}
	auto drop = [](std::vector<const geometry::Draw *> &draws, auto which) {
		draws.erase(std::remove_if(draws.begin(), draws.end(), which), draws.end());
	};
	drop(g_draws, [](const geometry::Draw *d) { return d->transparent; });
	// gbuffer_distance: the G-buffer costs as much as the map Luanti draws,
	// so a pack can leave out what is far (and hidden in its fog anyway).
	// Liquids are kept at any distance: they are few, and a pack finds
	// water by them.
	if (r.gbuffer_distance > 0)
		for (auto *draws : {&g_draws, &translucent})
			drop(*draws, [&](const geometry::Draw *d) { return !d->liquid && !within(*d, cam, r.gbuffer_distance); });

	gl::ActiveTexture(GL_TEXTURE0 + 1); // the unit replay() gives uSurfaces
	gl::BindTexture(GL_TEXTURE_2D, nodes::surface_texture());
	gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_gbuffer_fbo);
	gl::Viewport(0, 0, s.width, s.height);
	gl::Enable(GL_DEPTH_TEST);
	gl::DepthFunc(GL_LEQUAL); // overlays are on the same faces as what they cover
	gl::DepthMask(1);
	gl::ColorMask(1, 1, 1, 1);
	gl::ClearDepth(1.0);
	// Each target with its own "nothing here"
	const int targets = relief ? 5 : layers ? 4 : 3;
	GLenum all[5];
	for (int i = 0; i < 5; i++)
		all[i] = GL_COLOR_ATTACHMENT0 + (GLenum)i;
	for (int i = 0; i < targets; i++) {
		GLenum one[5] = {GL_NONE, GL_NONE, GL_NONE, GL_NONE, GL_NONE};
		one[i] = all[i];
		gl::DrawBuffers(targets, one);
		if (i == GBUFFER_DATA || i == GBUFFER_RELIEF)
			gl::ClearColor(0.5f, 0.5f, 0.5f, 1.f);
		else if (i == GBUFFER_MATERIAL) // what is left out would read as the sky
			gl::ClearColor(0.f, r.gbuffer_distance > 0 ? 0.f : 1.f, 0.f, 0.f);
		else
			gl::ClearColor(0.f, 0.f, 0.f, 0.f);
		gl::Clear(GL_COLOR_BUFFER_BIT | (i ? 0u : (GLbitfield)GL_DEPTH_BUFFER_BIT));
	}
	gl::DrawBuffers(targets, all);
	auto matrix = [&](const geometry::Draw &d, float *mvp, float *normal) {
		// Camera-relative first (in double), then Luanti's projection
		DMat4 rel = world_to_clip_rel * d.world;
		to_float(view_proj * rel, mvp);
		normal_matrix(d.world, normal);
		return true;
	};
	GLint array_was = 0;
	if (layers) { // replay() binds the relief there
		gl::ActiveTexture(GL_TEXTURE0 + 2);
		gl::GetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &array_was);
	}
	replay(layers ? LAYERS : GBUFFER, 0.5f, true, matrix);
	if (layers) {
		gl::ActiveTexture(GL_TEXTURE0 + 2);
		gl::BindTexture(GL_TEXTURE_2D_ARRAY, (GLuint)array_was);
	}
	if (layers) {
		g_draws.swap(translucent);
		draw_glass(matrix);
		g_gbuffer_drawn = true;
		return;
	}

	if (!translucent.empty()) {
		// How much of the sky gets through all of them: each multiplies it
		g_draws.swap(translucent);
		const BlendState blend;
		gl::Enable(GL_BLEND);
		gl::BlendFuncSeparate(GL_ZERO, GL_SRC_COLOR, GL_ZERO, GL_SRC_COLOR);
		gl::BlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
		gl::DepthMask(0);
		gl::ColorMask(0, 0, 0, 0);
		gl::ColorMaski(2, 0, 1, 0, 0);
		replay(GBUFFER, -1.f, true, matrix);
		gl::Disable(GL_BLEND);
		blend.restore();
		gl::DepthMask(1);
		gl::ColorMask(1, 1, 1, 1);

		drop(g_draws, [](const geometry::Draw *d) { return d->liquid; });
		gl::ColorMaski(2, 1, 0, 0, 0);
		replay(GBUFFER, 0.5f, true, matrix);
		gl::ColorMask(1, 1, 1, 1);
	}

	// The liquid surfaces in front of that, in gbufferLightTex and
	// gbufferMaterialTex only: Luanti writes their depth, so a pass finds
	// them in depthTex too.
	if (!liquids.empty()) {
		g_draws.swap(liquids);
		gl::ColorMaski(0, 0, 0, 0, 0);
		gl::ColorMaski(2, 1, 0, 0, 0);
		replay(GBUFFER, -1.f, true, matrix); // with their depth: the nearest stays
		gl::ColorMask(1, 1, 1, 1);
	}
	g_gbuffer_drawn = true;
}

// ---------------------------------------------------------------- the mirror of the water

constexpr GLenum GL_CLIP_DISTANCE0_ = 0x3000;
static GLuint g_mirror_fbo = 0, g_mirror_tex[MIRROR_TEXTURES] = {};
static int g_mirror_w = 0, g_mirror_h = 0;
static bool g_mirror_drawn = false;

static bool mirror_target(int w, int h)
{
	if (g_mirror_tex[0] && g_mirror_w == w && g_mirror_h == h)
		return true;
	if (!g_mirror_fbo)
		gl::GenFramebuffers(1, &g_mirror_fbo);
	gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_mirror_fbo);
	gl::ActiveTexture(GL_TEXTURE0);
	for (int i = 0; i < MIRROR_TEXTURES; i++) {
		if (!g_mirror_tex[i])
			gl::GenTextures(1, &g_mirror_tex[i]);
		gl::BindTexture(GL_TEXTURE_2D, g_mirror_tex[i]);
		if (i == MIRROR_DEPTH)
			gl::TexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, w, h, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
		else
			gl::TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
		texture_params(GL_NEAREST);
		gl::FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, i == MIRROR_DEPTH ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0 + (GLenum)i,
			GL_TEXTURE_2D, g_mirror_tex[i], 0);
	}
	g_mirror_w = w;
	g_mirror_h = h;
	if (gl::CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
		return true;
	log::error("Prisma: the framebuffer of the water's mirror is incomplete");
	g_mirror_ok = false;
	return false;
}

static void world_bounds(const geometry::Draw &d, double lo[3], double hi[3])
{
	for (int k = 0; k < 3; k++) {
		lo[k] = 1e30;
		hi[k] = -1e30;
	}
	for (int i = 0; i < 8; i++) {
		double c[3] = {(i & 1) ? d.bounds_max[0] : d.bounds_min[0], (i & 2) ? d.bounds_max[1] : d.bounds_min[1],
			(i & 4) ? d.bounds_max[2] : d.bounds_min[2]};
		double o[3];
		d.world.apply(c, o);
		for (int k = 0; k < 3; k++) {
			lo[k] = std::min(lo[k], o[k]);
			hi[k] = std::max(hi[k], o[k]);
		}
	}
}

// A mirror is one plane: that of the water in view that shows the most
static bool water_height(const double cam[3], double &height)
{
	static double last = 1e30;
	std::map<int, double> shown; // in sixteenths of a node
	geometry::collect(g_draws, true);
	for (const geometry::Draw *d : g_draws) {
		if (!d->liquid || !d->has_bounds || d->object)
			continue;
		double lo[3], hi[3], away = 0;
		world_bounds(*d, lo, hi);
		if (hi[1] >= cam[1])
			continue;
		for (int k = 0; k < 3; k++) {
			const double e = std::max({lo[k] - cam[k], 0.0, cam[k] - hi[k]});
			away += e * e;
		}
		shown[(int)std::lround(hi[1] * 16)] += (hi[0] - lo[0]) * (hi[2] - lo[2]) / (away + 64.0);
	}
	double most = 0;
	int found = 0;
	for (auto [at, area] : shown) {
		if (std::fabs(at / 16.0 - last) < 0.01)
			area *= 1.5; // not from one to another while they show about the same
		if (area > most) {
			most = area;
			found = at;
		}
	}
	if (most <= 0)
		return false;
	height = last = found / 16.0;
	return true;
}

static void draw_mirror(const Request &r, GameState &s)
{
	const double cam[3] = {s.camera_pos.x, s.camera_pos.y, s.camera_pos.z};
	double height;
	const int w = std::max((int)std::lround(s.width * r.mirror_scale), 1);
	const int h = std::max((int)std::lround(s.height * r.mirror_scale), 1);
	if (s.width <= 0 || s.height <= 0 || !water_height(cam, height) || !mirror_programs() || !mirror_target(w, h))
		return;

	DMat4 flip = DMat4::translation(-cam[0], 2 * height - cam[1], -cam[2]);
	flip.at(1, 1) = -1;
	const DMat4 to_clip = DMat4::from(s.proj * s.view) * flip;
	geometry::collect(g_draws, false);
	g_draws.erase(std::remove_if(g_draws.begin(), g_draws.end(), [&](const geometry::Draw *d) {
		if (d->transparent || d->liquid)
			return true;
		if (r.mirror_distance > 0 && !within(*d, cam, r.mirror_distance))
			return true;
		if (r.mirror_plants > 0 && d->material == geometry::MATERIAL_PLANTS && !within(*d, cam, r.mirror_plants))
			return true;
		if (!d->has_bounds)
			return false;
		double lo[3], hi[3];
		world_bounds(*d, lo, hi);
		if (hi[1] <= height)
			return true;
		int out[5] = {};
		for (int i = 0; i < 8; i++) {
			const double c[3] = {(i & 1) ? hi[0] : lo[0], (i & 2) ? hi[1] : std::max(lo[1], height), (i & 4) ? hi[2] : lo[2]};
			double o[4];
			for (int k = 0; k < 4; k++)
				o[k] = to_clip.at(k, 0) * c[0] + to_clip.at(k, 1) * c[1] + to_clip.at(k, 2) * c[2] + to_clip.at(k, 3);
			out[0] += o[0] < -o[3];
			out[1] += o[0] > o[3];
			out[2] += o[1] < -o[3];
			out[3] += o[1] > o[3];
			out[4] += o[3] <= 0;
		}
		return std::any_of(std::begin(out), std::end(out), [](int n) { return n == 8; });
	}), g_draws.end());

	gl::ActiveTexture(GL_TEXTURE0 + 1); // the unit replay() gives uSurfaces
	gl::BindTexture(GL_TEXTURE_2D, nodes::surface_texture());
	gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_mirror_fbo);
	gl::Viewport(0, 0, w, h);
	gl::Enable(GL_DEPTH_TEST);
	gl::DepthFunc(GL_LEQUAL);
	gl::DepthMask(1);
	gl::ColorMask(1, 1, 1, 1);
	gl::ClearDepth(1.0);
	gl::ClearColor(0.f, 0.f, 0.f, 0.f);
	const GLenum into[4] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT0 + 1, GL_NONE, GL_COLOR_ATTACHMENT0 + 2};
	gl::DrawBuffers(4, into); // the numbers that build() gives the G-buffer's
	gl::Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	gl::Enable(GL_CLIP_DISTANCE0_);
	replay(MIRROR, 0.5f, true, [&](const geometry::Draw &d, float *mvp, float *normal) {
		to_float(to_clip * d.world, mvp);
		normal_matrix(d.world, normal);
		for (int c = 0; c < 4; c++)
			g_clip[c] = (float)(d.world.at(1, c) - (c == 3 ? height - 0.02 : 0.0));
		return true;
	});
	gl::Disable(GL_CLIP_DISTANCE0_);
	s.water_mirror_available = g_mirror_drawn = true;
	s.water_mirror_height = (float)height;
}

GLuint mirror_texture(MirrorTexture which)
{
	return g_mirror_drawn ? g_mirror_tex[which] : 0;
}

// ---------------------------------------------------------------- overhead map

/*
	The world seen from straight above: for every column around the camera,
	the depth of the highest thing in it (blocks, plants and leaves).
	Entities move and liquids wave (and the rain falls on them anyway), so
	they are left out. Rain, snow and puddles use it to know what is under
	a roof.

	It changes only when the world does, so it is redrawn when the camera
	has moved a quarter of its reach and, to catch dug and placed nodes,
	every 30 frames.
*/
static void draw_overhead(const Request &r, GameState &s)
{
	if (!overhead_target(r.overhead_resolution))
		return;
	const double R = r.overhead_distance;
	static unsigned age = 0;
	static double drawn_distance = 0;
	MapView &v = g_overhead_view;
	double dx = s.camera_pos.x - v.cam[0], dy = s.camera_pos.y - v.cam[1], dz = s.camera_pos.z - v.cam[2];
	bool redraw = !v.valid || drawn_distance != R || ++age >= 30 || std::sqrt(dx * dx + dz * dz) > R * 0.25 ||
		std::fabs(dy) > 32.0;
	if (redraw) {
		geometry::collect(g_draws, false);
		g_draws.erase(std::remove_if(g_draws.begin(), g_draws.end(),
						  [](const geometry::Draw *d) { return d->object || d->liquid; }),
			g_draws.end());
		draw_depth_map(g_overhead_fbo, r.overhead_resolution, R, Vec3{0, 1, 0}, s, v);
		drawn_distance = R;
		age = 0;
	}
	s.overhead_available = true;
	s.overhead_matrix = map_matrix(v, s);
	s.overhead_distance = (float)R;
	s.overhead_depth_range = (float)depth_range(R);
	s.overhead_size = r.overhead_resolution;
	g_overhead_drawn = true;
	g_last_overhead.overhead_distance = s.overhead_distance;
	g_last_overhead.overhead_depth_range = s.overhead_depth_range;
	g_last_overhead.overhead_size = s.overhead_size;
}

// ---------------------------------------------------------------- shadows from the lamps

constexpr GLenum GL_MAX_ = 0x8008;
static GLuint g_lamp_fbo = 0, g_lamp_tex = 0;
static int g_lamp_size = 0, g_lamp_layers = 0;

static bool lamp_target(int size, int layers)
{
	if (g_lamp_tex && g_lamp_size == size && g_lamp_layers == layers)
		return true;
	if (!gl::TexImage3D || !gl::FramebufferTextureLayer || !gl::has_mipmaps())
		return false;
	if (!g_lamp_fbo)
		gl::GenFramebuffers(1, &g_lamp_fbo);
	if (g_lamp_tex)
		gl::DeleteTextures(1, &g_lamp_tex);
	gl::GenTextures(1, &g_lamp_tex);
	gl::ActiveTexture(GL_TEXTURE0);
	gl::BindTexture(GL_TEXTURE_2D_ARRAY, g_lamp_tex);
	gl::TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RG8, size, size, layers, 0, GL_RG, GL_UNSIGNED_BYTE, nullptr);
	gl::TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	gl::TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	gl::TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	gl::TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	gl::TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, 4);
	g_lamp_size = size;
	g_lamp_layers = layers;
	return true;
}

GLuint lamp_shadow_texture()
{
	return g_lamp_tex;
}

void render_lamp_shadows(int most, int resolution, GameState &s)
{
	s.lamp_shadows = 0;
	most = std::min(most, GameState::LAMP_SHADOWS);
	if (most <= 0 || !s.world_available)
		return;
	static std::vector<lamps::Shadow> shadows;
	geometry::collect(g_draws, true);
	lamps::choose(g_draws, s, (size_t)most, shadows);
	if (shadows.empty() || !lamp_programs() || !lamp_target(resolution, most))
		return;
	if (!g_vao)
		gl::GenVertexArrays(1, &g_vao);
	const BlendState blend;
	gl::Disable(GL_DEPTH_TEST);
	gl::Disable(GL_CULL_FACE);
	gl::Disable(GL_SCISSOR_TEST);
	gl::Disable(GL_STENCIL_TEST);
	gl::Enable(GL_BLEND);
	gl::BlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ONE);
	gl::BlendEquationSeparate(GL_MAX_, GL_MAX_); // the nearest to the lamp
	gl::ColorMask(1, 1, 1, 1);
	gl::ClearColor(0.f, 0.f, 0.f, 0.f);
	gl::BindFramebuffer(GL_FRAMEBUFFER, g_lamp_fbo);
	gl::Viewport(0, 0, resolution, resolution);
	const double cam[3] = {s.camera_pos.x, s.camera_pos.y, s.camera_pos.z};
	int n = 0;
	for (const lamps::Shadow &shadow : shadows) {
		gl::FramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, g_lamp_tex, 0, n);
		if (!n && gl::CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
			break;
		gl::Clear(GL_COLOR_BUFFER_BIT);
		const Vec3 way = shadow.center - shadow.lamp, f = way.normalized();
		const float distance = way.length();
		const Vec3 hint = std::fabs(f.y) > 0.9f ? Vec3{0, 0, 1} : Vec3{0, 1, 0};
		auto cross = [](const Vec3 &a, const Vec3 &b) {
			return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
		};
		const Vec3 right = cross(hint, f).normalized(), up = cross(f, right);
		// Room around it for the soft edge of a lamp as big as a node
		const float sine = std::min((shadow.radius + 0.5f) / distance, 0.97f);
		const float wide = sine / std::sqrt(1 - sine * sine);
		const float nearest = std::max(distance - shadow.radius, 0.f), farthest = distance + shadow.radius;
		DMat4 view, map;
		for (int c = 0; c < 3; c++) {
			const double r = (&right.x)[c], u = (&up.x)[c], w = (&f.x)[c];
			view.at(0, c) = r / wide;
			view.at(1, c) = u / wide;
			view.at(2, c) = 0;
			view.at(3, c) = w;
			map.at(0, c) = 0.5 * (r / wide + w);
			map.at(1, c) = 0.5 * (u / wide + w);
			map.at(2, c) = w / (farthest - nearest);
			map.at(3, c) = w;
		}
		view.at(2, 2) = 0;
		view.at(3, 3) = map.at(3, 3) = 0;
		map.at(2, 3) = -nearest / (farthest - nearest);
		const DMat4 from_lamp = DMat4::translation(-shadow.lamp.x, -shadow.lamp.y, -shadow.lamp.z);
		const DMat4 world_to_clip = view * from_lamp;
		g_range[0] = nearest;
		g_range[1] = farthest;
		g_draws = shadow.draws;
		replay(LAMP, 0.5f, false, [&](const geometry::Draw &d, float *mvp, float *) {
			to_float(world_to_clip * d.world, mvp);
			return true;
		});
		s.lamp_shadow_matrix[n] = (map * from_lamp * DMat4::translation(cam[0], cam[1], cam[2])).to_float();
		s.lamp_shadow_position[n] = shadow.lamp - s.camera_pos;
		float *range = s.lamp_shadow_range[n];
		range[0] = nearest;
		range[1] = farthest;
		range[2] = 0.5f / wide;
		range[3] = shadow.weight;
		n++;
	}
	gl::Disable(GL_BLEND);
	blend.restore();
	gl::ActiveTexture(GL_TEXTURE0);
	gl::BindTexture(GL_TEXTURE_2D_ARRAY, g_lamp_tex);
	gl::GenerateMipmap(GL_TEXTURE_2D_ARRAY);
	gl::BindTexture(GL_TEXTURE_2D_ARRAY, 0);
	s.lamp_shadows = n;
}

// ---------------------------------------------------------------- entry

void render(const Request &r, GameState &s)
{
	g_shadow_drawn = g_gbuffer_drawn = g_overhead_drawn = false;
	s.shadow_available = false;
	s.overhead_available = false;
	s.water_mirror_available = g_mirror_drawn = false;
	if (!r.shadows && !r.gbuffer && !r.overhead && !r.mirror)
		return;
	if (!programs())
		return;
	if (!g_vao)
		gl::GenVertexArrays(1, &g_vao);
	gl::Disable(GL_BLEND);
	gl::Disable(GL_CULL_FACE);
	gl::Disable(GL_SCISSOR_TEST);
	gl::Disable(GL_STENCIL_TEST);
	if (r.shadows) {
		debugview::time_begin("Prisma: shadow maps");
		draw_shadow_maps(r, s);
		debugview::time_end();
	}
	if (r.overhead) {
		debugview::time_begin("Prisma: overhead map");
		draw_overhead(r, s);
		debugview::time_end();
	}
	if (r.gbuffer) {
		debugview::time_begin("Prisma: G-buffer");
		draw_gbuffer(r, s);
		debugview::time_end();
	}
	if (r.mirror) {
		debugview::time_begin("Prisma: mirror of the water");
		draw_mirror(r, s);
		debugview::time_end();
	}
}

void previous_shadow(GameState &s)
{
	if (!g_shadow_drawn)
		return;
	s.shadow_available = true;
	s.shadow_matrix_prev = map_matrix(g_map_view[g_slot_prev], s);
	s.shadow_matrix = map_matrix(g_map_view[g_slot_latest], s);
	s.shadow_blend = g_last_shadow.shadow_blend;
	s.light_dir = g_last_shadow.light_dir;
	s.shadow_point = g_last_shadow.shadow_point + g_last_shadow.camera_pos - s.camera_pos;
	s.shadow_point_spread = g_last_shadow.shadow_point_spread;
	s.shadow_distance = g_last_shadow.shadow_distance;
	s.shadow_depth_range = g_last_shadow.shadow_depth_range;
	s.shadow_size = g_last_shadow.shadow_size;
}

void previous_overhead(GameState &s)
{
	if (!g_overhead_drawn || !g_overhead_view.valid)
		return;
	s.overhead_available = true;
	s.overhead_matrix = map_matrix(g_overhead_view, s);
	s.overhead_distance = g_last_overhead.overhead_distance;
	s.overhead_depth_range = g_last_overhead.overhead_depth_range;
	s.overhead_size = g_last_overhead.overhead_size;
}

GLuint shadow_texture()
{
	return g_shadow_drawn ? g_shadow_tex[g_slot_latest] : 0;
}

GLuint shadow_texture_prev()
{
	return g_shadow_drawn ? g_shadow_tex[g_slot_prev] : 0;
}

GLuint gbuffer_texture(GbufferTexture which)
{
	return g_gbuffer_drawn ? g_targets[which] : 0;
}

GLuint overhead_texture()
{
	return g_overhead_drawn ? g_overhead_tex : 0;
}

} // namespace prisma::lighting
