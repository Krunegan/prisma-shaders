// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/render/pipeline.hpp"
#include "core/dev/developer.hpp"
#include "core/pack/api.hpp"
#include "core/audio/audio.hpp"
#include "core/ui/debugview.hpp"
#include "core/render/frame.hpp"
#include "core/render/gameshaders.hpp"
#include "common/ini.hpp"
#include "core/render/geometry.hpp"
#include "core/hooks/glapi.hpp"
#include "core/render/lighting.hpp"
#include "core/render/voxels.hpp"
#include "core/nodes/skins.hpp"
#include "common/log.hpp"
#include "core/pack/options.hpp"
#include "core/pack/passglsl.hpp"
#include "core/pack/pack.hpp"
#include "core/platform/platform.hpp"
#include "core/tracking/places.hpp"
#include "common/util.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace prisma::pipeline {

// What gbuffer_layers gives, in units of their own
constexpr int k_layer_textures = 5;
struct LayerTexture {
	const char *name;
	lighting::GbufferTexture texture;
	const char *title;
};
static constexpr LayerTexture k_layers[k_layer_textures] = {
	{"gbufferAlbedoTex", lighting::GBUFFER_ALBEDO, "G-buffer: colour without light (gbufferAlbedoTex)"},
	{"gbufferDepthTex", lighting::GBUFFER_DEPTH, "G-buffer: depth behind glass and water (gbufferDepthTex)"},
	{"gbufferGlassTex", lighting::GBUFFER_GLASS, "G-buffer: glass and liquids (gbufferGlassTex)"},
	{"gbufferGlassLightTex", lighting::GBUFFER_GLASS_LIGHT, "G-buffer: light on them (gbufferGlassLightTex)"},
	{"gbufferReliefTex", lighting::GBUFFER_RELIEF, "G-buffer: normal with relief (gbufferReliefTex)"},
};

constexpr const char *k_mirror[lighting::MIRROR_TEXTURES] = {"waterMirrorTex", "waterMirrorLightTex",
	"waterMirrorAlbedoTex", "waterMirrorDepthTex"};

struct CompiledPass {
	std::string name;
	GLuint program = 0;
	GLint color_tex = -1, depth_tex = -1, shadow_tex = -1, shadow_tex_prev = -1, gbuffer_tex = -1, target_size = -1;
	GLint sky_tex = -1, gbuffer_light_tex = -1, overhead_tex = -1, gbuffer_material_tex = -1;
	GLint layer_tex[k_layer_textures] = {-1, -1, -1, -1, -1};
	GLint mirror_tex[lighting::MIRROR_TEXTURES] = {-1, -1, -1, -1};
	GLint world_tex = -1, world_light_tex = -1, world_surface_tex = -1, lamp_shadow_tex = -1;
	GLint world_skin_tex = -1, world_skins_tex = -1, world_tiles_tex = -1;
	int target = -1; // index into g_buffers; -1 = the scene
	bool compute = false;
	bool sky = false; // `#prisma sky`
	int catchup = 0;  // `#prisma catchup N`
	GLint workgroup[3] = {1, 1, 1}; // what a group of a compute pass covers
	std::vector<GLint> buffer_tex;
	api::Locations api{};
	options::Locations opts;
};

// ---------------------------------------------------------------- state

static std::filesystem::path g_packs_dir, g_pack_dir, g_ini;
static std::string g_pack_name;
static bool g_pack_loaded = false; // a version of the pack is in use
static bool g_enabled = true;  // the on/off key
static bool g_bypass = false;  // [debug] blink
static bool g_applied = true;  // what the game shaders currently have
static bool g_rebuild_requested = false;

static pack::Pack g_pack; // the game shaders point at this one
static std::string g_signature;
static double g_next_check = 0;

static bool g_gl_ready = false;
static bool g_gl_failed = false;
static GLuint g_vao = 0, g_vs = 0;
static GLuint g_copy_tex = 0, g_copy_fbo = 0, g_out_fbo = 0;
static GLuint g_out_attached = 0;
static GLsizei g_copy_w = 0, g_copy_h = 0;

static std::vector<CompiledPass> g_passes;

// The pack's buffers: two textures each, so a pass can read what the buffer
// held (earlier this frame, or last frame) while writing its new contents.
struct RuntimeBuffer {
	pack::Buffer def;
	GLuint tex[2] = {}, fbo[2] = {};
	int current = 0; // the texture with the latest contents
	GLsizei width = 0, height = 0;
	// world = true: one 3D texture (tex[0]) on a unit of its own, which stays
	// bound for the game shaders
	GLsizei depth = 0;
	int world_unit = 0;
};
static std::vector<RuntimeBuffer> g_buffers;
static bool g_buffers_dirty = true;
constexpr int k_first_buffer_unit = 5; // 0..4: colour, depth, shadow maps (2), G-buffer
// skyTex goes after the 11 buffers a pack may have: it needs a 17th texture
// unit, which every current GPU has (OpenGL 3.2 only promises 16). Without
// it passes get the scene itself as skyTex, so skyOverlay() is zero.
constexpr int k_sky_unit = k_first_buffer_unit + 11;
static bool g_sky_unit_ok = false;
// gbufferLightTex and overheadTex after it (19 units; current GPUs have 32)
constexpr int k_light_unit = k_sky_unit + 1;
constexpr int k_overhead_unit = k_sky_unit + 2;
static bool g_extra_units_ok = false;
// and gbufferMaterialTex (20 units)
constexpr int k_material_unit = k_sky_unit + 3;
static bool g_material_unit_ok = false;
// The world grid's 3D textures and the pack's (26 units). Luanti binds nothing
// there, nor 3D textures anywhere: they are left bound for the game shaders.
constexpr int k_world_unit = api::WORLD_UNIT;
static_assert(k_world_unit > k_material_unit);
static bool g_world_units_ok = false;
static bool g_game_units_ok = false; // for the buffers with game = true
constexpr GLenum GL_TEXTURE_3D_ = 0x806F;

// The scene as it was when Luanti finished drawing the sky (see capture_sky)
static GLuint g_sky_fbo = 0, g_sky_tex = 0;
static GLsizei g_sky_w = 0, g_sky_h = 0;
static bool g_sky_valid = false; // captured this frame
static bool g_sky_painted = false; // the pack's sky (`#prisma sky`), this frame
static bool g_passes_dirty = true;
static bool g_depth_zero_to_one = false;

static void log_block(const std::string &text)
{
	std::istringstream in(text);
	std::string line;
	while (std::getline(in, line))
		if (!line.empty())
			log::info("    %s", line.c_str());
}

// ---------------------------------------------------------------- pack files

// Reads the pack from disk. On errors the previous version stays in use.
static bool load_pack()
{
	if (g_pack_name.empty())
		return false; // no pack installed
	g_signature = pack::signature(g_pack_dir);
	log::clear_recent_errors(); // the menu shows the errors of this version
	pack::Pack p = pack::load(g_pack_dir);
	for (const std::string &e : p.errors)
		log::error("%s", e.c_str());
	if (!p.errors.empty()) {
		log::error(g_pack_loaded ? "The pack has errors; the previous version is kept"
							: "The pack has errors and is not used");
		return false;
	}
	for (const std::string &w : p.warnings)
		log::info("Warning: %s", w.c_str());
	g_pack = std::move(p);
	g_pack_loaded = true;
	g_buffers_dirty = true;
	audio::set_pack(g_pack);
	options::set_pack(g_pack, g_ini);
	places::set(g_pack.places);
	gameshaders::set_pack(&g_pack, g_applied);
	g_passes_dirty = true;

	std::string game;
	for (auto &[name, gs] : g_pack.game)
		game += (game.empty() ? "" : ", ") + name;
	log::info("Pack %s: %zu pass(es); game shaders: %s", g_pack.name.c_str(), g_pack.passes.size(),
		game.empty() ? "none" : game.c_str());
	return true;
}

