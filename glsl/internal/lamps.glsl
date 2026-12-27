// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: MIT

// ---- The shadows that entities cast from the lamps (pack.toml: [lamp_shadows]) ----
#define PRISMA_LAMP_SHADOWS 16
uniform sampler2DArray lampShadowTex; // of each: r = covered, g = that times how near the lamp

/*
	How much of lamp `i` (of prisma.lampShadowCount) an entity hides from a
	player-space position: 0 = nothing, 1 = all of it. `size`: the radius of
	the lamp in nodes; the bigger, the softer the shadow.
*/
float lampShadow(int i, vec3 playerPos, float size)
{
	vec4 at = prisma.lampShadowMatrix[i] * vec4(playerPos, 1.0);
	if (at.w <= 0.0 || at.z <= 0.0 || any(lessThan(at.xy, vec2(0.0))) || any(greaterThan(at.xy, at.ww)))
		return 0.0;
	vec2 uv = at.xy / at.w;
	vec4 range = prisma.lampShadowRange[i]; // nearest, farthest, width of a node 1 away, weight
	float texels = float(textureSize(lampShadowTex, 0).x);
	float soft = size * range.z * max(1.0 / max(range.x, 0.3) - 1.0 / at.w, 0.0);
	vec2 seen = textureLod(lampShadowTex, vec3(uv, float(i)), log2(max(soft * texels * 1.5, 1.0))).rg;
	if (seen.r < 0.004)
		return 0.0;
	float blocker = range.y - seen.g / seen.r * (range.y - range.x);
	soft = size * range.z * max(1.0 / max(blocker, 0.1) - 1.0 / at.w, 0.0);
	float level = log2(max(soft * texels, 1.0));
	vec2 across = vec2(0.55, 0.23) * soft;
	seen = vec2(0.0);
	for (int k = 0; k < 4; k++) {
		seen += textureLod(lampShadowTex, vec3(uv + across, float(i)), level).rg;
		across = vec2(-across.y, across.x);
	}
	seen *= 0.25;
	if (seen.r < 0.002)
		return 0.0;
	blocker = range.y - seen.g / seen.r * (range.y - range.x);
	return seen.r * smoothstep(0.0, 0.12, at.w - blocker) * range.w;
}
