// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What Luanti knows of its nodes and never tells OpenGL. Read from its own functions, found by
// name; if one is missing available() is false and voxels.cpp works the grid out from the draws.
#include "core/hooks/gl_defs.hpp"
#include "core/render/math.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace prisma::nodes {

// PRISMA_SURFACE_* in surfaces.glsl
enum Surface : uint8_t {
	SURFACE_UNKNOWN,
	SURFACE_STONE,
	SURFACE_WOOD,
	SURFACE_METAL,
	SURFACE_GLASS,
	SURFACE_EARTH,
	SURFACE_GRASS,
	SURFACE_SAND,
	SURFACE_SNOW,
	SURFACE_ICE,
	SURFACE_CLOTH,
	SURFACE_FOLIAGE,
	SURFACE_WATER,
	SURFACE_LAVA,
	SURFACE_GEM,
	SURFACE_COUNT
};
extern const char *const k_surface_names[SURFACE_COUNT];

struct Tile {
	std::string name;
	bool animated = false;
	bool has_color = false;
	bool aligned = false; // to the world: it does not turn with the node
	uint8_t spans = 1;    // nodes that it covers each way
	uint8_t color[3] = {255, 255, 255};
};

enum : uint8_t { TURN_NONE, TURN_FACEDIR, TURN_4DIR, TURN_WALL };

struct Definition {
	bool known = false;
	std::string name;
	uint8_t kind = 0;         // voxels::Kind
	uint8_t sides = 0;        // the ones it fills whole, a bit each: +x -x +y -y +z -z
	uint8_t light = 0;
	Surface surface = SURFACE_UNKNOWN;
	bool opaque = false;
	bool liquid = false;
	uint8_t turn = 0;         // by param2: TURN_*
	bool dyed = false;        // by param2, from `palette`
	bool skinned = false;     // each tile goes whole on its side
	uint8_t color[3] = {255, 255, 255};
	std::string palette;
	Tile tiles[6], overlay[6]; // top, bottom, right (+x), left, back (+z), front
	Tile special;
	std::string sound, groups; // only in developer mode
	uint8_t drawtype = 0;
};

struct Block {
	int x = 0, y = 0, z = 0;
	std::vector<uint16_t> ids;   // one if all are the same
	std::vector<uint8_t> param2; // empty: all 0
	std::vector<uint8_t> shown;  // sides not against an opaque node; empty: all 0
	bool dark = false; // no light from the sky in it
	unsigned version = 0;
	uint16_t id(size_t i) const { return ids.size() == 1 ? ids[0] : ids[i]; }
};
constexpr uint16_t ID_NOTHING = 0xFFFF;

void install(const std::filesystem::path &log_dir);

bool available();
unsigned session();

void on_new_texture(GLuint texture);
void on_delete_texture(GLuint texture);

const Definition &definition(uint16_t id);

// 256 colours (0xAARRGGBB), or null
const uint32_t *palette(const std::string &name);

struct Place {
	GLuint texture = 0;
	int layer = 0;
	bool array = false;
};
Place place_of(const Tile &tile);
int spans_of(GLuint texture, int layer); // Tile::spans
std::string texture_name(GLuint texture); // as the game gives it; empty: unknown

// Main thread only, from here on
void collect();
void forget_far(const Vec3 &camera);
const Block *block(int x, int y, int z);
unsigned newest();

// First texel of `texture` in surface_texture(), one for each of its layers; -1: unknown
int surface_base(GLuint texture);
GLuint surface_texture();
constexpr int SURFACE_WIDTH = 256;

} // namespace prisma::nodes