void init(const std::filesystem::path &base_dir)
{
	g_ini = base_dir / "prisma.ini";
	// Where packs live: next to Prisma unless prisma.ini says otherwise.
	std::string packs = ini::get(g_ini, "prisma", "packs");
	g_packs_dir = packs.empty() ? base_dir / "shaderpacks" : utf8_path(packs);
	g_pack_name = ini::get(g_ini, "prisma", "pack");
	// No pack chosen, or the chosen one is not installed: the first one there
	// is, as the launcher does
	std::vector<std::string> installed = available_packs();
	if (std::find(installed.begin(), installed.end(), g_pack_name) == installed.end()) {
		if (!g_pack_name.empty())
			log::info("The pack %s is not installed", g_pack_name.c_str());
		g_pack_name = installed.empty() ? "" : installed.front();
	}
	g_pack_dir = g_packs_dir / utf8_path(g_pack_name);
	if (g_pack_name.empty())
		log::info("No pack installed in %s: the game looks as it does without Prisma",
			to_utf8(g_packs_dir).c_str());
	else
		log::info("Active pack: %s (%s)", g_pack_name.c_str(), to_utf8(g_pack_dir).c_str());
	audio::init(g_ini);
	// Before the game compiles any shader, so the pack applies from the start.
	load_pack();
}

// ---------------------------------------------------------------- GL helpers

static std::string shader_log(GLuint shader)
{
	GLint len = 0;
	gl::GetShaderiv(shader, GL_INFO_LOG_LENGTH, &len);
	std::string s(len > 1 ? len : 1, '\0');
	gl::GetShaderInfoLog(shader, (GLsizei)s.size(), nullptr, s.data());
	return s.c_str();
}

static std::string program_log(GLuint program)
{
	GLint len = 0;
	gl::GetProgramiv(program, GL_INFO_LOG_LENGTH, &len);
	std::string s(len > 1 ? len : 1, '\0');
	gl::GetProgramInfoLog(program, (GLsizei)s.size(), nullptr, s.data());
	return s.c_str();
}

static GLuint compile(GLenum type, const std::vector<const char *> &sources, std::string &error)
{
	GLuint sh = gl::CreateShader(type);
	gl::ShaderSource(sh, (GLsizei)sources.size(), sources.data(), nullptr);
	gl::CompileShader(sh);
	GLint ok = 0;
	gl::GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		error = shader_log(sh);
		gl::DeleteShader(sh);
		return 0;
	}
	return sh;
}

static bool setup_gl()
{
	if (g_gl_ready || g_gl_failed)
		return g_gl_ready;
	if (!gl::load()) {
		g_gl_failed = true;
		log::error("OpenGL functions are missing: Prisma will not draw anything");
		return false;
	}
	GLint profile = 0;
	gl::GetIntegerv(GL_CONTEXT_PROFILE_MASK, &profile);
	gl::GetError(); // the query is invalid on some contexts; don't leave the error behind
	log::info("OpenGL context: %s profile", profile & 1 ? "core" : profile & 2 ? "compatibility" : "unknown");

	GLint units = 0;
	gl::GetIntegerv(0x8872 /* GL_MAX_TEXTURE_IMAGE_UNITS */, &units);
	g_sky_unit_ok = units > k_sky_unit;
	g_extra_units_ok = units > k_overhead_unit;
	g_material_unit_ok = units > k_material_unit;
	g_world_units_ok = units >= api::WORLD_BUFFER_UNIT + api::WORLD_BUFFERS;
	g_game_units_ok = units >= api::GAME_BUFFER_UNIT + api::GAME_BUFFERS;
	if (!g_sky_unit_ok)
		log::info("The graphics card has %d texture units: skyTex will not be available", units);
	if (!g_extra_units_ok)
		log::info("The graphics card has %d texture units: gbufferLightTex and overheadTex will not be available",
			units);
	if (g_extra_units_ok && !g_material_unit_ok)
		log::info("The graphics card has %d texture units: gbufferMaterialTex will not be available", units);

	gl::GenVertexArrays(1, &g_vao);
	gl::GenFramebuffers(1, &g_copy_fbo);
	gl::GenFramebuffers(1, &g_out_fbo);
	std::string error;
	g_vs = compile(GL_VERTEX_SHADER, {passglsl::VERTEX}, error);
	if (!g_vs) {
		g_gl_failed = true;
		log::error("The internal vertex shader does not compile:");
		log_block(error);
		return false;
	}
	g_gl_ready = true;
	return true;
}

// Compiles every pass. On any error nothing is replaced, so the previous
// version keeps running while the author fixes it.
static void build_passes(bool depth_zero_to_one)
{
	g_passes_dirty = false;
	g_depth_zero_to_one = depth_zero_to_one;

	const bool compute = gl::has_compute();
	std::string header = passglsl::fragment_header(depth_zero_to_one, g_pack.buffers, compute);
	static bool told = false;
	if (pack::uses_compute(g_pack) && !compute && !told) {
		told = true;
		log::info("This OpenGL context has no compute shaders (4.3 is needed): .comp passes do not "
				  "run, but those marked #prisma fallback do");
	}

	std::vector<CompiledPass> built;
	bool ok = true;
	for (const pack::Pass &pass : g_pack.passes) {
		// A .comp where it can run, its fallback where it can't
		if (pass.compute != compute && (pass.compute || pass.fallback))
			continue;
		std::string error;
		GLuint shader = 0;
		if (pass.compute) {
			std::string comp_header = passglsl::compute_header(depth_zero_to_one, g_pack.buffers, pass);
			shader = compile(GL_COMPUTE_SHADER, {comp_header.c_str(), pass.code.code.c_str()}, error);
		} else {
			shader = compile(GL_FRAGMENT_SHADER, {header.c_str(), pass.code.code.c_str()}, error);
		}
		if (!shader) {
			log::error("%s does not compile:", pass.name.c_str());
			log_block(pack::translate_log(error, pass.code.files));
			ok = false;
			continue;
		}
		GLuint prog = gl::CreateProgram();
		if (!pass.compute)
			gl::AttachShader(prog, g_vs);
		gl::AttachShader(prog, shader);
		gl::LinkProgram(prog);
		gl::DeleteShader(shader);
		GLint linked = 0;
		gl::GetProgramiv(prog, GL_LINK_STATUS, &linked);
		if (!linked) {
			log::error("%s does not link:", pass.name.c_str());
			log_block(pack::translate_log(program_log(prog), pass.code.files));
			gl::DeleteProgram(prog);
			ok = false;
			continue;
		}
		CompiledPass cp;
		cp.name = pass.name;
		cp.program = prog;
		cp.color_tex = gl::GetUniformLocation(prog, "colorTex");
		cp.depth_tex = gl::GetUniformLocation(prog, "depthTex");
		cp.shadow_tex = gl::GetUniformLocation(prog, "shadowTex");
		cp.gbuffer_tex = gl::GetUniformLocation(prog, "gbufferTex");
		cp.shadow_tex_prev = gl::GetUniformLocation(prog, "shadowTexPrev");
		cp.sky_tex = gl::GetUniformLocation(prog, "skyTex");
		cp.gbuffer_light_tex = gl::GetUniformLocation(prog, "gbufferLightTex");
		cp.overhead_tex = gl::GetUniformLocation(prog, "overheadTex");
		cp.gbuffer_material_tex = gl::GetUniformLocation(prog, "gbufferMaterialTex");
		for (int i = 0; i < k_layer_textures; i++)
			cp.layer_tex[i] = gl::GetUniformLocation(prog, k_layers[i].name);
		for (int i = 0; i < lighting::MIRROR_TEXTURES; i++)
			cp.mirror_tex[i] = gl::GetUniformLocation(prog, k_mirror[i]);
		cp.lamp_shadow_tex = gl::GetUniformLocation(prog, "lampShadowTex");
		cp.world_tex = gl::GetUniformLocation(prog, "worldTex");
		cp.world_light_tex = gl::GetUniformLocation(prog, "worldLightTex");
		cp.world_surface_tex = gl::GetUniformLocation(prog, "worldSurfaceTex");
		cp.world_skin_tex = gl::GetUniformLocation(prog, "worldSkinTex");
		cp.world_skins_tex = gl::GetUniformLocation(prog, "worldSkinsTex");
		cp.world_tiles_tex = gl::GetUniformLocation(prog, "worldTilesTex");
		cp.target_size = gl::GetUniformLocation(prog, "targetSize");
		for (const pack::Buffer &b : g_pack.buffers)
			cp.buffer_tex.push_back(gl::GetUniformLocation(prog, b.id.c_str()));
		for (size_t i = 0; i < g_pack.buffers.size(); i++)
			if (g_pack.buffers[i].id == pass.target)
				cp.target = (int)i;
		cp.compute = pass.compute;
		cp.sky = pass.sky;
		cp.catchup = pass.catchup;
		if (cp.compute)
			gl::GetProgramiv(prog, GL_COMPUTE_WORK_GROUP_SIZE, cp.workgroup);
		if (pass.group[0])
			std::copy(pass.group, pass.group + 3, cp.workgroup);
		cp.api.query(prog);
		cp.opts.query(prog);
		built.push_back(cp);
	}

	if (!ok) {
		for (auto &cp : built)
			gl::DeleteProgram(cp.program);
		log::error("The passes have errors; the previous version is kept");
		return;
	}
	for (auto &cp : g_passes)
		gl::DeleteProgram(cp.program);
	g_passes = std::move(built);
	if (!g_passes.empty()) {
		std::string names;
		for (auto &cp : g_passes)
			names += (names.empty() ? "" : ", ") + cp.name;
		log::info("Compiled passes: %s", names.c_str());
	}
}

