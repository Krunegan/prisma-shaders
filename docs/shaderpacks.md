<!-- SPDX-FileCopyrightText: 2026 Flay Krunegan -->
<!-- SPDX-License-Identifier: CC-BY-4.0 -->

# Shader pack development

This document describes the pack format, GLSL interfaces, and validation tools
for Prisma API 1. It is intended for shader pack authors.

## Pack structure

A pack is a directory under `shaderpacks/`:

```text
MyPack/
  pack.toml
  passes/                 # Full-screen fragment or compute shaders
  game/<shader>/          # Luanti shader extensions or replacements
  include/                # Files shared by this pack
  sounds/                 # Optional audio assets
  screenshots/            # Up to 15 PNG images of the pack, for the launcher
```

The launcher shows a pack's screenshots on its page, and on "Download
packs" before the pack is downloaded (the first one in the list, all of
them in the pack's details): PNG files directly in `screenshots/`, in name
order (`2.png` before `10.png`), at most 15 (Prisma up to 1.2.0 shows the
first five). Each is at most 4 MB, between 1280 x 720 and 3840 x 2160, and
between 4:3 and 21:9 in shape. The lists show the middle of each, cut to
16:9; the viewer shows it whole. Name the one that best shows the pack so
that it sorts first.

Passes run in alphabetical order. Numbered filenames are a common way to make
the order explicit. In developer mode (see "Validation and debugging"),
saving a pack file while Luanti is running triggers a reload. If a shader fails
to compile, Prisma keeps the last working version.

Do not add a GLSL `#version` directive. Prisma supplies the version and API
declarations. Local includes use quotes; the shared Prisma library uses angle
brackets:

```glsl
#include "common.glsl"
#include <prisma/color.glsl>
```

Quoted includes are resolved relative to the including file, the pack root,
and the pack's `include/` directory. Includes inside block comments are
ignored.

## `pack.toml`

The manifest declares pack metadata, API compatibility, options, buffers,
and optional Prisma or Luanti features.

```toml
api = 1
name = "Example"
description = "A concise description of the pack."
author = "Author"
version = "1.0"
min_prisma = "1.3.0"

gbuffer = true
hide = ["clouds", "shadows"]

[luanti]
enable_post_processing = true
enable_dynamic_shadows = false

[shadows]
resolution = 2048
distance = 64

[overhead]
resolution = 1024
distance = 64

[world]
width = 128
height = 64

[buffers.glow]
scale = 0.5
format = "rgba16f"
filter = "linear"
mipmaps = false

[options.fog_density]
label = "Fog density"
type = "float"
default = 0.01
min = 0.0
max = 0.05
step = 0.001
group = "Atmosphere"
description = "Controls the density of the distance fog."
```

`pack.toml` uses a subset of TOML:

- `key = value`, where a value is a string (`"..."` or `'...'`), a number, `true`
  or `false`, or a list of those (`[...]`, which may span several lines);
- `[table]` and `[table.subtable]` headers, and dotted keys such as
  `options.fog.label = "Fog"`;
- `#` comments.

Inline tables (`{...}`), arrays of tables (`[[...]]`), multi-line strings
(`"""..."""`), quoted keys, and dates are not supported, and Prisma's error
names the construct. A key or a table given twice is an error. A table with no
keys still counts: `[buffers.glow]` alone declares a buffer with the default
settings.

Every pack needs a `pack.toml`, and `api` is required in it. `api` is the
Prisma API version the pack is written for; the current version is 1. Prisma
rejects a pack without `api` and a pack that requires a newer API.

`min_prisma` is the oldest version of Prisma the pack works with, in quotes.
An older one does not use the pack and tells the player which version it
needs; the launcher shows such a pack, but does not install it. Without
`min_prisma`, a pack is taken to work with any version. Set it to the version
that brought the newest feature the pack cannot do without (see
[CHANGELOG.md](../CHANGELOG.md)); a feature it only uses under an `#ifdef` does
not count. Prisma up to 1.2.0 does not read `min_prisma`. A build with a version
such as 1.3.0-dev counts as 1.3.0.

The optional `[luanti]` section uses Luanti's `minetest.conf` setting names.
Prisma starts the game with the pack's requested values in a separate config
file. The player's settings are retained. The pack's settings take effect on
the next game start. Set `apply_luanti_settings=0` under `[prisma]` in
`prisma.ini` to disable applying them.

A pack may only change Luanti's rendering settings. Any other key, or a value
of the wrong type, is an error, and the pack is not used:

| Group | Settings |
|---|---|
| Fog and clouds | `enable_fog`, `directional_colored_fog`, `fog_start`, `enable_3d_clouds`, `soft_clouds` |
| Liquids and waving nodes | `translucent_liquids`, `enable_waving_leaves`, `enable_waving_plants`, `enable_waving_water`, `water_wave_height`, `water_wave_length`, `water_wave_speed` |
| Dynamic shadows | `enable_dynamic_shadows`, `shadow_strength_gamma`, `shadow_map_max_distance`, `shadow_map_texture_size`, `shadow_map_texture_32bit`, `shadow_filters`, `shadow_map_color`, `shadow_soft_radius`, `shadow_sky_body_orbit_tilt`, `shadow_poisson_filter`, `shadow_update_frames` |
| Post-processing | `enable_post_processing`, `post_processing_texture_bits`, `tone_mapping`, `enable_auto_exposure`, `exposure_compensation`, `debanding`, `enable_bloom`, `enable_volumetric_lighting`, `enable_translucent_foliage`, `enable_water_reflections` |
| Lighting | `smooth_lighting`, `lighting_alpha`, `lighting_beta`, `lighting_boost`, `lighting_boost_center`, `lighting_boost_spread` |

Settings that are on or off take `true` or `false`; the others take a number.

`requires` lists what the pack needs from the player's Luanti settings. The
only accepted value is `"shadows"`: the pack relies on Luanti's dynamic
shadows, and the in-game menu warns the player when they are off. Any other
value is an error.

```toml
requires = ["shadows"]
```

