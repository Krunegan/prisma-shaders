// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
/*
	Shaders of Prisma's own lighting (lighting.cpp): the shadow map casters
	and the G-buffer. Compiled with "#version 150" and, as needed,
	"#define ARRAY 1" (array textures) and "#define SKINNED 1" (animated
	meshes) in front. The sources are in glsl/internal/lighting/, embedded at
	build time; plain strings so prisma_check can test them.
*/

#include "glsl_embedded.hpp"

namespace prisma::lighting::glsl {

inline constexpr const char *CASTER_VS = embedded::lighting_caster_vert;

// In front of these two: for the shadows from the lamps
inline constexpr const char *LAMP = "#define LAMP 1\n";

// Same alpha test as Luanti's shadow pass: only fairly opaque texels cast.
inline constexpr const char *CASTER_FS = embedded::lighting_caster_frag;

inline constexpr const char *GBUFFER_VS = embedded::lighting_gbuffer_vert;

inline constexpr const char *GBUFFER_FS = embedded::lighting_gbuffer_frag;
// In front of these two: with gbuffer_layers, for the mirror of the water, and for what is translucent
inline constexpr const char *LAYERS = "#define LAYERS 1\n";
inline constexpr const char *MIRROR = "#define LAYERS 1\n#define MIRROR 1\n";
inline constexpr const char *GLASS = "#define LAYERS 1\n#define GLASS 1\n";

} // namespace prisma::lighting::glsl