// ---------------------------------------------------------------- GL state

static const GLenum k_caps[] = {GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_SCISSOR_TEST, GL_STENCIL_TEST,
	GL_POLYGON_OFFSET_FILL, GL_SAMPLE_ALPHA_TO_COVERAGE, GL_FRAMEBUFFER_SRGB, GL_RASTERIZER_DISCARD};
// colour, depth, shadow maps, G-buffer, the pack's buffers, sky, G-buffer light, overhead map, materials
constexpr int k_units = k_material_unit + 1;
static int saved_units()
{
	return g_material_unit_ok ? k_units : g_extra_units_ok ? k_overhead_unit + 1 : g_sky_unit_ok ? k_sky_unit + 1 :
		k_sky_unit;
}

// Luanti's renderer caches GL state, so everything we touch must be put back
// exactly as it was.
struct SavedState {
	GLint program, vao, draw_fbo, read_fbo, active_texture, array_buffer, renderbuffer, depth_func;
	GLint uniform_buffer, joint_buffer; // generic binding, and binding point 15 (lighting.cpp)
	GLint pixel_pack_buffer;
	GLint cull_face, front_face;
	long long joint_start, joint_size;
	GLint textures[k_units], array_texture;
	GLint viewport[4];
	GLfloat depth_clear, color_clear[4];
	GLboolean depth_mask, color_mask[4];
	GLboolean caps[sizeof(k_caps) / sizeof(k_caps[0])];

	void save()
	{
		gl::GetIntegerv(GL_CURRENT_PROGRAM, &program);
		gl::GetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
		gl::GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fbo);
		gl::GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fbo);
		gl::GetIntegerv(GL_ARRAY_BUFFER_BINDING, &array_buffer);
		gl::GetIntegerv(GL_RENDERBUFFER_BINDING, &renderbuffer);
		gl::GetIntegerv(GL_UNIFORM_BUFFER_BINDING, &uniform_buffer);
		gl::GetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pixel_pack_buffer);
		gl::GetIntegerv(GL_CULL_FACE_MODE, &cull_face);
		gl::GetIntegerv(GL_FRONT_FACE, &front_face);
		gl::GetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, 15, &joint_buffer);
		gl::GetInteger64i_v(GL_UNIFORM_BUFFER_START, 15, &joint_start);
		gl::GetInteger64i_v(GL_UNIFORM_BUFFER_SIZE, 15, &joint_size);
		gl::GetIntegerv(GL_DEPTH_FUNC, &depth_func);
		gl::GetFloatv(GL_DEPTH_CLEAR_VALUE, &depth_clear);
		gl::GetFloatv(GL_COLOR_CLEAR_VALUE, color_clear);
		gl::GetIntegerv(GL_ACTIVE_TEXTURE, &active_texture);
		for (int u = 0; u < saved_units(); u++) {
			gl::ActiveTexture(GL_TEXTURE0 + u);
			gl::GetIntegerv(GL_TEXTURE_BINDING_2D, &textures[u]);
			if (u == 0)
				gl::GetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &array_texture);
		}
		gl::GetIntegerv(GL_VIEWPORT, viewport);
		gl::GetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask);
		gl::GetBooleanv(GL_COLOR_WRITEMASK, color_mask);
		for (size_t i = 0; i < std::size(k_caps); i++)
			caps[i] = gl::IsEnabled(k_caps[i]);
	}

	void restore()
	{
		for (size_t i = 0; i < std::size(k_caps); i++)
			caps[i] ? gl::Enable(k_caps[i]) : gl::Disable(k_caps[i]);
		gl::ColorMask(color_mask[0], color_mask[1], color_mask[2], color_mask[3]);
		gl::DepthMask(depth_mask);
		gl::DepthFunc(depth_func);
		gl::ClearDepth(depth_clear);
		gl::ClearColor(color_clear[0], color_clear[1], color_clear[2], color_clear[3]);
		gl::Viewport(viewport[0], viewport[1], viewport[2], viewport[3]);
		for (int u = 0; u < saved_units(); u++) {
			gl::ActiveTexture(GL_TEXTURE0 + u);
			gl::BindTexture(GL_TEXTURE_2D, textures[u]);
			if (u == 0)
				gl::BindTexture(GL_TEXTURE_2D_ARRAY, array_texture);
		}
		gl::BindBuffer(GL_ARRAY_BUFFER, array_buffer);
		gl::BindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
		gl::CullFace(cull_face);
		gl::FrontFace(front_face);
		if (joint_size > 0)
			gl::BindBufferRange(GL_UNIFORM_BUFFER, 15, joint_buffer, (GLintptr)joint_start, (GLsizeiptr)joint_size);
		else
			gl::BindBufferBase(GL_UNIFORM_BUFFER, 15, joint_buffer);
		gl::BindBuffer(GL_UNIFORM_BUFFER, uniform_buffer);
		gl::BindBuffer(GL_PIXEL_PACK_BUFFER, pixel_pack_buffer);
		gl::ActiveTexture(active_texture);
		gl::BindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
		gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, draw_fbo);
		gl::BindVertexArray(vao);
		gl::UseProgram(program);
	}
};

