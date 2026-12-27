// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: MIT

// ---- The world mirrored in the water (pack.toml: [water_mirror]) ----
#define PRISMA_WATER_MIRROR 1
uniform sampler2D waterMirrorTex;       // as gbufferTex
uniform sampler2D waterMirrorLightTex;  // r = sky light, g = lamps' light, b = material
uniform sampler2D waterMirrorAlbedoTex; // as gbufferAlbedoTex
uniform sampler2D waterMirrorDepthTex;

// Nothing but sky is reflected there (or there is no mirror)
bool waterMirrorSky(vec2 uv)
{
	return !prisma.waterMirrorAvailable || texture(waterMirrorDepthTex, uv).r >= 1.0;
}

// Of what is reflected at `uv`, in player space: where it really is
vec3 waterMirrorPosition(vec2 uv)
{
	vec3 p = playerPosition(uv, texture(waterMirrorDepthTex, uv).r);
	p.y = 2.0 * (prisma.waterMirrorHeight - prisma.cameraPosition.y) - p.y;
	return p;
}

// Its normal, not mirrored; vec3(0) for plants
vec3 waterMirrorNormal(vec2 uv)
{
	vec3 n = texture(waterMirrorTex, uv).xyz * 2.0 - 1.0;
	return dot(n, n) < 0.25 ? vec3(0.0) : normalize(n);
}

// Its material (PRISMA_MAT_*)
int waterMirrorMaterial(vec2 uv)
{
	return int(texture(waterMirrorLightTex, uv).b * 255.0 + 0.5) & 7;
}

// Where a ray leaving the water at `playerPos` along `dir` (upwards) and
// going `distance` nodes meets the mirror: for `uv` above, with waves
vec2 waterMirrorAt(vec3 playerPos, vec3 dir, float distance)
{
	vec3 p = playerPos + vec3(dir.x, -dir.y, dir.z) * distance;
	vec4 c = prisma.projectionMatrix * prisma.viewMatrix * vec4(p, 1.0);
	return clamp(c.xy / max(c.w, 1e-3) * 0.5 + 0.5, prisma.texelSize, 1.0 - prisma.texelSize);
}