`[shadows]`, `[overhead]`, `[world]`, `[lamp_shadows]`, `[water_mirror]`, and
`[buffers.<name>]` declare Prisma resources.
The numeric settings `resolution` and `distance`, and `gbuffer_distance`
(see "G-buffer"), may also reference an option by name, for example
`distance = "shadow_distance"`. A choice option gives the number of its
chosen value: its text read as a number (`values = ["1024", "2048"]`), or,
when the values are names, the matching entry of the option's `numbers`
list. Prisma warns when a referenced choice has neither.

```toml
gbuffer_distance = "profile"

[options.profile]
type = "choice"
values = ["potato", "low", "high"]
numbers = [64, 0, 0]   # what each value stands for where a number is read
```

One choice can also set several of them, each with numbers of its own: a list
with the option's name and then a number for each of its values.

```toml
[shadows]
resolution = ["profile", 1024, 2048, 4096]
distance = ["profile", 32, 64, 128]
```

### Options

Supported types are `float`, `int`, `bool`, and `choice`. Use `label`,
`group`, and `description` for the in-game controls. Numeric options may set
`default`, `min`, `max`, and `step`. Choice options declare `values` and a
matching `default`, and may declare `numbers`, one number for each value,
for the settings above that read a number from the option.

Scalar options are exposed as fields on the `options` uniform, for example
`options.fog_density`. Choices and options with `define = true` are emitted as
uppercase GLSL defines and trigger recompilation when changed. Choice values
are represented by their index; generated constants use the option name and
choice value, such as `QUALITY_HIGH`.

A choice with `define = false` is an `int` on the `options` uniform instead,
compared with the same constants: `options.quality == QUALITY_HIGH`. Nothing is
recompiled when it changes, which matters for a pack that changes Luanti's
shaders (`game/`): there are about 20 programs, and the driver may take several
seconds with them.

Prisma saves the player's values by option id, and choices by the name of the
value, so reordering `values` keeps the player's selection. A saved value that
no longer fits the option (a renamed or removed choice value, a number outside
`min` and `max`) is discarded and the default is used.

## Fragment passes

A file under `passes/*.frag` is a full-screen pass. Prisma runs it after
Luanti draws the world and before Luanti's post-processing. Each pass reads
the current scene and writes its output to the scene unless it selects a pack
buffer with `#prisma target`.

The standard inputs are:

| Name | Type | Description |
|---|---|---|
| `texcoord` | `vec2` | Pixel center in normalized coordinates |
| `fragColor` | `vec4` | Pass output |
| `colorTex` | `sampler2D` | Current scene |
| `depthTex` | `sampler2D` | Scene depth; 1.0 denotes the sky |
| `skyTex` | `sampler2D` | Scene immediately after the sky was drawn |
| `targetSize` | `vec2` | Dimensions of the current output |
| `prisma` | uniform struct | Game, camera, lighting, and frame data |
| `options` | uniform struct | Scalar pack options |

Additional samplers are available when the corresponding feature is enabled:
`shadowTex` and `shadowTexPrev` for shadows, `gbufferTex`,
`gbufferLightTex`, and `gbufferMaterialTex` for the G-buffer (and those of
its layers, see "G-buffer layers"), `overheadTex` for the overhead map, and
`lampShadowTex` for the shadows from lamps.

Helper functions include:

```glsl
bool isSky(float depth);
float toNdcDepth(float depth);        // depth texture value -> NDC depth
vec3 viewPosition(vec2 uv, float depth);
vec3 playerPosition(vec2 uv, float depth);
vec3 eyeDirection(vec2 uv);
vec3 skyOverlay(vec2 uv);
float shadowVisibility(vec3 playerPos, vec3 normal, float softness);
vec3 shadowCoord(vec3 playerPos);
vec3 gbufferNormal(vec2 uv);
float gbufferSunlight(vec2 uv);
float gbufferSkyLight(vec2 uv);
float gbufferBlockLight(vec2 uv);
bool gbufferLiquid(vec2 uv);
bool gbufferCovered(vec2 uv);
int gbufferMaterial(vec2 uv);
int gbufferSurface(vec2 uv);
float gbufferSky(vec2 uv);
vec3 gbufferAlbedo(vec2 uv);          // these eight: "G-buffer layers"
float gbufferTintKnown(vec2 uv);
vec4 gbufferGlass(vec2 uv);
vec2 gbufferGlassLight(vec2 uv);
int gbufferGlassMaterial(vec2 uv);
int gbufferGlassSurface(vec2 uv);
vec3 gbufferReliefNormal(vec2 uv);
float gbufferReliefOpen(vec2 uv);
float overheadHeight(vec3 playerPos);
float overheadExposure(vec3 playerPos, float margin);
ivec3 worldCellAt(vec3 playerPos);
bool worldInside(ivec3 cell);
vec3 worldColor(ivec3 cell, out int kind);
vec4 worldLight(ivec3 cell);
int worldSurface(ivec3 cell);
vec4 worldTexture(ivec3 cell, vec3 normal, vec3 point, float level);
float lampShadow(int i, vec3 playerPos, float size);
```