// Our copy of the scene colour, and an FBO that writes into the scene's own
// colour texture (without its depth attached, so depth can be sampled).
static bool prepare_targets(const Scene &scene)
{
	const GLsizei w = scene.color.width, h = scene.color.height;
	if (!g_copy_tex || g_copy_w != w || g_copy_h != h) {
		if (g_copy_tex)
			gl::DeleteTextures(1, &g_copy_tex);
		gl::GenTextures(1, &g_copy_tex);
		gl::ActiveTexture(GL_TEXTURE0);
		gl::BindTexture(GL_TEXTURE_2D, g_copy_tex);
		gl::TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);
		gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_copy_fbo);
		gl::FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_copy_tex, 0);
		if (gl::CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
			log::error("The copy framebuffer is incomplete");
			return false;
		}
		g_copy_w = w;
		g_copy_h = h;
		log::info("Prisma textures created at %dx%d", w, h);
	}
	if (g_out_attached != scene.color.texture) {
		gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_out_fbo);
		gl::FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, scene.color.texture, 0);
		if (gl::CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
			log::error("Can't draw onto the scene texture (tex %u)", scene.color.texture);
			g_out_attached = 0;
			return false;
		}
		g_out_attached = scene.color.texture;
	}
	return true;
}

static GLenum internal_format(const std::string &f)
{
	return f == "rgba8" ? GL_RGBA8 : f == "rgba32f" ? 0x8814 /* GL_RGBA32F */ : GL_RGBA16F;
}

static void free_buffers()
{
	for (RuntimeBuffer &b : g_buffers) {
		gl::DeleteTextures(2, b.tex);
		gl::DeleteFramebuffers(2, b.fbo);
	}
	g_buffers.clear();
}

// A buffer with world = true: the size of the world grid, and wrapping around
// like it
static bool prepare_world_buffer(RuntimeBuffer &b, const voxels::Request &world)
{
	if (!g_world_units_ok || !gl::TexImage3D)
		return true; // no grid either
	if (b.tex[0] && b.width == world.width && b.height == world.height)
		return true;
	if (!b.tex[0])
		gl::GenTextures(1, b.tex);
	b.width = b.depth = world.width;
	b.height = world.height;
	voxels::restart();
	const std::vector<float> zeros((size_t)b.width * (size_t)b.height * (size_t)b.depth * 4);
	const GLenum filter = b.def.linear ? GL_LINEAR : GL_NEAREST;
	gl::ActiveTexture(GL_TEXTURE0 + (GLenum)b.world_unit);
	gl::BindTexture(GL_TEXTURE_3D_, b.tex[0]);
	while (gl::GetError())
		;
	gl::TexImage3D(GL_TEXTURE_3D_, 0, (GLint)internal_format(b.def.format), b.width, b.height, b.depth, 0, GL_RGBA,
		GL_FLOAT, zeros.data());
	const bool ok = !gl::GetError();
	if (!ok)
		log::error("The pack's buffer %s can't be created (%dx%dx%d)", b.def.id.c_str(), b.width, b.height, b.depth);
	gl::TexParameteri(GL_TEXTURE_3D_, GL_TEXTURE_MIN_FILTER, (GLint)filter);
	gl::TexParameteri(GL_TEXTURE_3D_, GL_TEXTURE_MAG_FILTER, (GLint)filter);
	for (GLenum side : {(GLenum)GL_TEXTURE_WRAP_S, (GLenum)GL_TEXTURE_WRAP_T, (GLenum)0x8072 /* GL_TEXTURE_WRAP_R */})
		gl::TexParameteri(GL_TEXTURE_3D_, side, 0x2901 /* GL_REPEAT */);
	return ok;
}

// [debug] dump_world: the pack's 3D buffers go to files too, as 32-bit floats
// (rgba, then x, y and z)
static void dump_world_buffers()
{
	for (const RuntimeBuffer &b : g_buffers) {
		const std::filesystem::path file = b.def.world ? voxels::dump_file(b.def.id) : std::filesystem::path();
		if (file.empty() || !b.tex[0] || !gl::GetTexImage)
			continue;
		std::vector<float> texels((size_t)b.width * (size_t)b.height * (size_t)b.depth * 4);
		gl::ActiveTexture(GL_TEXTURE0 + (GLenum)b.world_unit);
		gl::BindTexture(GL_TEXTURE_3D_, b.tex[0]);
		gl::GetTexImage(GL_TEXTURE_3D_, 0, GL_RGBA, GL_FLOAT, texels.data());
		std::ofstream(file, std::ios::binary)
			.write(reinterpret_cast<const char *>(texels.data()), (std::streamsize)(texels.size() * sizeof(float)));
	}
}

// (Re)creates the buffers when the pack, the scene size or the grid's changes.
// Their contents start black.
static bool prepare_buffers(GLsizei scene_w, GLsizei scene_h, const voxels::Request &world)
{
	bool ok = true;
	if (g_buffers_dirty) {
		g_buffers_dirty = false;
		free_buffers();
		for (const pack::Buffer &def : g_pack.buffers)
			g_buffers.push_back(RuntimeBuffer{def});
	}
	int world_unit = api::WORLD_BUFFER_UNIT;
	for (RuntimeBuffer &b : g_buffers) {
		if (b.def.world) {
			b.world_unit = world_unit++;
			ok &= prepare_world_buffer(b, world);
			continue;
		}
		GLsizei w = b.def.width > 0 ? b.def.width : std::max(1, (int)std::lround(scene_w * b.def.scale));
		GLsizei h = b.def.height > 0 ? b.def.height : std::max(1, (int)std::lround(scene_h * b.def.scale));
		if (b.tex[0] && b.width == w && b.height == h)
			continue;
		if (b.tex[0]) {
			gl::DeleteTextures(2, b.tex);
			gl::DeleteFramebuffers(2, b.fbo);
		}
		gl::GenTextures(2, b.tex);
		gl::GenFramebuffers(2, b.fbo);
		GLenum filter = b.def.linear ? GL_LINEAR : GL_NEAREST;
		bool mipmaps = b.def.mipmaps && gl::has_mipmaps();
		GLenum min_filter = !mipmaps ? filter : b.def.linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST;
		for (int k = 0; k < 2; k++) {
			gl::ActiveTexture(GL_TEXTURE0);
			gl::BindTexture(GL_TEXTURE_2D, b.tex[k]);
			gl::TexImage2D(GL_TEXTURE_2D, 0, internal_format(b.def.format), w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
			gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min_filter);
			gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
			gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
			gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, b.fbo[k]);
			gl::FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, b.tex[k], 0);
			if (gl::CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
				log::error("The pack's buffer %s can't be created", b.def.id.c_str());
				ok = false;
			}
			gl::ColorMask(1, 1, 1, 1);
			gl::ClearColor(0, 0, 0, 0);
			gl::Clear(GL_COLOR_BUFFER_BIT);
			if (mipmaps)
				gl::GenerateMipmap(GL_TEXTURE_2D); // the smaller levels must exist to be sampled
		}
		b.width = w;
		b.height = h;
		b.current = 0;
	}
	return ok;
}

void on_texture_deleted(GLuint texture)
{
	// The scene texture goes away when the player leaves the world (and on
	// resizes). Its number may come back for the next one, so drop the
	// attachment now; otherwise Prisma would keep drawing into a dead texture.
	if (texture != 0 && texture == g_out_attached)
		g_out_attached = 0;
}

// ---------------------------------------------------------------- render

