// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: MIT

// ---- The world around the camera as a grid of nodes (pack.toml: [world]) ----
// One cell per node. Cells are whole world coordinates; the textures wrap
// around, so read them only through these functions.
uniform sampler3D worldTex;      // rgb: average colour (square root of linear), a: kind and more (worldKindOf)
uniform sampler3D worldLightTex; // rgb: colour of its light (the same), a: light_source / 15

const int PRISMA_CELL_EMPTY = 0;       // air, or never drawn by Luanti
const int PRISMA_CELL_SOLID = 1;       // a whole opaque cube
const int PRISMA_CELL_PARTIAL = 2;     // plants, torches, fences
const int PRISMA_CELL_LEAVES = 3;
const int PRISMA_CELL_TRANSLUCENT = 4; // glass
const int PRISMA_CELL_LIQUID = 5;
const int PRISMA_CELL_SLAB = 6;        // partial, with a whole side: slabs, stairs, doors, carpets

// What a texel of worldTex says besides the colour: its kind (PRISMA_CELL_*),
// and whether the 16x16x16 nodes it is among get any light from the sky. Down
// in a cave they don't, also where the grid has holes because nobody has
// looked there yet.
int worldKindOf(vec4 texel)
{
	return int(texel.a * 255.0 + 0.5) & 15;
}

// Whether a liquid ends there, with something else right below: a fall that
// hasn't got to the ground. Under any other liquid, an empty cell is more of it.
bool worldEndsOf(vec4 texel)
{
	return (int(texel.a * 255.0 + 0.5) & 64) != 0;
}

bool worldDarkOf(vec4 texel)
{
	return texel.a > 0.5;
}

// The cell a player-space position is in
ivec3 worldCellAt(vec3 playerPos)
{
	return ivec3(floor(playerPos + prisma.cameraPosition + 0.5));
}

bool worldInside(ivec3 cell)
{
	ivec3 at = cell - ivec3(prisma.worldOrigin);
	return prisma.worldAvailable && all(greaterThanEqual(at, ivec3(0))) && all(lessThan(at, ivec3(prisma.worldSize)));
}

// Where a cell is in the grid's textures and in the buffers with
// world = true, and which cell a texel holds. A cell keeps its texel while the
// camera moves.
ivec3 worldTexel(ivec3 cell)
{
	return cell - ivec3(floor(vec3(cell) / prisma.worldSize)) * ivec3(prisma.worldSize);
}

ivec3 worldCellOf(ivec3 texel)
{
	ivec3 origin = ivec3(prisma.worldOrigin);
	return origin + worldTexel(texel - origin);
}

// A buffer with world = true, smoothly between the centres of the nodes, at an
// absolute position in nodes
vec4 worldSample(sampler3D buffer3D, vec3 position)
{
	vec3 texel = position - prisma.worldOrigin + vec3(worldTexel(ivec3(prisma.worldOrigin))) + 0.5;
	return textureLod(buffer3D, texel / prisma.worldSize, 0.0);
}

// How much of the grid's to use at an absolute position: 1 near the camera, 0
// before its edge, wherever the grid is around the camera
float worldFade(vec3 position)
{
	if (!prisma.worldAvailable)
		return 0.0;
	vec3 left = prisma.worldSize * 0.5 - 9.0 - abs(position - prisma.cameraPosition);
	return clamp(min(left.x, min(left.y, left.z)) / 8.0, 0.0, 1.0);
}

// Its average colour (linear) and its kind (PRISMA_CELL_*)
vec3 worldColor(ivec3 cell, out int kind)
{
	kind = PRISMA_CELL_EMPTY;
	if (!worldInside(cell))
		return vec3(0.0);
	vec4 c = texelFetch(worldTex, worldTexel(cell), 0);
	kind = worldKindOf(c);
	return c.rgb * c.rgb;
}

// The light it gives off: its colour (linear) and its level, 0..15 (0: none)
vec4 worldLight(ivec3 cell)
{
	if (!worldInside(cell))
		return vec4(0.0);
	vec4 c = texelFetch(worldLightTex, worldTexel(cell), 0);
	return vec4(c.rgb * c.rgb, floor(c.a * 15.0 + 0.5));
}
