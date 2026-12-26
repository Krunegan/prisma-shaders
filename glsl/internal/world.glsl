// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: MIT

// ---- The world around the camera as a grid of nodes (pack.toml: [world]) ----
// One cell per node. Cells are whole world coordinates; the textures wrap
// around, so read them only through these functions.
uniform sampler3D worldTex;      // rgb: average colour (square root of linear), a: kind and more (worldKindOf)
uniform sampler3D worldLightTex; // rgb: colour of its light (the same), a: light_source / 15
uniform sampler3D worldSurfaceTex; // r: PRISMA_SURFACE_* / 255
uniform sampler3D worldSkinTex;    // rg: the skin of the node, 0 = none known
uniform sampler2D worldSkinsTex;   // a texel for each side of each skin: its tile, and how it is turned
uniform sampler2D worldTilesTex;   // the tiles, of 16 x 16 texels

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

// What it is made of: PRISMA_SURFACE_*. Unknown where no light gets to it.
int worldSurface(ivec3 cell)
{
	if (!worldInside(cell))
		return PRISMA_SURFACE_UNKNOWN;
	return int(texelFetch(worldSurfaceTex, worldTexel(cell), 0).r * 255.0 + 0.5);
}

// The texture of a node where `point` (absolute) is on the side that looks
// towards `normal`. rgb: its colour (linear), a: 0 where it is cut out.
// `level`: 0 = whole, up to 4 = its mean, for what is far.
vec4 worldTexture(ivec3 cell, vec3 normal, vec3 point, float level)
{
	int kind;
	vec4 mean = vec4(worldColor(cell, kind), 1.0);
	if (!worldInside(cell))
		return mean;
	ivec2 id = ivec2(texelFetch(worldSkinTex, worldTexel(cell), 0).rg * 255.0 + 0.5);
	int skin = id.x + id.y * 256;
	if (skin == 0)
		return mean;
	vec3 at = clamp(point - vec3(cell), -0.499, 0.499), way = abs(normal);
	int side;
	vec2 uv;
	if (way.x > max(way.y, way.z)) {
		side = normal.x > 0.0 ? 0 : 1;
		uv = vec2(normal.x > 0.0 ? at.z : -at.z, -at.y);
	} else if (way.y > way.z) {
		side = normal.y > 0.0 ? 2 : 3;
		uv = vec2(at.x, normal.y > 0.0 ? -at.z : at.z);
	} else {
		side = normal.z > 0.0 ? 4 : 5;
		uv = vec2(normal.z > 0.0 ? -at.x : at.x, -at.y);
	}
	ivec3 face = ivec3(texelFetch(worldSkinsTex, ivec2((skin & 127) * 8 + side, skin >> 7), 0).rgb * 255.0 + 0.5);
	int tile = face.x + face.y * 256;
	if (tile == 0)
		return mean;
	if ((face.z & 1) != 0)
		uv = uv.yx;
	if ((face.z & 2) != 0)
		uv.x = -uv.x;
	if ((face.z & 4) != 0)
		uv.y = -uv.y;
	int l = clamp(int(level + 0.5), 0, 4), size = 16 >> l;
	ivec2 texel = ivec2(tile & 127, tile >> 7) * size + clamp(ivec2((uv + 0.5) * float(size)), 0, size - 1);
	vec4 c = texelFetch(worldTilesTex, texel, l);
	c.rgb /= max(c.a, 1e-3);
	return vec4(c.rgb * c.rgb, c.a);
}