// The pack's buffers and the world grid, where the pass expects them
static void bind_buffers(const CompiledPass &p, bool world_available)
{
	for (size_t i = 0; i < g_buffers.size() && i < p.buffer_tex.size(); i++) {
		const RuntimeBuffer &b = g_buffers[i];
		const int unit = b.def.world ? b.world_unit : k_first_buffer_unit + (int)i;
		if (!b.def.world || g_world_units_ok) {
			gl::ActiveTexture(GL_TEXTURE0 + (GLenum)unit);
			gl::BindTexture(b.def.world ? GL_TEXTURE_3D_ : GL_TEXTURE_2D, b.tex[b.current]);
		}
		if (p.buffer_tex[i] >= 0)
			gl::Uniform1i(p.buffer_tex[i], unit);
	}
	// A sampler3D can't share a unit with a sampler2D, not even unused
	if (g_world_units_ok) {
		gl::ActiveTexture(GL_TEXTURE0 + k_world_unit);
		gl::BindTexture(GL_TEXTURE_3D_, world_available ? voxels::texture() : 0);
		gl::ActiveTexture(GL_TEXTURE0 + k_world_unit + 1);
		gl::BindTexture(GL_TEXTURE_3D_, world_available ? voxels::light_texture() : 0);
	}
	auto more = [&](GLint sampler, int unit, GLenum target, GLuint texture) {
		gl::ActiveTexture(GL_TEXTURE0 + (GLenum)unit);
		gl::BindTexture(target, world_available ? texture : 0);
		if (sampler >= 0)
			gl::Uniform1i(sampler, unit);
	};
	more(p.world_surface_tex, api::WORLD_SURFACE_UNIT, GL_TEXTURE_3D_, voxels::surface_texture());
	more(p.world_skin_tex, api::WORLD_SKIN_UNIT, GL_TEXTURE_3D_, voxels::skin_texture());
	more(p.world_skins_tex, api::SKINS_UNIT, GL_TEXTURE_2D, nodes::skins_texture());
	more(p.world_tiles_tex, api::TILES_UNIT, GL_TEXTURE_2D, nodes::tiles_texture());
	if (p.world_tex >= 0)
		gl::Uniform1i(p.world_tex, k_world_unit);
	if (p.world_light_tex >= 0)
		gl::Uniform1i(p.world_light_tex, k_world_unit + 1);
}

// The buffers with game = true stay bound for the game's shaders
static void leave_game_buffers()
{
	if (!g_game_units_ok)
		return;
	int unit = api::GAME_BUFFER_UNIT;
	for (const RuntimeBuffer &b : g_buffers)
		if (b.def.game) {
			gl::ActiveTexture(GL_TEXTURE0 + (GLenum)unit++);
			gl::BindTexture(GL_TEXTURE_2D, b.tex[b.current]);
		}
}

bool has_sky()
{
	return g_enabled && !g_bypass && !g_passes_dirty && !g_buffers_dirty && g_sky_unit_ok &&
		std::any_of(g_passes.begin(), g_passes.end(), [](const CompiledPass &p) { return p.sky; });
}

// The passes with `#prisma sky`, into the bound framebuffer. The caller has
// saved the GL state, and g_sky_tex holds Luanti's sky.
static void paint_sky(const GameState &state, GLint x, GLint y, GLsizei w, GLsizei h)
{
	g_sky_painted = true;
	for (GLenum cap : k_caps)
		gl::Disable(cap);
	gl::DepthMask(0);
	gl::ColorMask(1, 1, 1, 0); // see render()
	gl::BindVertexArray(g_vao);
	gl::Viewport(x, y, w, h);
	bool read = false;
	for (const CompiledPass &p : g_passes) {
		read |= !p.sky && p.sky_tex >= 0;
		if (!p.sky)
			continue;
		gl::UseProgram(p.program);
		bind_buffers(p, state.world_available);
		gl::ActiveTexture(GL_TEXTURE0 + k_sky_unit);
		gl::BindTexture(GL_TEXTURE_2D, g_sky_tex);
		for (GLint loc : {p.color_tex, p.sky_tex})
			if (loc >= 0)
				gl::Uniform1i(loc, k_sky_unit);
		if (p.target_size >= 0)
			gl::Uniform2f(p.target_size, (float)w, (float)h);
		api::upload(p.api, state);
		options::upload(p.opts);
		gl::DrawArrays(GL_TRIANGLES, 0, 3);
	}
	if (read)
		capture_sky(x, y, w, h); // skyOverlay() compares with the sky that is there
}

void render_sky(const GameState &state, GLint x, GLint y, GLsizei w, GLsizei h)
{
	if (!has_sky() || !g_sky_valid || w <= 0 || h <= 0)
		return;
	SavedState saved;
	saved.save();
	paint_sky(state, x, y, w, h);
	saved.restore();
}

// A number from pack.toml, or the current value of the option it names.
static double setting(const pack::Setting &s)
{
	if (s.option.empty())
		return s.number;
	const auto &defs = options::defs();
	for (size_t i = 0; i < defs.size(); i++) {
		if (defs[i].id != s.option)
			continue;
		double v = options::value(i);
		if (defs[i].type == pack::OptionDef::Choice) {
			// The number the pack gives the chosen value, or its text read as one ("2048")
			size_t k = (size_t)v;
			if (k < s.numbers.size())
				return s.numbers[k];
			if (k < defs[i].numbers.size())
				return defs[i].numbers[k];
			return k < defs[i].values.size() ? std::atof(defs[i].values[k].c_str()) : 0;
		}
		return v;
	}
	return s.number;
}

// ---------------------------------------------------------------- sound

// The pack's sound buffer (audio.hpp) goes to the CPU through a ring of
// pixel buffers and is used a couple of frames later, so reading it never
// makes the CPU wait for the GPU.
constexpr int k_sound_ring = 3;
static GLuint g_sound_pbo[k_sound_ring] = {};
static int g_sound_bytes[k_sound_ring] = {}; // what each holds (0 = nothing yet)
static int g_sound_w[k_sound_ring] = {}, g_sound_h[k_sound_ring] = {};
static int g_sound_slot = 0;
static std::vector<float> g_sound_texels;

static void read_sound_buffer()
{
	if (g_pack.sounds.empty())
		return;
	const RuntimeBuffer *b = nullptr;
	for (const RuntimeBuffer &rb : g_buffers)
		if (rb.def.id == g_pack.sound_buffer)
			b = &rb;
	if (!b || b->width <= 0 || b->height <= 0)
		return;
	if (!g_sound_pbo[0])
		gl::GenBuffers(k_sound_ring, g_sound_pbo);

	// This frame's copy, queued on the GPU
	const int bytes = b->width * b->height * 4 * (int)sizeof(float);
	int slot = g_sound_slot;
	gl::BindBuffer(GL_PIXEL_PACK_BUFFER, g_sound_pbo[slot]);
	if (g_sound_bytes[slot] != bytes)
		gl::BufferData(GL_PIXEL_PACK_BUFFER, bytes, nullptr, GL_STREAM_READ);
	gl::BindFramebuffer(GL_READ_FRAMEBUFFER, b->fbo[b->current]);
	gl::ReadPixels(0, 0, b->width, b->height, GL_RGBA, GL_FLOAT, nullptr);
	g_sound_bytes[slot] = bytes;
	g_sound_w[slot] = b->width;
	g_sound_h[slot] = b->height;

	// The oldest one, finished by now
	int oldest = (slot + 1) % k_sound_ring;
	g_sound_slot = oldest;
	if (g_sound_bytes[oldest] > 0) {
		gl::BindBuffer(GL_PIXEL_PACK_BUFFER, g_sound_pbo[oldest]);
		if (const void *data = gl::MapBufferRange(GL_PIXEL_PACK_BUFFER, 0, g_sound_bytes[oldest], GL_MAP_READ_BIT)) {
			const float *f = static_cast<const float *>(data);
			g_sound_texels.assign(f, f + g_sound_bytes[oldest] / sizeof(float));
			gl::UnmapBuffer(GL_PIXEL_PACK_BUFFER);
			audio::update(g_sound_texels.data(), g_sound_w[oldest], g_sound_h[oldest]);
		}
	}
	gl::BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
}

