// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/hooks/gl_defs.hpp"

// Relief worked out from the textures of the nodes, for the G-buffer
namespace prisma::nodes {

// An array texture with a layer for each of `texture` (one of Luanti's):
// rg = slope along u and v (128 = none, 63.5 = 45 degrees), b = how open the
// point is. 0: there is none. Prisma's GL state must be saved.
GLuint relief_texture(GLuint texture);
void forget_relief(GLuint texture);

} // namespace prisma::nodes
