// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
/*
	The data Prisma gives to shaders, shared by pack passes and by the game
	shaders a pack replaces or extends. Everything lives in one uniform struct,
	`prisma`, so it never collides with Luanti's own uniform names
	(cameraPosition, fogColor...) and an #include works the same everywhere.

	Keep in sync with docs/shaderpacks.md.
*/
#include "core/hooks/gl_defs.hpp"
#include "core/tracking/state.hpp"
#include "common/version.hpp"

namespace prisma::api {

constexpr int VERSION = PRISMA_API_VERSION;

// GLSL: struct PrismaState + `uniform PrismaState prisma;` + helpers that do
// not depend on the scene textures.
extern const char *const GLSL;
// GLSL: the shadow map's samplers and lookups (shadowVisibility...), and
// the overhead map's (overheadHeight...). For passes and for the fragment
// stage of game shaders (it uses gl_FragCoord).
extern const char *const SHADOW_GLSL;
// GLSL: the world grid's samplers and lookups (worldColor, worldLight...)
extern const char *const WORLD_GLSL;
// GLSL: the shadows of entities from the lamps (lampShadow). For passes
extern const char *const LAMPS_GLSL;
// GLSL: the world mirrored in the water (waterMirrorAt...). For passes
extern const char *const MIRROR_GLSL;
// GLSL: what things are made of (PRISMA_SURFACE_*) and, with PRISMA_GAME_FRAGMENT
// defined, nodeSurface()
extern const char *const SURFACES_GLSL;

// Texture units the shadow maps and the overhead map are bound to for game
// shaders: Luanti's own materials use the first few
constexpr int OVERHEAD_UNIT = 13, SHADOW_UNIT = 14, SHADOW_PREV_UNIT = 15;
// And those of the world grid and the pack's buffers with world = true, the
// same for passes and for game shaders: Luanti has no 3D textures, so they
// stay bound
constexpr int WORLD_UNIT = 20, WORLD_LIGHT_UNIT = 21, WORLD_BUFFER_UNIT = 22;
constexpr int WORLD_BUFFERS = 5; // how many a pack may have
// The pack's 2D buffers that game shaders read (game = true)
constexpr int GAME_BUFFER_UNIT = WORLD_BUFFER_UNIT + WORLD_BUFFERS, GAME_BUFFERS = 3;
// What the grid's nodes and the textures' layers are made of
constexpr int WORLD_SURFACE_UNIT = GAME_BUFFER_UNIT + GAME_BUFFERS, SURFACE_UNIT = WORLD_SURFACE_UNIT + 1;
// The skins of its nodes (nodes/skins.hpp). A card has at least 48 units
constexpr int WORLD_SKIN_UNIT = SURFACE_UNIT + 1, SKINS_UNIT = WORLD_SKIN_UNIT + 1, TILES_UNIT = SKINS_UNIT + 1;
constexpr int GBUFFER_LAYER_UNIT = TILES_UNIT + 1; // and the four after it, for passes only
constexpr int LAMP_SHADOW_UNIT = GBUFFER_LAYER_UNIT + 5;
constexpr int WATER_MIRROR_UNIT = LAMP_SHADOW_UNIT + 1; // and the three after it
static_assert(WATER_MIRROR_UNIT + 3 < 48);

enum Field {
	F_viewMatrix,
	F_viewMatrixInverse,
	F_projectionMatrix,
	F_projectionMatrixInverse,
	F_prevViewMatrix,
	F_prevProjectionMatrix,
	F_cameraPosition,
	F_prevCameraPosition,
	F_cameraOffset,
	F_sunAvailable,
	F_sunDirection,
	F_moonDirection,
	F_lightDirection,
	F_timeOfDay,
	F_skyHidden,
	F_place,
	F_dayLight,
	F_fogColor,
	F_fogDistance,
	F_fogShading,
	F_cloudColor,
	F_liquidColor,
	F_nearPlane,
	F_farPlane,
	F_shadowAvailable,
	F_shadowMatrix,
	F_shadowMatrixPrev,
	F_shadowBlend,
	F_shadowDistance,
	F_shadowDepthRange,
	F_shadowMapSize,
	F_shadowPoint,
	F_overheadAvailable,
	F_overheadMatrix,
	F_overheadDistance,
	F_overheadDepthRange,
	F_overheadMapSize,
	F_worldAvailable,
	F_worldOrigin,
	F_prevWorldOrigin,
	F_worldSize,
	F_worldAge,
	F_lampShadowCount,
	F_lampShadowPosition,
	F_lampShadowMatrix,
	F_lampShadowRange,
	F_waterMirrorAvailable,
	F_waterMirrorHeight,
	F_viewSize,
	F_texelSize,
	F_frameTime,
	F_frameTimeCounter,
	F_animationTimer,
	F_frameCounter,
	F_COUNT
};

struct Locations {
	GLint loc[F_COUNT];
	bool any = false; // false if the program does not use `prisma` at all

	// Uses Prisma's raw GL functions; needs a current context.
	void query(GLuint program);
};

// Uploads every field the program uses. `program` must be the current one.
void upload(const Locations &l, const GameState &s);

} // namespace prisma::api