// Transparent black, for what the pack did not ask for
static GLuint nothing_texture()
{
	static GLuint texture = 0;
	if (!texture) {
		const unsigned char none[4] = {};
		gl::GenTextures(1, &texture);
		gl::BindTexture(GL_TEXTURE_2D, texture);
		gl::TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, none);
		gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	}
	return texture;
}

// Every texture a pass can read, for the texture viewer (debugview.hpp).
// Unavailable ones are listed too, with texture 0.
static std::vector<debugview::Source> debug_sources(const Scene &scene, const GameState &s)
{
	using debugview::Source;
	std::vector<Source> list;
	auto add = [&](const std::string &name, GLuint texture, debugview::Kind kind, int w, int h, int levels = 1) {
		list.push_back(Source{name, w > 0 && h > 0 ? texture : 0, kind, w, h, levels});
	};
	const int w = scene.color.width, h = scene.color.height;
	bool sky = g_sky_valid && g_sky_w == w && g_sky_h == h;
	add("Scene (colorTex)", scene.color.texture, debugview::KIND_COLOR, w, h);
	add("Depth (depthTex)", scene.depth.texture, debugview::KIND_DEPTH, w, h);
	add("Sky (skyTex)", sky ? g_sky_tex : 0, debugview::KIND_COLOR, w, h);
	add("G-buffer: normal and sun (gbufferTex)", lighting::gbuffer_texture(lighting::GBUFFER_DATA), debugview::KIND_COLOR,
		s.width, s.height);
	add("G-buffer: light (gbufferLightTex)", lighting::gbuffer_texture(lighting::GBUFFER_LIGHT), debugview::KIND_COLOR,
		s.width, s.height);
	add("G-buffer: material (gbufferMaterialTex)", lighting::gbuffer_texture(lighting::GBUFFER_MATERIAL),
		debugview::KIND_MATERIAL, s.width, s.height);
	for (const LayerTexture &l : k_layers)
		add(l.title, lighting::gbuffer_texture(l.texture), l.texture == lighting::GBUFFER_DEPTH ? debugview::KIND_DEPTH
			: debugview::KIND_COLOR, s.width, s.height);
	for (int i = 0; i < lighting::MIRROR_TEXTURES; i++)
		add(std::string("Mirror of the water (") + k_mirror[i] + ")", lighting::mirror_texture((lighting::MirrorTexture)i),
			i == lighting::MIRROR_DEPTH ? debugview::KIND_DEPTH : debugview::KIND_COLOR, s.width, s.height);
	add("Shadows (shadowTex)", lighting::shadow_texture(), debugview::KIND_DEPTH_MAP, s.shadow_size, s.shadow_size);
	add("Previous shadows (shadowTexPrev)", lighting::shadow_texture_prev(), debugview::KIND_DEPTH_MAP,
		s.shadow_size, s.shadow_size);
	add("Overhead map (overheadTex)", lighting::overhead_texture(), debugview::KIND_DEPTH_MAP, s.overhead_size,
		s.overhead_size);
	for (const RuntimeBuffer &b : g_buffers) {
		if (b.def.world)
			continue; // the viewer shows 2D textures
		int levels = 1;
		if (b.def.mipmaps && gl::has_mipmaps())
			while ((std::max(b.width, b.height) >> levels) > 0)
				levels++;
		add("Buffer " + b.def.id, b.tex[b.current], debugview::KIND_COLOR, b.width, b.height, levels);
	}
	return list;
}

