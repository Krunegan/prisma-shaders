// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
/*
	The world around the camera as a 3D grid, one cell per node, for packs
	that ask for it ([world] in pack.toml): what kind of thing each node is,
	its average colour, and whether it gives off light, and which. Passes can
	then follow light through the world itself, not only through what the
	screen shows.

	It is read from the vertices Luanti uploads for its map blocks, on the
	CPU, once per upload: a block that does not change costs nothing more.
	What Luanti has never drawn is not known, and reads as empty.

	Luanti does not say which nodes give off light, but their vertices do:
	encode_light() (its mapblock_mesh.cpp) adds 2.5 times the node's
	light_source to the light of its own faces, which gives them values that
	other nodes can't have (see LightCurve and judge() in voxels.cpp).

	That is only for when Luanti's own data (nodes.hpp) can't be read.
*/
#include "core/hooks/gl_defs.hpp"
#include "core/render/geometry.hpp"
#include "core/tracking/state.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace prisma::voxels {

// Kinds of cell: worldTex's alpha times 255 (PRISMA_CELL_* in world.glsl)
enum Kind {
	KIND_EMPTY = 0,
	KIND_SOLID = 1,       // a whole opaque cube
	KIND_PARTIAL = 2,     // plants, torches, fences: light goes around it
	KIND_LEAVES = 3,
	KIND_TRANSLUCENT = 4, // glass
	KIND_LIQUID = 5,
	KIND_SLAB = 6,        // partial, with a whole side: slabs, stairs, doors, carpets
};

struct Request {
	bool world = false;
	int width = 128, height = 64; // nodes; multiples of 16
};

// Reads [debug] dump_world (see dump())
void init(const std::filesystem::path &ini);

// Whether the active pack asked for the grid. Off, everything is forgotten.
void set_enabled(bool on);

// From the buffer hooks, before the call reaches the driver
void on_upload(GLenum target, GLsizeiptr size, const void *data, bool partial);
void on_delete_buffer(GLuint buffer);
void on_delete_texture(GLuint texture);

// From geometry::on_draw: a map block is being drawn
void on_block_draw(const geometry::Draw &draw);
void on_frame_end();

// Brings the grid's textures up to date around the camera and fills the
// world fields of `state`. Prisma's GL state must already be saved.
void render(const Request &request, GameState &state);

// What the pack's buffers held is gone: they are new
void restart();

// Gives `state` the grid the last frame ended with: game shaders draw before
// this frame's
void previous_world(GameState &state);

// The nodes of the grid that give off light, but for liquids, within `reach`
// of a place (absolute, in nodes)
struct Lamp {
	int x, y, z, level;
};
void lamps_near(const Vec3 &place, float reach, std::vector<Lamp> &out);
// Whether no solid node is between a lamp and a place
bool open_way(const Vec3 &lamp, const Vec3 &place);

// The file to write a buffer with world = true to, the frame dump() writes
// the cells; empty the rest of the time
std::filesystem::path dump_file(const std::string &buffer);

GLuint texture();       // GL_TEXTURE_3D; 0 if there is none
GLuint light_texture(); // GL_TEXTURE_3D
GLuint surface_texture(); // GL_TEXTURE_3D, R8: nodes::Surface
GLuint skin_texture(); // GL_TEXTURE_3D, RG8: nodes::skin_of()

} // namespace prisma::voxels
