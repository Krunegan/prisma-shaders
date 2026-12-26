// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: MIT

// What things are made of: gbufferSurface(), worldSurface() and nodeSurface()
#define PRISMA_SURFACES 1
const int PRISMA_SURFACE_UNKNOWN = 0;
const int PRISMA_SURFACE_STONE = 1;    // rock, bricks, concrete, ceramics
const int PRISMA_SURFACE_WOOD = 2;
const int PRISMA_SURFACE_METAL = 3;
const int PRISMA_SURFACE_GLASS = 4;
const int PRISMA_SURFACE_EARTH = 5;    // dirt, clay, mud
const int PRISMA_SURFACE_GRASS = 6;    // ground covered in it
const int PRISMA_SURFACE_SAND = 7;     // and gravel
const int PRISMA_SURFACE_SNOW = 8;
const int PRISMA_SURFACE_ICE = 9;
const int PRISMA_SURFACE_CLOTH = 10;   // wool, carpets
const int PRISMA_SURFACE_FOLIAGE = 11; // leaves and plants
const int PRISMA_SURFACE_WATER = 12;
const int PRISMA_SURFACE_LAVA = 13;
const int PRISMA_SURFACE_GEM = 14;     // diamond, obsidian, crystals: polished and hard

#ifdef PRISMA_GAME_FRAGMENT
uniform sampler2D nodeSurfaceTex;
uniform int prismaSurfaceBase;

int prismaSurfaceOf(int layer)
{
	if (prismaSurfaceBase < 0)
		return PRISMA_SURFACE_UNKNOWN;
	int at = prismaSurfaceBase + layer;
	return int(texelFetch(nodeSurfaceTex, ivec2(at & 255, at >> 8), 0).r * 255.0 + 0.5);
}

// Macros: Luanti declares varTexLayer further on
#ifdef USE_ARRAY_TEXTURE
#define nodeSurface() prismaSurfaceOf(int(varTexLayer))
#else
#define nodeSurface() prismaSurfaceOf(0)
#endif
#endif