void render(const Scene &scene, const GameState &game_state)
{
	if (!g_enabled || g_bypass)
		return;
	static bool warned_scene = false;
	if (!scene.color.texture || !scene.depth.texture || scene.color.width <= 0) {
		// Drawn straight to the window: from the next frame on Prisma's
		// stand-in screen (screen.cpp) takes its place, nothing to report.
		if (!warned_scene && scene.fbo != 0) {
			warned_scene = true;
			log::error("The scene is not drawn to textures (FBO %u): Prisma can't apply the pack.", scene.fbo);
		}
		return;
	}
	if (!setup_gl())
		return;
	if (g_passes_dirty || game_state.depth_zero_to_one != g_depth_zero_to_one)
		build_passes(game_state.depth_zero_to_one);
	if (g_passes.empty())
		return;
	debugview::frame_begin();

	SavedState saved;
	saved.save();

	// Prisma's own shadow map and G-buffer, drawn before the passes
	GameState state = game_state;
	lighting::Request request;
	request.shadows = g_pack.shadows;
	request.resolution = std::clamp((int)setting(g_pack.shadow_resolution), 256, 8192);
	request.distance = (float)std::clamp(setting(g_pack.shadow_distance), 8.0, 1000.0);
	request.glass = g_pack.shadow_glass;
	request.gbuffer = g_pack.gbuffer;
	request.gbuffer_layers = g_pack.gbuffer_layers;
	request.gbuffer_relief = setting(g_pack.gbuffer_relief) > 0.0;
	request.gbuffer_distance = (float)std::max(setting(g_pack.gbuffer_distance), 0.0);
	request.overhead = g_pack.overhead;
	request.overhead_resolution = std::clamp((int)setting(g_pack.overhead_resolution), 128, 4096);
	request.overhead_distance = (float)std::clamp(setting(g_pack.overhead_distance), 8.0, 512.0);
	request.mirror = g_pack.water_mirror && setting(g_pack.water_mirror_scale) > 0.0;
	request.mirror_scale = (float)std::clamp(setting(g_pack.water_mirror_scale), 0.1, 1.0);
	request.mirror_distance = (float)std::max(setting(g_pack.water_mirror_distance), 0.0);
	request.mirror_plants = (float)std::max(setting(g_pack.water_mirror_plants), 0.0);
	// Under a sky the game hides there is no sun; a pack can bring its own
	// light ([shadows] hidden_sky_light): the shadow maps are drawn
	// from it and the passes get it as lightDirection
	const pack::Place *place = places::current(state);
	if (place && place->lit && g_pack.shadows) {
		request.hidden_light = true;
		request.point_spread = (float)place->spread;
		request.point = {(float)place->light[0], (float)place->light[1], (float)place->light[2]};
		state.light_dir = state.light_body = state.sun_dir = (request.point - state.camera_pos).normalized();
		state.moon_dir = -state.light_dir;
	} else if (state.sky_hidden && g_pack.shadows && g_pack.hidden_sky_light) {
		Vec3 L = Vec3{(float)g_pack.hidden_sky_dir[0], (float)g_pack.hidden_sky_dir[1],
			(float)g_pack.hidden_sky_dir[2]}.normalized();
		state.light_dir = state.light_body = state.sun_dir = L;
		state.moon_dir = -L;
		request.hidden_light = true;
	}
	// From a known state: Luanti may leave polygon offset (its own shadow
	// pass), alpha-to-coverage, colour masks... enabled.
	for (size_t i = 0; i < std::size(k_caps); i++)
		gl::Disable(k_caps[i]);
	gl::ColorMask(1, 1, 1, 1);
	lighting::render(request, state);
	voxels::Request world;
	world.world = g_pack.world && g_world_units_ok;
	auto bricks = [](double nodes, int most) { return std::clamp((int)std::lround(nodes / 16.0), 2, most) * 16; };
	const double wide = setting(g_pack.world_width_override), high = setting(g_pack.world_height_override);
	world.width = bricks(wide > 0 ? wide : setting(g_pack.world_width), 16);
	world.height = bricks(high > 0 ? high : setting(g_pack.world_height), 16);
	debugview::time_begin("Prisma: world grid");
	voxels::render(world, state);
	debugview::time_end();
	if (g_pack.lamp_shadows) {
		debugview::time_begin("Prisma: shadows from lamps");
		lighting::render_lamp_shadows((int)std::lround(setting(g_pack.lamp_shadow_count)),
			std::clamp((int)setting(g_pack.lamp_shadow_resolution), 32, 512), state);
		debugview::time_end();
	}
	debugview::set_state(state);

	if (prepare_targets(scene) && prepare_buffers(scene.color.width, scene.color.height, world)) {
		const GLsizei w = scene.color.width, h = scene.color.height;
		for (size_t i = 0; i < std::size(k_caps); i++)
			gl::Disable(k_caps[i]);
		gl::DepthMask(0);
		gl::BindVertexArray(g_vao);

		// Only sky this frame: nothing marked its end (see frame.cpp)
		if (scene.only_sky && !g_sky_painted && has_sky()) {
			gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_out_fbo);
			capture_sky(0, 0, w, h);
			if (g_sky_valid)
				paint_sky(state, 0, 0, w, h);
		}

		bool copy_valid = false; // g_copy_tex holds the scene as it is now
		for (const CompiledPass &p : g_passes) {
			if (p.sky)
				continue;
			debugview::time_begin(p.name);
			if (!copy_valid && (p.color_tex >= 0 || p.sky_tex >= 0)) {
				gl::BindFramebuffer(GL_READ_FRAMEBUFFER, g_out_fbo);
				gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_copy_fbo);
				gl::BlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
				copy_valid = true;
			}

			RuntimeBuffer *target = p.target >= 0 && p.target < (int)g_buffers.size() ? &g_buffers[p.target] : nullptr;
			if (target && target->def.world && !state.world_available) {
				debugview::time_end();
				continue;
			}
			if (p.compute && target) {
				// In place: the image is the buffer's latest texture
				gl::BindImageTexture(0, target->tex[target->current], 0, target->def.world, 0, GL_READ_WRITE,
					internal_format(target->def.format));
			} else if (target) {
				gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, target->fbo[1 - target->current]);
				gl::Viewport(0, 0, target->width, target->height);
				gl::ColorMask(1, 1, 1, 1);
			} else {
				gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_out_fbo);
				gl::Viewport(0, 0, w, h);
				// Alpha is left alone: Luanti's later passes may rely on it.
				gl::ColorMask(1, 1, 1, 0);
			}
			gl::UseProgram(p.program);
			bind_buffers(p, state.world_available);
			if (p.target_size >= 0)
				gl::Uniform2f(p.target_size, (float)(target ? target->width : w), (float)(target ? target->height : h));
			gl::ActiveTexture(GL_TEXTURE0);
			gl::BindTexture(GL_TEXTURE_2D, g_copy_tex);
			gl::ActiveTexture(GL_TEXTURE0 + 1);
			gl::BindTexture(GL_TEXTURE_2D, scene.depth.texture);
			gl::ActiveTexture(GL_TEXTURE0 + 2);
			gl::BindTexture(GL_TEXTURE_2D, lighting::shadow_texture());
			gl::ActiveTexture(GL_TEXTURE0 + 3);
			gl::BindTexture(GL_TEXTURE_2D, lighting::gbuffer_texture(lighting::GBUFFER_DATA));
			gl::ActiveTexture(GL_TEXTURE0 + 4);
			gl::BindTexture(GL_TEXTURE_2D, lighting::shadow_texture_prev());
			if (p.shadow_tex_prev >= 0)
				gl::Uniform1i(p.shadow_tex_prev, 4);
			if (g_sky_unit_ok) {
				gl::ActiveTexture(GL_TEXTURE0 + k_sky_unit);
				// Without a capture of the right size, the scene itself: no overlay
				bool sky = g_sky_valid && g_sky_w == w && g_sky_h == h;
				gl::BindTexture(GL_TEXTURE_2D, sky ? g_sky_tex : g_copy_tex);
			}
			if (p.sky_tex >= 0)
				gl::Uniform1i(p.sky_tex, g_sky_unit_ok ? k_sky_unit : 0);
			if (g_extra_units_ok) {
				gl::ActiveTexture(GL_TEXTURE0 + k_light_unit);
				gl::BindTexture(GL_TEXTURE_2D, lighting::gbuffer_texture(lighting::GBUFFER_LIGHT));
				gl::ActiveTexture(GL_TEXTURE0 + k_overhead_unit);
				gl::BindTexture(GL_TEXTURE_2D, lighting::overhead_texture());
			}
			// Without the units, unit 4 (a depth texture or nothing): reads as "no data"
			if (p.gbuffer_light_tex >= 0)
				gl::Uniform1i(p.gbuffer_light_tex, g_extra_units_ok ? k_light_unit : 4);
			if (p.overhead_tex >= 0)
				gl::Uniform1i(p.overhead_tex, g_extra_units_ok ? k_overhead_unit : 4);
			if (g_material_unit_ok) {
				gl::ActiveTexture(GL_TEXTURE0 + k_material_unit);
				gl::BindTexture(GL_TEXTURE_2D, lighting::gbuffer_texture(lighting::GBUFFER_MATERIAL));
			}
			if (p.gbuffer_material_tex >= 0)
				gl::Uniform1i(p.gbuffer_material_tex, g_material_unit_ok ? k_material_unit : 4);
			for (int i = 0; i < k_layer_textures; i++) {
				if (p.layer_tex[i] < 0)
					continue;
				GLuint texture = lighting::gbuffer_texture(k_layers[i].texture);
				if (!texture && k_layers[i].texture == lighting::GBUFFER_DEPTH)
					texture = scene.depth.texture;
				gl::ActiveTexture(GL_TEXTURE0 + (GLenum)(api::GBUFFER_LAYER_UNIT + i));
				gl::BindTexture(GL_TEXTURE_2D, texture ? texture : nothing_texture());
				gl::Uniform1i(p.layer_tex[i], api::GBUFFER_LAYER_UNIT + i);
			}
			for (int i = 0; i < lighting::MIRROR_TEXTURES; i++) {
				if (p.mirror_tex[i] < 0)
					continue;
				const GLuint texture = lighting::mirror_texture((lighting::MirrorTexture)i);
				gl::ActiveTexture(GL_TEXTURE0 + (GLenum)(api::WATER_MIRROR_UNIT + i));
				gl::BindTexture(GL_TEXTURE_2D, texture ? texture : nothing_texture());
				gl::Uniform1i(p.mirror_tex[i], api::WATER_MIRROR_UNIT + i);
			}
			if (p.lamp_shadow_tex >= 0) {
				gl::ActiveTexture(GL_TEXTURE0 + api::LAMP_SHADOW_UNIT);
				gl::BindTexture(GL_TEXTURE_2D_ARRAY, lighting::lamp_shadow_texture());
				gl::Uniform1i(p.lamp_shadow_tex, api::LAMP_SHADOW_UNIT);
			}
			if (p.color_tex >= 0)
				gl::Uniform1i(p.color_tex, 0);
			if (p.depth_tex >= 0)
				gl::Uniform1i(p.depth_tex, 1);
			if (p.shadow_tex >= 0)
				gl::Uniform1i(p.shadow_tex, 2);
			if (p.gbuffer_tex >= 0)
				gl::Uniform1i(p.gbuffer_tex, 3);
			api::upload(p.api, state);
			options::upload(p.opts);
			if (p.compute && target) {
				auto groups = [](GLsizei size, GLint local) { return (GLuint)((size + local - 1) / std::max(local, 1)); };
				// While the grid is new, what passes work out bit by bit is
				// done in a few frames. For them frameCounter counts runs.
				const int runs = p.catchup ? std::min(p.catchup, state.world_runs) : 1;
				for (int run = 0; run < runs; run++) {
					if (p.catchup && p.api.loc[api::F_frameCounter] >= 0)
						gl::Uniform1i(p.api.loc[api::F_frameCounter], state.world_turn + run);
					if (run == 1 && p.api.loc[api::F_prevWorldOrigin] >= 0)
						gl::Uniform3f(p.api.loc[api::F_prevWorldOrigin], state.world_origin.x, state.world_origin.y,
							state.world_origin.z);
					gl::DispatchCompute(groups(target->width, p.workgroup[0]), groups(target->height, p.workgroup[1]),
						target->def.world ? groups(target->depth, p.workgroup[2]) : 1);
					// What it wrote, visible to every later read (samplers, images, read-backs)
					gl::MemoryBarrier(GL_ALL_BARRIER_BITS);
				}
				gl::BindImageTexture(0, 0, 0, 0, 0, GL_READ_WRITE, GL_RGBA16F);
			} else {
				gl::DrawArrays(GL_TRIANGLES, 0, 3);
			}
			if (target) {
				if (!p.compute)
					target->current = 1 - target->current;
				if (target->def.mipmaps && gl::has_mipmaps()) {
					gl::ActiveTexture(GL_TEXTURE0);
					gl::BindTexture(GL_TEXTURE_2D, target->tex[target->current]);
					gl::GenerateMipmap(GL_TEXTURE_2D);
				}
			} else {
				copy_valid = false;
			}
			debugview::time_end(); // the pass's cost includes its mipmaps
		}
		debugview::frame_end();
		leave_game_buffers();
		dump_world_buffers();
		read_sound_buffer();
		if (debugview::viewer_wanted())
			debugview::render(debug_sources(scene, state), state);
	}

	saved.restore();
}

