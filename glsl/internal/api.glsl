// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: MIT
// ---- Prisma API 1 -------------------------------------------------------
// Units are nodes. Player space = world axes with the origin at the camera.
// View space is Luanti's: left-handed, +Z forward.
#define PRISMA_PLACES 1
struct PrismaState {
	mat4 viewMatrix;              // player -> view
	mat4 viewMatrixInverse;
	mat4 projectionMatrix;        // view -> clip
	mat4 projectionMatrixInverse;
	mat4 prevViewMatrix;          // previous frame
	mat4 prevProjectionMatrix;
	vec3 cameraPosition;          // absolute world position of the camera
	vec3 prevCameraPosition;
	vec3 cameraOffset;            // Luanti's render origin, in nodes

	bool sunAvailable;            // false if the sun can't be found (e.g. no sky)
	vec3 sunDirection;            // unit vector towards the sun (world)
	vec3 moonDirection;
	vec3 lightDirection;          // towards the body casting the shadows
	float timeOfDay;              // 0..1 (0.5 = noon), -1 if unknown
	bool skyHidden;               // the game has hidden the sky (another dimension, a realm
	                              // underground): no sun, moon or stars; sunAvailable is false
	int place;                    // PLACE_* of pack.toml's [places.*] that the camera is in; 0 = none

	vec3 dayLight;                // Luanti's day light colour
	vec3 fogColor;
	float fogDistance;            // nodes
	float fogShading;             // Luanti's fogShadingParameter (1 / (1 - fog_start))
	vec4 cloudColor;              // colour of Luanti's clouds now; a = 0 if unknown
	vec4 liquidColor;             // the camera is in a liquid: the colour Luanti tints the screen with
	                              // (post_effect_color); a = 0 out of liquids
	float nearPlane;
	float farPlane;

	// Prisma's own shadow map (pack.toml [shadows]); passes sample it with
	// shadowVisibility(), see docs/shaderpacks.md
	bool shadowAvailable;
	mat4 shadowMatrix;            // player space -> shadow map (xy texture coords, z depth; 0..1)
	mat4 shadowMatrixPrev;        // same for shadowTexPrev, the map at the previous sun direction
	float shadowBlend;            // how much of shadowTex (vs shadowTexPrev) to use
	float shadowDistance;         // nodes from the centre of the map to its edge
	float shadowDepthRange;       // nodes between depth 0 and depth 1
	vec2 shadowMapSize;           // texels
	vec4 shadowPoint;             // a light that stands somewhere casts the map (light_at in [places.*]):
	                              // xyz = its player-space position, w = light_spread; w = 0: the sun does

	// Prisma's overhead map (pack.toml [overhead]): the world from straight
	// above; passes read it with overheadHeight(), see docs/shaderpacks.md
	bool overheadAvailable;
	mat4 overheadMatrix;          // player space -> overhead map (xy texture coords, z depth; 0..1)
	float overheadDistance;       // nodes from the centre of the map to its edge
	float overheadDepthRange;     // nodes between depth 0 (above) and depth 1 (below)
	vec2 overheadMapSize;         // texels

	// Prisma's world grid (pack.toml [world]): the nodes around the camera;
	// passes read it with worldColor() and worldLight(), see docs/shaderpacks.md
	bool worldAvailable;
	vec3 worldOrigin;             // its lowest node, absolute (whole numbers)
	vec3 prevWorldOrigin;         // the same, the last time the passes ran
	vec3 worldSize;               // nodes
	float worldAge;               // times that passes with `#prisma catchup` have run since the grid began

	// The shadows of entities from the lamps (pack.toml [lamp_shadows]); passes
	// read them with lampShadow(), see docs/shaderpacks.md
	int lampShadowCount;
	vec3 lampShadowPosition[16];  // the lamp's, in player space
	mat4 lampShadowMatrix[16];    // player space -> lampShadowTex (xy / w; z = 0 where the entity begins)
	vec4 lampShadowRange[16];

	// The world mirrored in the water nearest to the camera (pack.toml
	// [water_mirror]); passes read it with waterMirrorAt() and the rest
	bool waterMirrorAvailable;
	float waterMirrorHeight;      // of that water's surface, absolute

	vec2 viewSize;               // pixels
	vec2 texelSize;               // 1 / viewSize
	float frameTime;              // seconds since the previous frame
	float frameTimeCounter;       // seconds since start
	float animationTimer;         // Luanti's animation timer
	int frameCounter;
};
uniform PrismaState prisma;

// Luanti's shaders work in "render space": BS units (10 per node), relative
// to the camera offset. This turns such a position (e.g. the `worldPosition`
// varying of nodes_shader) into an absolute world position in nodes.
vec3 prismaWorldFromLuanti(vec3 renderPos)
{
	return renderPos * 0.1 + prisma.cameraOffset;
}
// -------------------------------------------------------------------------
