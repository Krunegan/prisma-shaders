// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
/*
	Prisma's own lighting data, drawn from the geometry recorded by
	geometry.cpp, for packs that ask for it in pack.toml:

	  * a shadow map: the world seen from the sun (or the moon at night),
	    depth only, covering a square around the camera. Independent of
	    Luanti's dynamic shadows.
	  * a G-buffer: for every pixel of the scene, the surface normal and how
	    much of its light comes from the sky (Luanti's vertex light), which a
	    pass cannot recover from the final colour; in a second target, the
	    sky and torch light levels and whether a liquid surface is there; in
	    a third, what kind of thing each pixel is (geometry::Material).
	  * a mirror: the world above the nearest water, upside down under its
	    surface, as the camera would see it there. A pass finds the
	    reflection of any point, also of what the screen doesn't show.
	  * an overhead map: the world seen from straight above, depth only, to
	    know what is under a roof (rain, snow).
*/
#include "core/hooks/gl_defs.hpp"
#include "core/tracking/state.hpp"

namespace prisma::lighting {

struct Request {
	bool shadows = false;
	bool hidden_light = false; // the sky is hidden and the pack lights it itself (state.light_body)
	Vec3 point;                // a light that stands there (absolute) casts the map instead, straight down
	float point_spread = 0;    // nodes to each side for each one down; 0: there is none
	int resolution = 2048; // texels per side
	float distance = 64;   // nodes from the camera to the edge of the map
	bool glass = true;     // blended nodes cast too, where they are half opaque or more
	bool gbuffer = false;
	bool gbuffer_layers = false; // also its own colours, what is behind glass and liquids, and these apart
	bool gbuffer_relief = false; // with gbuffer_layers: normals with the relief of the textures
	float gbuffer_distance = 0; // nodes; map blocks farther than this are left out (0: none)
	bool overhead = false;
	int overhead_resolution = 1024;
	float overhead_distance = 64;
	bool mirror = false;
	float mirror_scale = 0.5f;    // of the scene's size
	float mirror_distance = 0;    // nodes; map blocks farther than this are left out (0: none)
	float mirror_plants = 0;      // the same for grass, flowers... (0: all of them)
};

// Draws what was asked for and fills the shadow fields of `state`. Prisma's
// GL state must already be saved: this leaves bindings changed.
void render(const Request &request, GameState &state);

// Draws the shadows that this frame's entities cast from the lamps of the
// world grid, `most` of them, and fills their fields of `state`. After
// voxels::render()
void render_lamp_shadows(int most, int resolution, GameState &state);
GLuint lamp_shadow_texture(); // GL_TEXTURE_2D_ARRAY; 0 if none was ever drawn

// For the game shaders of the next frame (they draw before this frame's
// map): fills the shadow fields of `state` from the maps drawn last, with
// their matrices moved to `state`'s camera. Nothing if none were drawn.
void previous_shadow(GameState &state);
// The same for the overhead map: its fields of `state`, from the map drawn
// last, with its matrix moved to `state`'s camera.
void previous_overhead(GameState &state);

GLuint shadow_texture();      // latest direction; 0 if not drawn this frame
GLuint shadow_texture_prev(); // previous direction (blended, see lighting.cpp)
enum GbufferTexture {
	GBUFFER_DATA,     // gbufferTex: normal, share of sunlight
	GBUFFER_LIGHT,    // gbufferLightTex: light banks, liquids
	GBUFFER_MATERIAL, // gbufferMaterialTex: material ids and the sky seen (RG8)
	GBUFFER_ALBEDO,   // gbufferAlbedoTex: colour without light
	GBUFFER_RELIEF,   // gbufferReliefTex: normal with relief, hollows
	GBUFFER_GLASS,       // gbufferGlassTex: colour of what is translucent
	GBUFFER_GLASS_LIGHT, // gbufferGlassLightTex: its light banks and material
	GBUFFER_DEPTH,    // gbufferDepthTex
	GBUFFER_TEXTURES
};
GLuint gbuffer_texture(GbufferTexture which); // 0 if not drawn this frame
enum MirrorTexture {
	MIRROR_DATA,   // waterMirrorTex: normal, share of sunlight
	MIRROR_LIGHT,  // waterMirrorLightTex: light banks, material
	MIRROR_ALBEDO, // waterMirrorAlbedoTex: colour without light
	MIRROR_DEPTH,  // waterMirrorDepthTex
	MIRROR_TEXTURES
};
GLuint mirror_texture(MirrorTexture which); // 0 if not drawn this frame
GLuint overhead_texture(); // the world from above; 0 if not drawn this frame

} // namespace prisma::lighting