// ---------------------------------------------------------------- control

static bool g_switch_requested = false;

static void rebuild_game_shaders()
{
	gameshaders::rebuild_all();
	geometry::reapply_overrides();
}

// The game shaders are rebuilt whenever what should be applied changes.
static void sync_game_shaders()
{
	bool want = g_enabled && !g_bypass;
	geometry::set_record_draws(want && (g_pack.shadows || g_pack.gbuffer || g_pack.overhead || g_pack.world));
	voxels::set_enabled(want && g_pack.world);
	geometry::set_hide_clouds(want && g_pack.hide_clouds);
	geometry::set_hide_shadows(want && g_pack.hide_shadows);
	geometry::set_hide_volumetric_light(want && g_pack.hide_volumetric_light);
	frame::set_hide_underwater(want && g_pack.hide_underwater);
	if (want == g_applied)
		return;
	g_applied = want;
	gameshaders::set_pack(&g_pack, g_applied);
	rebuild_game_shaders();
}

bool active()
{
	return g_enabled && !g_bypass;
}

bool enabled()
{
	return g_enabled;
}

void set_enabled(bool on)
{
	if (on == g_enabled)
		return;
	g_enabled = on;
	log::info("Prisma %s", g_enabled ? "on" : "off");
}

void set_bypass(bool bypass)
{
	g_bypass = bypass;
}

const pack::Pack &current_pack()
{
	return g_pack;
}

const std::string &selected_pack()
{
	return g_pack_name;
}

std::vector<std::string> available_packs()
{
	namespace fs = std::filesystem;
	std::vector<std::string> names;
	std::error_code ec;
	for (auto &e : fs::directory_iterator(g_packs_dir, ec)) {
		if (!e.is_directory())
			continue;
		const fs::path &p = e.path();
		if (fs::exists(p / "pack.toml") || fs::is_directory(p / "passes") || fs::is_directory(p / "game"))
			names.push_back(to_utf8(p.filename()));
	}
	std::sort(names.begin(), names.end());
	return names;
}

void select_pack(const std::string &name)
{
	if (name == g_pack_name)
		return;
	g_pack_name = name;
	g_pack_dir = g_packs_dir / utf8_path(name);
	ini::set(g_ini, "prisma", "pack", name);
	log::info("Active pack: %s", name.c_str());
	g_switch_requested = true; // loaded at the end of the frame
}

void options_changed(bool recompile)
{
	if (recompile)
		g_rebuild_requested = true;
}

void open_pack_folder()
{
	platform::open_folder(g_pack_dir);
}

void capture_sky(GLint x, GLint y, GLsizei w, GLsizei h)
{
	if (!g_enabled || g_bypass || w <= 0 || h <= 0 || !setup_gl() || !g_sky_unit_ok)
		return;
	GLint draw = 0, read = 0, texture = 0;
	gl::GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
	gl::GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
	if (draw == 0)
		return; // the real window: nothing to read back reliably
	if (!g_sky_tex || g_sky_w != w || g_sky_h != h) {
		gl::GetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
		if (!g_sky_tex) {
			gl::GenTextures(1, &g_sky_tex);
			gl::GenFramebuffers(1, &g_sky_fbo);
		}
		gl::BindTexture(GL_TEXTURE_2D, g_sky_tex);
		gl::TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
		gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		gl::TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		gl::BindTexture(GL_TEXTURE_2D, texture);
		gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_sky_fbo);
		gl::FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_sky_tex, 0);
		g_sky_w = w;
		g_sky_h = h;
	}
	// A blit honours the scissor test
	GLboolean scissor = gl::IsEnabled(GL_SCISSOR_TEST);
	gl::Disable(GL_SCISSOR_TEST);
	gl::BindFramebuffer(GL_READ_FRAMEBUFFER, draw);
	gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_sky_fbo);
	gl::BlitFramebuffer(x, y, x + w, y + h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	gl::BindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
	gl::BindFramebuffer(GL_READ_FRAMEBUFFER, read);
	if (scissor)
		gl::Enable(GL_SCISSOR_TEST);
	g_sky_valid = true;
}

void on_frame_end()
{
	g_sky_valid = false;
	g_sky_painted = false;
	audio::on_frame_end();
	sync_game_shaders();

	if (g_switch_requested) {
		g_switch_requested = false;
		if (load_pack())
			rebuild_game_shaders();
	}
	if (g_rebuild_requested) {
		// A #define option changed: everything that includes the options
		g_rebuild_requested = false;
		g_passes_dirty = true;
		rebuild_game_shaders();
	}

	// Reload on save, in developer mode only: it
	// reads the pack's folder twice a second on this thread.
	if (developer::enabled() && !g_pack_name.empty() && uptime() >= g_next_check) {
		g_next_check = uptime() + 0.5;
		if (pack::signature(g_pack_dir) != g_signature) {
			log::info("Pack changed, reloading");
			if (load_pack())
				rebuild_game_shaders();
		}
	}
}

} // namespace prisma::pipeline
