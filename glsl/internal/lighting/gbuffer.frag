// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: MIT

in vec2 vTexCoord;
in vec3 vNormal;
in vec4 vLight;
uniform float uAlphaRef;
uniform bool uHasNormal;
uniform bool uHasColor;
uniform int uMaterial;  // geometry::Material (4 = liquid, 6 = entity)
uniform sampler2D uSurfaces; // nodes::surface_texture()
uniform int uSurfaceBase;    // of uTexture; -1: unknown
#ifdef GLASS
out vec4 fragGlass;      // gbufferGlassTex
out vec4 fragGlassLight; // gbufferGlassLightTex
#else
out vec4 fragData;     // gbufferTex
out vec4 fragLight;    // gbufferLightTex
#ifndef MIRROR
out vec4 fragMaterial; // gbufferMaterialTex
#endif
#endif
#ifdef LAYERS
in vec3 vTint;
in vec3 vPlace;
#ifdef MIRROR
out vec4 fragAlbedo; // waterMirrorAlbedoTex
#elif !defined(GLASS)
uniform sampler2DArray uRelief; // nodes::relief_texture()
uniform bool uHasRelief;
out vec4 fragAlbedo; // gbufferAlbedoTex
out vec4 fragRelief; // gbufferReliefTex
#endif
#endif
#ifdef ARRAY
uniform sampler2DArray uTexture;
flat in uint vLayer;
#else
uniform sampler2D uTexture;
#endif
void main()
{
#ifdef ARRAY
	int layer = int(vLayer);
	vec4 texel = texture(uTexture, vec3(vTexCoord, float(vLayer)));
#else
	int layer = 0;
	vec4 texel = texture(uTexture, vTexCoord);
#endif
	float a = texel.a;
#ifdef GLASS
	if (a < 0.004)
		discard;
#else
	if (a < uAlphaRef)
		discard;
#endif
	// Plants have no normal in Luanti: stored as 0.5 (a zero vector)
	vec3 n = uHasNormal && dot(vNormal, vNormal) > 1e-8 ? normalize(vNormal) : vec3(0.0);
	// The light banks: when the day bank is the larger one, the level is
	// the day bank (sky light, 1 = straight under the open sky) and the
	// night bank (torches, glowing nodes) is the part that isn't sunlight.
	// Entities have no vertex light: white, so as under the open sky.
	float most = max(max(vLight.r, vLight.g), vLight.b);
	float level = clamp(most * 2.0, 0.0, 1.0);
	float sky = uHasColor ? (vLight.a > 0.002 ? level : 0.0) : 1.0;
	float block = uHasColor ? level * (1.0 - vLight.a) : 0.0;
	int surface = 0;
	if (uSurfaceBase >= 0) {
		int at = uSurfaceBase + layer;
		surface = int(texelFetch(uSurfaces, ivec2(at & 255, at >> 8), 0).r * 255.0 + 0.5);
	}
	float material = float(uMaterial + 8 * surface) / 255.0;
#ifdef LAYERS
	// The vertex colour is the light times the node's own colour; in the
	// dark there is nothing left of that
	vec4 color = vec4(texel.rgb, 1.0);
	if (uMaterial == 6)
		color.rgb *= vTint;
	else if (uHasColor) {
		color.a = clamp((most * 255.0 - 3.0) / 8.0, 0.0, 1.0);
		color.rgb *= mix(vec3(1.0), vLight.rgb / max(most, 1e-4), color.a);
	}
#endif
#ifdef GLASS
	fragGlass = vec4(color.rgb, a);
	fragGlassLight = vec4(sky, block, material, 1.0);
#else
	fragData = vec4(n * 0.5 + 0.5, uHasColor ? vLight.a : 1.0);
#ifdef MIRROR
	fragLight = vec4(sky, block, material, 1.0);
	fragAlbedo = color;
#else
	fragLight = vec4(sky, block, uHasColor && uMaterial == 4 ? 1.0 : 0.0, 1.0);
	// How much of the sky it lets through; only drawn whole (uAlphaRef < 0) when translucent
	float through = uAlphaRef < 0.0 ? 1.0 - a : 0.0;
	fragMaterial = vec4(material, through, 0.0, 1.0);
#ifdef LAYERS
	fragAlbedo = color;
	vec3 px = dFdx(vPlace), py = dFdy(vPlace);
	vec2 ux = dFdx(vTexCoord), uy = dFdy(vTexCoord);
	vec4 relief = uHasRelief ? texture(uRelief, vec3(vTexCoord, float(layer))) : vec4(0.5, 0.5, 1.0, 1.0);
	vec3 tilted = n;
	if (uHasRelief && dot(n, n) > 0.5) {
		vec2 slope = (relief.rg * 255.0 - 128.0) / 63.5;
		vec3 across = cross(py, n), along = cross(n, px);
		vec3 u = across * ux.x + along * uy.x, v = across * ux.y + along * uy.y;
		float size = max(dot(u, u), dot(v, v));
		if (size > 0.0)
			tilted = normalize(n - (u * slope.x + v * slope.y) * inversesqrt(size) * sign(dot(cross(px, py), n)));
	}
	fragRelief = vec4(tilted * 0.5 + 0.5, relief.b);
#endif
#endif
#endif
}
