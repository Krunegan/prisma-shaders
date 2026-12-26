// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/hooks/gl_defs.hpp"

#include <cstdint>

// The textures of the nodes of the world grid, dyed and turned as Luanti
// draws them, in an atlas that packs read with worldTexture() (world.glsl)
namespace prisma::nodes {

// The skin of a node: its row in skins_texture(). 0: none
uint16_t skin_of(uint16_t id, uint8_t param2);
void forget_skins();

// Draws the tiles of the skins given out since the last call. Prisma's GL
// state must be saved.
void draw_skins();

GLuint skins_texture();
GLuint tiles_texture();

} // namespace prisma::nodes