Check `prisma.shadowAvailable` and `prisma.overheadAvailable` before sampling
their maps. Enable `gbuffer = true` before using G-buffer textures. The shadow
map's samplers and lookups are also available in Luanti's shaders (see "Luanti
shader changes").

`skyOverlay(uv)` returns particles and translucent content drawn over
Luanti's sky. Add it to a replacement sky in the first pass that changes the
scene; later passes no longer have the original sky available.

## Prisma game data

Distances and positions use nodes. Player space uses world axes relative to
the camera; convert it to absolute world coordinates by adding
`prisma.cameraPosition`. View space uses Luanti's left-handed coordinates,
with +Z forward.

The `prisma` uniform exposes the following fields:

| Field | Type | Description |
|---|---|---|
| `viewMatrix`, `viewMatrixInverse` | `mat4` | Player-space and view-space transforms |
| `projectionMatrix`, `projectionMatrixInverse` | `mat4` | View-space and clip-space transforms |
| `prevViewMatrix`, `prevProjectionMatrix` | `mat4` | Previous-frame transforms |
| `cameraPosition`, `prevCameraPosition` | `vec3` | Current and previous absolute camera positions |
| `cameraOffset` | `vec3` | Luanti render-space origin in nodes |
| `sunAvailable` | `bool` | Whether a sun direction is available |
| `sunDirection`, `moonDirection`, `lightDirection` | `vec3` | Unit vectors in world space. `lightDirection` is towards the one that casts the shadows, as the shadow maps have it: near the sun's or the moon's, never the same to the last decimal, so tell them apart with `dot(lightDirection, sunDirection) > 0.0` |
| `timeOfDay` | `float` | 0..1, where 0.5 is noon; -1 if unknown |
| `skyHidden` | `bool` | The game has hidden the sky (another dimension, a realm underground): Luanti draws no sun, moon or stars. `sunAvailable` is then false. See below |
| `place` | `int` | Which of the pack's `[places.<id>]` the camera is in, as `PLACE_<ID>`; 0 = none. See "Places" |
| `dayLight`, `fogColor` | `vec3` | Luanti daylight and fog colors |
| `fogDistance` | `float` | Luanti fog distance in nodes |
| `fogShading` | `float` | Luanti `fogShadingParameter`: `1 / (1 - fog_start)` |
| `cloudColor` | `vec4` | Luanti cloud color; alpha is 0 if unknown |
| `liquidColor` | `vec4` | Luanti's `post_effect_color`; alpha is 0 outside liquids |
| `nearPlane`, `farPlane` | `float` | Camera clip planes |
| `shadowAvailable` | `bool` | Whether the Prisma shadow map is available |
| `shadowMatrix`, `shadowMatrixPrev` | `mat4` | Current and previous shadow-map transforms |
| `shadowBlend` | `float` | Blend weight between shadow directions |
| `shadowDistance`, `shadowDepthRange` | `float` | Shadow map extent and depth range in nodes |
| `shadowMapSize` | `vec2` | Shadow map dimensions in texels |
| `shadowPoint` | `vec4` | The light of the place that casts the shadow map: its player-space position, and `light_spread` in `w`; `w` is 0 when the map is of the sun. See "Places" |
| `overheadAvailable` | `bool` | Whether the overhead map is available |
| `overheadMatrix` | `mat4` | Player-space to overhead-map transform |
| `overheadDistance`, `overheadDepthRange` | `float` | Overhead map extent and depth range in nodes |
| `overheadMapSize` | `vec2` | Overhead map dimensions in texels |
| `worldAvailable` | `bool` | Whether the world grid is available |
| `worldOrigin`, `worldSize` | `vec3` | Lowest node of the world grid (absolute) and its size in nodes |
| `worldAge` | `float` | Runs of the passes with `#prisma catchup` since the world grid began |
| `prevWorldOrigin` | `vec3` | `worldOrigin` the last time the passes ran |
| `lampShadowCount` | `int` | How many shadows from lamps there are this frame |
| `lampShadowPosition` | `vec3[16]` | Player-space position of the lamp of each |
| `viewSize`, `texelSize` | `vec2` | Scene dimensions in pixels and their inverse |
| `frameTime`, `frameTimeCounter`, `animationTimer` | `float` | Frame duration and elapsed timers in seconds |
| `frameCounter` | `int` | Frame number |

`skyHidden` becomes true a few seconds after Luanti stops drawing its sun
and moon while the camera is away from its cloud layer (by default 120 to 136
nodes up, where Luanti draws no sky either). A mod does that with
`set_sun`, `set_moon` and `set_stars` (`visible = false`), usually together
with a plain `set_sky` and `override_day_night_ratio`. There is no sky to
draw there: a pack should leave out its clouds, sun, moon and stars, and can
take the colour of the place from `fogColor`. It becomes false as soon as
the sky shows again.

A sky box of six textures without sun or moon (`set_sky` with
`type = "skybox"`) counts as a hidden sky from its first frame.

`prismaWorldFromLuanti(vec3)` converts Luanti render-space positions (BS
units relative to `cameraOffset`) to absolute positions in nodes.

### Places

Some games have other dimensions in the same world, under the ground of the
first. `[places.<id>]` tells Prisma how to know one of them, so that the pack
can give it a look of its own and leave the rest as it is:

```toml
[places.the_end]                    # the End of Mineclonia and VoxeLibre
sky = "mcl_playerplus_end_sky.png"
y = [-28000, -26870]
light_at = [0, -26833, 0]
light_spread = 0.8
```

| Key | Meaning |
|---|---|
| `sky` | Required. The camera is there while the game shows a sky box with this texture on any of its sides, as the game names it |
| `y` | Heights between which the camera has to be on getting there; any without it. It stays there while the sky box is the same, whatever its height |
| `light_at` | Absolute position of a light that casts the shadow map there, straight down and around, instead of `hidden_sky_light`. It needs `[shadows]` |
| `light_spread` | Nodes that the map covers to each side for each node under the light, from 0.05 to 4; 1 by default |

The first place that matches is the one. Passes compare `prisma.place` with
`PLACE_` and its name in capitals:

```glsl
#ifdef PRISMA_PLACES
if (prisma.place == PLACE_THE_END)
	color = stormySky(direction);
#endif
```

With `light_at`, the shadow map is in perspective and `prisma.shadowPoint.w` is
over 0. `shadowVisibility()` works as with the sun. Code that reads the maps
itself divides by `w` (`shadowCoord()` does) and has:

```glsl
vec3 shadowLightDirection(vec3 playerPos); // towards the light, of either kind
float shadowTexel(vec3 playerPos);         // nodes that a texel of the map covers there
float shadowPointDepth(float z);           // nodes under the light of a depth of the map
```

Prisma knows the names of the textures only on Windows, with the official
Luanti build; elsewhere `place` is always 0. `PRISMA_PLACES` is defined in the
passes of a Prisma that has places. Older ones ignore the tables, and
`PLACE_<ID>` is not defined there.

## Custom lighting

### Shadow map

Declare `[shadows]` in `pack.toml` to request a depth map rendered from the
sun, or the moon at night. The map covers a square around the camera with a
side length of twice `distance` nodes. Leaves, plants, entities, and nodes
cast shadows according to their material and geometry.

Prisma blends maps for the previous and current light directions to reduce
shimmer as the sun moves. Use `shadowVisibility()` for the standard lookup.
Code that samples `shadowTex` directly should also account for
`shadowTexPrev` and `prisma.shadowMatrixPrev`. The pieces `shadowVisibility()`
is built from are available too:

```glsl
// Visibility (0..1) of playerPos in one map: shadowTex with
// prisma.shadowMatrix, or shadowTexPrev with prisma.shadowMatrixPrev
float prismaShadowLookup(sampler2D shadowTex, mat4 shadowMatrix, vec3 playerPos, vec3 normal, float softness);
// 1 if depth z (0..1) is not behind the map at st, filtered between texels
float prismaShadowTap(sampler2D shadowTex, vec2 st, float z);
```

Under a sky the game hides (`skyHidden`) there is no sun to cast the map
from. A pack can bring its own light there: `hidden_sky_light = [x, y, z]`
in `[shadows]` is a direction towards it in world axes, above the horizon
(`y > 0`). While the sky is hidden, Prisma draws the map from that direction
and passes get it as `lightDirection` and `sunDirection` (`moonDirection` is
the opposite); `sunAvailable` stays false. Without the key, there is no
shadow map under a hidden sky.

```toml
[shadows]
hidden_sky_light = [0.9, 0.1, 0.4]   # a light low on the horizon
```

Glass that Luanti draws blended, such as stained glass, casts a shadow where
its texture is at least half opaque. A pack that lets the light through it in
another way, in the colour of the glass, leaves it out of the map with
`glass = false` in `[shadows]`.

Set `enabled = false` in `[shadows]` to keep the section but not request the
map; the same works in `[overhead]`.

### G-buffer

Set `gbuffer = true` to request per-pixel surface data. The G-buffer provides
world normals and the fraction of light from the sky. Its additional light
texture separates skylight and block light and marks liquid surfaces.

| Texture | Channels |
|---|---|
| `gbufferTex` | `rgb`: encoded world normal; `a`: fraction of light from the sky |
| `gbufferLightTex` | `r`: skylight; `g`: block light; `b`: liquid surface flag; `a`: geometry coverage |
| `gbufferMaterialTex` | `r`: material ID plus 8 times the surface ID, divided by 255; `g`: how much sky shows. Read it with the functions below |

`gbufferMaterial(uv)` returns one of these constants:

| Constant | Meaning |
|---|---|
| `PRISMA_MAT_NONE` | Sky |
| `PRISMA_MAT_SOLID` | Regular opaque node |
| `PRISMA_MAT_LEAVES` | Waving leaves |
| `PRISMA_MAT_PLANTS` | Waving plant-like nodes |
| `PRISMA_MAT_LIQUID` | Translucent liquid surface |
| `PRISMA_MAT_LIQUID_OPAQUE` | Opaque liquid: lava, and also water when the player turns off Luanti's `translucent_liquids` (lava lights itself: `gbufferBlockLight` near 1) |
| `PRISMA_MAT_ENTITY` | Entity |

Materials are assigned from Luanti's draw type and material flags. Translucent
nodes that are not liquids (`use_texture_alpha = "blend"`) and translucent
entities are regular nodes and entities in the G-buffer where their texture is
at least half opaque; where it is less opaque, the G-buffer keeps what is
behind them. `depthTex` holds the translucent surface in every case.

`gbufferSky(uv)` returns how much of Luanti's sky there is in the colour of a
pixel: 1 where there is nothing in front of it, 0 behind something opaque, and
in between through stained glass and water. With it a pack that paints its own
sky puts it behind the glass too: `colorTex` minus `skyTex` times
`gbufferSky(uv)` is what the glass itself adds. With `gbuffer_distance` it is 0
wherever nothing is drawn, as what is left out would read as the sky.

Opaque entities with a model read as under the open sky. Translucent entities,
and those made of nodes, cubes or sprites, carry the light where they stand
plus their `glow`.

Prisma draws the G-buffer by drawing again the map blocks Luanti drew, so it
costs about as much as the map itself. `gbuffer_distance = N` (nodes, or the
name of an option) leaves out the map blocks farther than that; 0, the
default, keeps all of them. Liquid surfaces and entities are always drawn,
also the liquids behind a map block that was left out: there, the depths in
`gbufferDepthTex` and `depthTex` differ.
Past the distance the G-buffer reads as on the sky: `gbufferNormal` is zero,
`gbufferSunlight` 1, the light banks and the material 0, and
`gbufferCovered(uv)` is false; a pack can work
out a normal from the depth buffer there, where its fog usually hides the
difference.

```toml
gbuffer = true
gbuffer_distance = 64
```

### G-buffer layers

`colorTex` has everything mixed: the colour of things, Luanti's light on them,
its fog, and the glass or water in front. `gbuffer_layers = true` gives those
parts one by one, for a pack that lights them itself.

```toml
gbuffer = true
gbuffer_layers = true
gbuffer_relief = 1      # or the name of an option; 0 = no
```

With it, all of the G-buffer tells of what is solid, behind glass and liquids
however opaque they are, and these come apart:

| Texture | Channels |
|---|---|
| `gbufferAlbedoTex` | `rgb`: the colour of the surface (sRGB); `a`: `gbufferTintKnown()` |
| `gbufferDepthTex` | The depth of that surface, encoded as in `depthTex`; 1 = sky |
| `gbufferGlassTex` | Glass and liquids in front of it: colour times opacity, and opacity |
| `gbufferGlassLightTex` | The nearest of these: `r`: skylight; `g`: block light; `b`: as `gbufferMaterialTex`; `a`: 1 where there is one |
| `gbufferReliefTex` | `rgb`: encoded world normal with relief; `a`: how open the point is |

- `gbufferAlbedo(uv)` is the texture and the colour the node is dyed with.
  Multiplied by Luanti's light it is what Luanti drew. What it draws on top of
  things is not there: cracks, the box of the selected node, particles. A pack
  that starts from this colour can tell them by the difference with
  `colorTex`.
- Luanti keeps the dye of a node (grass by the biome, say) multiplied by its
  light, so in the dark it is lost: there `gbufferTintKnown(uv)` goes down to
  0 and the colour is that of the texture alone.
- `gbufferGlass(uv).a` is 0 where there is nothing translucent in front.
  Otherwise `depthTex` has the depth of the nearest glass or water, and
  `gbufferDepthTex` that of what is behind: the distance between the two is
  how much water there is.
- `gbufferLiquid(uv)` still says whether the nearest thing is a liquid, and
  `gbufferSky(uv)` how much sky shows.

`gbuffer_relief` adds normals with relief, worked out once from each texture:
the lines that cross it and meet (mortar, the gaps between boards, the cracks
around cobbles) sink, whether they are darker or lighter than the rest, which
hardly waves. `gbufferReliefNormal(uv)` is that normal, and
`gbufferReliefOpen(uv)` is 1 on the surface and less in its hollows. Without
`gbuffer_relief` they are the plain normal and 1. Entities have none. Textures of
more than 64 pixels only have it with Luanti's `mip_map` setting on. How deep
it looks is up to the pack: rock wants more of it than sand.

`PRISMA_LAYERS` is defined in the passes of a Prisma that has all this. Older
ones ignore the two settings.

### Overhead map

Declare `[overhead]` to request a depth map viewed from above. It can identify
whether a position is covered, for effects such as rain, snow, or roof-aware
lighting. Nodes, plants, and leaves contribute; entities and liquids do not.
The map is refreshed as the camera moves and periodically while stationary.
Passes and the fragment stage of Luanti's shaders (see "Luanti shader
changes") read it with `overheadHeight()` and `overheadExposure()`.

### What things are made of

Prisma works out what each node is made of from the name, groups and sounds
its game gives it. Three functions return it, as one of the constants below:

- `gbufferSurface(uv)`, in passes with `gbuffer = true`;
- `worldSurface(cell)`, with `[world]`: what the node is made of;
- `nodeSurface()`, in the fragment stage of Luanti's node shader (see "Luanti
  shader changes"): the pixel being drawn.

| Constant | Made of it |
|---|---|
| `PRISMA_SURFACE_UNKNOWN` | Nothing is known: entities, some nodes, or everything (see below) |
| `PRISMA_SURFACE_STONE` | Rock, bricks, concrete, ceramics |
| `PRISMA_SURFACE_WOOD` | Wood |
| `PRISMA_SURFACE_METAL` | Metal |
| `PRISMA_SURFACE_GLASS` | Glass |
| `PRISMA_SURFACE_EARTH` | Dirt, clay, mud |
| `PRISMA_SURFACE_GRASS` | Ground covered in grass |
| `PRISMA_SURFACE_SAND` | Sand, gravel |
| `PRISMA_SURFACE_SNOW` | Snow |
| `PRISMA_SURFACE_ICE` | Ice |
| `PRISMA_SURFACE_CLOTH` | Wool, carpets |
| `PRISMA_SURFACE_FOLIAGE` | Leaves and plants |
| `PRISMA_SURFACE_WATER` | Water |
| `PRISMA_SURFACE_LAVA` | Lava |
| `PRISMA_SURFACE_GEM` | Diamond, obsidian, crystals |

`PRISMA_SURFACES` is defined in every shader of a Prisma that has all this, so
that a pack can also run on older ones.

Games name things as they like, so some nodes come out wrong. In developer
mode Prisma lists every node of the world, with what it took it for, in
`logs/nodes.txt`. Always give `PRISMA_SURFACE_UNKNOWN` a look of its own: it is
all there is where Prisma can't read Luanti's data, as on Linux.

### World grid

Declare `[world]` to request the nodes around the camera as a 3D grid, one
cell per node, that passes can follow light through: also behind walls and
behind the camera. `width` (both horizontal sides, up to 256) and `height` (up
to 256) are in nodes, in steps of 16; the default is 128 by 64.
`width_override` and `height_override`, when they are more than 0, are used
instead: with them a second option can have the last word over the profile.
Older versions of Prisma ignore them.

- `worldColor(cell, kind)` returns the node's average colour (linear) and its
  kind: `PRISMA_CELL_EMPTY`, `_SOLID` (a whole opaque cube), `_SLAB` (part of a
  node with a whole side: slabs, stairs, doors), `_PARTIAL` (plants, torches,
  fences), `_LEAVES`, `_TRANSLUCENT` (glass), or `_LIQUID`.
- `worldKindOf(texel)` and `worldDarkOf(texel)` read a texel of `worldTex` that
  a pass fetched itself (`texelFetch(worldTex, worldTexel(cell), 0)`): its
  kind, and whether the 16×16×16 nodes it is among get no light from the sky.
  Start no sunlight where it is dark: the grid has holes where the server has
  not sent the world yet.
- `worldEndsOf(texel)` tells whether a liquid has something else right below it:
  the air under a fall, for one. It matters where Prisma can't read Luanti's
  data (see below), as the nodes under the surface of water are then
  `PRISMA_CELL_EMPTY` too.
- `worldLight(cell)` returns the colour of the light the node gives off
  (linear) and its `light_source`, from 0 to 14. Luanti has no colour for it:
  Prisma takes that of the brightest texels of all the node's faces together,
  where those with a colour count more than white ones, and the middle of the
  texture more than its edge. With `paramtype2 = "color"` the palette's colour
  is counted too, and dark ones pass for weaker lamps.

- `worldTexture(cell, normal, point, level)` returns the texture of the node
  where the absolute position `point` is on its side that looks towards
  `normal`: the colour (linear), dyed and turned as Luanti draws it, and
  `a` = 0 where it is cut out. `level` goes from 0 (16 by 16 texels) to 4 (its
  mean): raise it with the distance, or what is far flickers. Where the texture
  isn't known it is the colour of `worldColor`.

Cells are absolute node coordinates: `worldCellAt(playerPos)` converts a
player-space position.

On Windows, with the official Luanti build, Prisma reads the grid from the map
the server has sent: kinds and `light_source` are exact. Servers send what is
behind the player, more than a few nodes away, only once the player has looked
that way. Nodes with no side in the open have neither colour nor surface, so
that a pack can't show what is hidden in the rock.

Anywhere else Prisma works the grid out from the meshes Luanti draws. Parts of
the world not drawn yet are empty, and so are nodes with no visible face. Which
nodes give light comes from the light in their vertices, assuming Luanti's
default `lighting_*` settings; with smooth lighting, levels below 5 are often
missed. To see a pack that way, set `read_nodes = 0` under `[debug]`.

#### Light and other values for every node

A buffer with `world = true` is a 3D texture with one texel for each node of
the grid, so that a pack can work something out for the world itself, such as
light that spreads and that walls stop:

```toml
[world]
width = 128
height = 64

[buffers.lightField]
world = true
format = "rgba16f"
```

It takes the size of `[world]`, so `size`, `scale` and `mipmaps` don't apply. A
pack may have up to 5. Its sampler is a `sampler3D`, for the passes and also
for the pack's `game/` shaders, which can so light the world while Luanti draws
it, without a G-buffer. There it holds what the last frame left in it.

Only compute passes write it. `prismaImage` is an `image3D`, `prismaVoxel` the
texel of the invocation, and work groups default to 4×4×4. A pass runs in place:
it can read, with `texelFetch`, the texels it does not write itself.

- `worldCellOf(texel)` returns the node a texel holds, and `worldTexel(cell)`
  the texel of a node. A node keeps its texel while the camera moves.
- When the grid moves on, some texels stand for other nodes: those that were
  not inside the grid at `prisma.prevWorldOrigin`. The pass has to start them
  again.
- `worldSample(buffer, position)` reads it smoothly between the centres of the
  nodes. `position` is absolute, in nodes, as `prismaWorldFromLuanti()` returns
  it. With zeros in solid nodes, and 1 in the alpha of the others, dividing by
  the alpha it returns keeps walls from darkening or leaking light. Only in the
  corner between two walls is the fourth node behind both: rock that Luanti
  never draws, which the grid takes for lit air. A pack can leave it out by
  reading the nodes around the point itself.
- `worldFade(position)` is 1 near the camera and falls to 0 before the edge of
  the grid, or 0 without a grid.

Light that spreads takes many runs of its pass to get anywhere. With
`#prisma catchup 24`, a pass that writes to a buffer with `world = true` runs up
to that many times (256 at most) in one of the first frames of a world, or after
the player is taken elsewhere, and a few times a frame when new nodes come in
near the camera, so that nobody sees the light coming in. In such a pass
`prisma.frameCounter` counts runs, not frames. `prisma.worldAge` is how many
there have been since the grid began: until there are enough, a pack can use
Luanti's light instead.

`#prisma group 8 4 4` tells how many pixels or nodes each work group takes care
of, where it isn't one for each invocation: with a local size of 4×4×4 and one
of every two nodes in turn, the pass above costs half.

### Shadows from lamps

The world grid has nodes only: the light that a pack spreads through it goes
through players and creatures. With `[lamp_shadows]` Prisma draws the shadow
of each one near the camera as the lamps around it see it, for the pack to
take away the light of that lamp there. It needs `[world]`.

```toml
[lamp_shadows]
count = 8          # at once, up to 16; or the name of an option. 0 = none
resolution = 128   # texels per side of each
```

A shadow is one lamp and one entity. Prisma takes the `count` that show the
most: strong lamps near the entity with no solid node between them, and
entities near the camera. The others fade out before leaving their place.
Liquids that give off light, such as lava, cast none.

```glsl
for (int i = 0; i < prisma.lampShadowCount; i++) {
	float hidden = lampShadow(i, playerPos, 0.2);
	vec4 lamp = worldLight(worldCellAt(prisma.lampShadowPosition[i]));
	// take `hidden` of what this lamp gives to playerPos away from its light
}
```

`lampShadow(i, playerPos, size)` is how much of lamp `i` an entity hides from a
position, from 0 to 1. `size` is the radius of the lamp in nodes, up to 0.5:
the bigger, the softer the shadow away from the entity. It says nothing of the
walls in between, nor of whether the surface looks towards the lamp. Entities
that Luanti doesn't draw, because they are out of view, cast no shadow.

`PRISMA_LAMP_SHADOWS` is defined in the passes of a Prisma that has this, as
the most there can be. Older ones ignore the table.

### The mirror of the water

A reflection looked for on the screen has nothing past its edges: the woods
across a river vanish from the water when the camera looks down. With
`[water_mirror]` Prisma draws the world above the water again, upside down
under its surface, so every point of the water has its reflection, also of
what the screen doesn't show.

```toml
[water_mirror]
scale = 0.5            # of the size of the scene. 0 = no mirror
distance = 160         # nodes; map blocks farther than this are left out. 0 = none
plants_distance = 40   # the same for grass, flowers... 0 = none
```

The three also take the name of an option. The mirror holds surfaces and
light, not a finished picture; the pack lights them as it does the rest:

```glsl
#ifdef PRISMA_WATER_MIRROR
if (prisma.waterMirrorAvailable && abs(worldY - prisma.waterMirrorHeight) < 0.3) {
	vec2 uv = waterMirrorAt(playerPos, reflectedDir, 40.0);
	if (!waterMirrorSky(uv)) {
		vec3 there = waterMirrorPosition(uv);   // player space: where it really is
		vec3 normal = waterMirrorNormal(uv);    // vec3(0) for plants
		vec3 colour = texture(waterMirrorAlbedoTex, uv).rgb;
		vec2 light = texture(waterMirrorLightTex, uv).rg; // sky, lamps
	}
}
#endif
```

`waterMirrorAt(playerPos, dir, distance)` is where to look for what a ray that
leaves the water along `dir` meets `distance` nodes away. Over flat water it
is `texcoord` at any distance; with waves, the farther, the more it moves.
`waterMirrorMaterial(uv)` gives the `PRISMA_MAT_*`.

A mirror is one plane. Prisma takes the height of the water in view that shows
the most, `prisma.waterMirrorHeight` (absolute): ponds at other heights need
another reflection, such as one looked for on the screen. There is none
with the camera under it. Glass and liquids aren't in it, nor map blocks that
Luanti hasn't drawn since they were loaded. It costs nothing without water in
view; otherwise, about as much as drawing the map blocks it shows.

### Hiding Luanti effects

The optional `hide` list disables effects that the pack replaces. Supported
values are `clouds`, `shadows`, `bloom`, `volumetric_light`, `exposure`,
`tonemapping`, and `underwater`. Prisma restores the settings when the pack
is disabled.

## Buffers and pass chains

Declare a buffer in `pack.toml`:

```toml
[buffers.glow]
scale = 0.5
format = "rgba16f"
filter = "linear"
mipmaps = true
```

A buffer is available to every pass as a sampler with the same name.
Buffer and option names must be GLSL identifiers that are not GLSL keywords
or reserved words (such as `out`, `input`, `half` or `fixed`), do not start
with `gl_`, and contain no `__`. Buffer
contents persist between frames and start at zero. A pass can read the prior
contents while writing new contents, which supports temporal effects. Packs
may declare up to 11 buffers.

Specify the output buffer in the pass file itself, usually at the top:

```glsl
#prisma target glow
```

The scene remains available as `colorTex`. `texcoord` and `targetSize` refer
to the selected output.

With `game = true`, the pack's `game/` shaders can read the buffer too, as a
sampler with the same name. There it holds what the last frame left in it. A
pack may have up to 3 of these. Those with `world = true` can always be read
there (see [World grid](#world-grid)).

With `mipmaps = true`, Prisma regenerates the buffer's mip levels after each
write. Read a selected level with `textureLod()`.

Use `#prisma chain` to run one pass over multiple buffers:

```glsl
#prisma chain colorTex glow1 glow2 glow3
```

The first item is the source; each following item is a pack buffer and output
for one step. Chain passes cannot also use `#prisma target`. Prisma defines
`PRISMA_CHAIN_SOURCE`, `PRISMA_CHAIN_TARGET`, `PRISMA_CHAIN_STEP`, and
`PRISMA_CHAIN_STEPS` for each step.

### Replacing the sky

A pass with `#prisma sky` paints over Luanti's sky as soon as Luanti has drawn
it, before the world:

```glsl
#prisma sky

void main()
{
	if (!prisma.sunAvailable) {
		fragColor = texture(colorTex, texcoord); // Luanti's
		return;
	}
	fragColor = vec4(mySky(eyeDirection(texcoord)), 1.0);
}
```

Glass, water and particles drawn later then mix with the pack's sky, and
nothing has to be added back with `skyOverlay()`. It must be a `.frag` without
`#prisma target` or `#prisma chain`. `colorTex` and `skyTex` hold Luanti's sky,
and the pack's buffers and the world grid what the last frame left in them; there
is no depth, shadow map, or G-buffer yet. For the other passes, `skyTex` is the
sky the pack has painted. A compute pass can work the sky out into a small
buffer with `game = true`, for the background, the distance, and the light of
the world to read.

## Compute passes

A `passes/*.comp` file runs in alphabetical order and writes to a pack buffer.
Compute passes require OpenGL 4.3. Prisma provides `prismaImage` as an
`image2D` for the target buffer, `prismaPixel` as the integer pixel
coordinate, and `texcoord` as its normalized center.

Declare the target with `#prisma target`. Compute passes cannot write directly
to the scene or use `#prisma chain`. Work groups default to 8×8; custom sizes
may be set with a GLSL layout declaration. Guard against invocations beyond
the buffer dimensions. For buffers with `world = true`, see
[World grid](#world-grid).

Provide a fragment pass with `#prisma fallback` to support systems without
OpenGL 4.3. Prisma uses the fallback only when compute shaders are
unavailable. `PRISMA_COMPUTE` indicates whether compute shaders are active.
`PRISMA_API` contains the selected API version, and `PRISMA_DEPTH_ZERO_TO_ONE`
indicates the active depth range.

## Shared GLSL library

Include library files with angle brackets. Available modules are:

| File | Functions |
|---|---|
| `color.glsl` | `prismaToLinear`, `prismaToSrgb`, `prismaLuminance`, `prismaSaturation`, `prismaMaxOf` |
| `tonemap.glsl` | `prismaFilmicToneMap`, `prismaAcesToneMap`, `prismaReinhard`, `prismaUncharted2` |
| `noise.glsl` | `prismaIGN`, `prismaIGNAnimated`, `prismaHash11`, `prismaHash12`, `prismaHash13`, `prismaHash22`, `prismaValueNoise`, `prismaFbm` |
| `bloom.glsl` | `prismaBloomSample`, `prismaBloomDown`, `prismaBloomUp`, `prismaBlur9` |
| `screen.glsl` | `prismaOnScreen`, `prismaOnPreviousScreen`, `prismaPreviousScreenPosition` |
| `luanti.glsl` | `prismaLuantiFogClarity`, `prismaLuantiFogTint`, `prismaLuantiShadowStrength`, `prismaLuantiScatteringAtGround` |

For example, include `<prisma/color.glsl>`. Public functions use the
`prisma` prefix.

## Luanti shader changes

Files under `game/<shader>/` extend or replace files in Luanti's
`client/shaders/`. The directory name must match Luanti's shader path.

- `extend_vertex.glsl` and `extend_fragment.glsl` append code to the original
  shader. Define `prisma_vertex()` or `prisma_fragment(inout vec4 color)` to
  add a hook after the original main function.
- `opengl_vertex.glsl` and `opengl_fragment.glsl` replace the original file.
- `patch_vertex.glsl` and `patch_fragment.glsl` insert code before or after
  a matching source line with `#prisma before` or `#prisma after`.

The `prisma` and `options` uniforms are available in these shaders. With
`[shadows]`, the fragment stage also gets `shadowTex`, `shadowTexPrev`,
`shadowVisibility()`, `prismaShadowLookup()` and `prismaShadowTap()`: Luanti
draws the world before Prisma draws this frame's map, so they read the map of
the previous frame, with `prisma.shadowMatrix` already moved to this frame's
camera. Lighting can then be done in the same draw as the world, without a
G-buffer:

```glsl
// game/nodes_shader/patch_fragment.glsl
#prisma after "vec4 col = vec4(base.rgb * varColor.rgb, 1.0);"
	vec3 player = prismaWorldFromLuanti(worldPosition) - prisma.cameraPosition;
	col.rgb *= mix(0.5, 1.0, shadowVisibility(player, vNormal, 1.5));
```

With `[overhead]`, the fragment stage gets `overheadTex`, `overheadHeight()`
and `overheadExposure()` the same way: the map of the previous frame, with
`prisma.overheadMatrix` moved to this frame's camera. Snow can then settle
on what is open to the sky, and not under roofs or trees:

```glsl
// game/nodes_shader/patch_fragment.glsl
#prisma before "vec4 col = vec4(base.rgb * varColor.rgb, 1.0);"
	vec3 player = prismaWorldFromLuanti(worldPosition) - prisma.cameraPosition;
	float open = overheadExposure(player + vNormal * 0.05, 0.3);
	base.rgb = mix(base.rgb, vec3(0.95), open * smoothstep(0.6, 0.9, vNormal.y));
```

A pack that puts its own light in place of Luanti's must keep the node's own
colour: Luanti multiplies it into the same vertex colour (`inVertexColor`,
`varColor`) as the light. Minetest Game hardly uses it, but the grass and
leaves of VoxeLibre and Mineclonia have grey textures and turn grey without
it. The light has no hue of its own there, so the colour is
`inVertexColor.rgb` divided by its largest component.

Prefer extensions when possible; replacement shaders must be kept in sync
with Luanti. Patches depend on exact source text and are skipped if the
anchor is not found. Luanti compiles material variants with different
preprocessor definitions. If a hook is conditional, provide an empty
definition for other variants so they continue to compile.

The offline checker cannot validate `game/` changes. Validate them in Luanti
and, in developer mode, inspect the generated source under `logs/shaders/`.

## Audio

Set `sound_buffer` to a declared buffer. Each entry under `[sounds.<name>]`
references an audio file and a control column in that buffer. Supported file
formats are Ogg Vorbis (`.ogg`) and WAV (`.wav`).

```toml
sound_buffer = "audio"

[buffers.audio]
size = [2, 2]
format = "rgba32f"
filter = "nearest"

[sounds.rain]
file = "sounds/rain.ogg"
loop = true
control = 1

[sounds.thunder]
files = ["sounds/thunder_1.ogg", "sounds/thunder_2.ogg"]
control = 2
voices = 3
```

Each sound uses two texels in its control column:

| Row | Channel | Value |
|---|---|---|
| 0 | `r` | Volume: 0 is silent; 1 is the normal level |
| 0 | `g` | Pitch: 0 is normal playback rate |
| 0 | `b` | Trigger for non-looped sounds; play when the value changes to a positive value |
| 0 | `a` | Pan: -1 is left; 1 is right |
| 1 | `r` | Muffle: 0 is clear; 1 applies a low-pass filter |

Looped sounds follow the buffer values continuously. Non-looped sounds play
once when triggered. The optional `volume` value scales the output, and
`voices` sets the number of simultaneous instances for non-looped sounds
(1–16). Audio fades when the game is paused or the pack is disabled.

## Sharing a pack

Prisma's launcher downloads packs from the repository `prisma-packs`, where
each pack is reviewed before it is published. A pack is submitted with a
pull request that adds its folder under `packs/`, exactly as it is
installed. The repository's README states the full requirements; in short:

- `pack.toml` sets `name`, `version`, `author`, `description` and
  `license`, the last one an SPDX identifier such as `CC-BY-4.0`. Prisma
  does not read `license`; the repository and the launcher do. Each new
  version is a new pull request with a higher `version`.
- `min_prisma` says the oldest Prisma the pack works with, unless it works
  with all of them.
- The licence allows the pack to be copied and redistributed unchanged, and
  its full text is in the pack as `LICENSE.txt` or `LICENSE.md`.
- The pack holds only pack data: `pack.toml`, GLSL (`.frag`, `.comp`,
  `.glsl`), OGG and WAV, text (`.txt`, `.md`), and up to five PNG
  screenshots in `screenshots/`, each between 1280 x 720 and 3840 x 2160
  and between 4:3 and 21:9. No hidden files, no other images. Folder names
  use letters, digits, `_` and `-`.
- `prisma_check` compiles the pack's passes without errors.

The repository's script, `make_packs_index.py`, checks these requirements,
makes a thumbnail of each screenshot, and writes the index the launcher
reads.

The launcher installs a pack into the packs folder under the folder name it
has in `packs/`, with a `.prisma-download` file that marks it as
downloaded; only such packs can be updated or removed from the launcher. A
pack of the same name that was not downloaded is never replaced.

## Validation and debugging

Run `prisma_check <pack>` to compile a pack's passes and supported option
variants without opening Luanti. `prisma_check --stub <pack>` writes
`prisma_api.glsl`, the declarations a pass sees, for an editor's code
completion. Run `prisma_check --internal` to validate
Prisma's internal shaders. Compute passes are checked when the active driver
supports OpenGL 4.3.

The in-game Debug page provides pass timings, a texture viewer, per-pixel
values, and the data supplied to passes. Use it to inspect buffers, depth,
G-buffer channels, and Prisma uniforms.

Set `developer_mode = 1` under `[debug]` in `prisma.ini` while writing a pack.
Developer mode adds:

- reload on save: Prisma checks the pack's folder twice a second and reloads
  it when a file changes;
- every shader Luanti compiles, as Prisma changed it, in `logs/shaders/`;
- the "Trace one frame" button in the in-game menu, which writes everything
  Luanti draws in one frame to `logs/frame_trace_NN.txt` (one trace is also
  taken a few seconds after the world appears);
- the list of GL functions the game asks for, in `logs/gl_procs.txt`.

Players do not need it; without it, Prisma skips this work.
