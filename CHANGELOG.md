<!-- SPDX-FileCopyrightText: 2026 Flay Krunegan -->
<!-- SPDX-License-Identifier: CC-BY-4.0 -->

# Changelog

Notable changes to Prisma. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the program
follows [Semantic Versioning](https://semver.org/). The pack API has its own
version, `api` in `pack.toml`.

## [Unreleased]

### Changed

- The text in the launcher and the in-game menu has been rewritten in clearer,
  more natural English.
- Setting descriptions in the in-game menu are no longer cut off after a couple of
  lines.
- The file pickers on Windows no longer show a label in Spanish.

## [1.3.0] — 2026-12-28

### Added

- `gbuffer_layers = true`: surface colours straight from the textures, without
  Luanti's lighting or fog (`gbufferAlbedo()`), and a separate layer for glass
  and liquids (`gbufferGlass()`). The G-buffer and its depth
  (`gbufferDepthTex`) then describe what's behind them. Useful for clear water
  that takes on colour with depth, for refraction, and for lighting what's
  behind glass.
- `gbuffer_relief`: normals with relief generated from the textures
  (`gbufferReliefNormal()`, `gbufferReliefOpen()`). The joints between bricks,
  boards and cobblestones are recessed, whether they're darker or lighter than
  the rest.
- `[lamp_shadows]`: shadows cast by players and mobs from the lamps in the
  world grid (`lampShadow()`), separately for each lamp.
- `[water_mirror]`: reflections for the nearest water, made by rendering the
  world above it a second time (`waterMirrorAt()` and related functions). They
  reach the edges of the screen and don't disappear when the camera looks down.
- `[places.<id>]`: packs can give a specific dimension its own look, such as
  the End in Mineclonia and VoxeLibre. Prisma recognises it by its skybox
  (`prisma.place`) and can cast shadows from a light at a fixed position
  (`light_at`, `prisma.shadowPoint`).
- Textures that span several nodes (`align_style = "world"` with a `scale`) now
  get their relief per node, and reflections show them at the right size.
- `width_override` and `height_override` in `[world]`: a second option can set
  the size of the grid, independently of the profile.
- Packs can now have up to 15 screenshots, which appear one by one as they
  load. Older launchers show the first five.
- `min_prisma` in `pack.toml`: the oldest version of Prisma a pack works with.
  If the installed version is older, Prisma says so and doesn't load the pack.
  Prisma 1.2.0 and earlier ignore this setting.
- The launcher lists packs that need a newer version of Prisma, but doesn't
  install them or update to them.
- The launcher now opens maximized.
- The launcher now checks for new versions of Prisma and of downloaded packs
  when it opens. This can be turned off in Settings (`check_updates=0`).

### Fixed

- On servers, nodes changed by a texture pack's `override.txt` now keep their
  material, colour and texture.
- Under a skybox with no sun or moon, `skyHidden` is now true from the first
  frame, and packs also render when only the skybox is visible.
- With no terrain in view, the camera position is no longer lost during a long
  frame, such as when switching profiles.
- Where several liquid surfaces overlap, `gbufferLightTex` now describes the
  nearest one.
- The G-buffer now includes overlay tiles, such as the grass on the sides of
  dirt, instead of only the tile underneath.

## [1.2.0] — 2026-12-26

### Added

- What things are made of (stone, wood, metal, glass...), from the names,
  groups and sounds of the nodes: `gbufferSurface()`, `worldSurface()` and, in
  Luanti's node shader, `nodeSurface()`. Only on Windows, with the official
  Luanti build; elsewhere they return `PRISMA_SURFACE_UNKNOWN`.
- `worldTexture()`: the texture of the nodes in the world grid, for
  reflections of what the screen doesn't show, or for nodes that Luanti draws
  black.
- `gbufferSky()`: how much of the sky shows through glass at each pixel, to
  paint another sky behind it.

### Changed

- The world grid holds the exact kind and light of every node the server has
  sent, drawn or not, instead of what Prisma could tell from the meshes. Only
  on Windows, with the official Luanti build. The inside of water and rock is
  no longer `PRISMA_CELL_EMPTY` there.
- `gbufferMaterialTex` also holds what things are made of: read it with
  `gbufferMaterial()`, not directly.

## [1.1.0] — 2026-12-25

### Added

- The overhead map in Luanti's shaders: with `[overhead]`, the fragment
  stage of the shaders a pack changes (`game/`) gets `overheadTex`,
  `overheadHeight()` and `overheadExposure()`, as it gets the shadow map,
  so snow or wetness can be drawn with the world, only where the sky
  reaches.
- The world grid (`[world]`): the nodes around the camera in 3D, with their
  colour, their kind and the light they give off, also behind walls and
  behind the camera, for passes and Luanti's shaders. Prisma reads it from
  what Luanti draws.
- Buffers with a texel for each node of the grid (`world = true`), which
  compute passes write, for light that spreads through the world. With
  `#prisma catchup` they are ready when the world appears, and
  `#prisma group` sets how many nodes each work group takes care of.
- `game = true` in a buffer: Luanti's shaders can read it too.
- `#prisma sky`: a pass that paints the pack's own sky before the world, so
  glass, water and particles mix with it.
- `glass = false` in `[shadows]` leaves stained glass out of the shadow map.
- A choice option can set several numeric settings, each with a number for
  each of its values: `resolution = ["profile", 1024, 2048, 4096]`.
- A choice option with `define = false` keeps its constants, such as
  `QUALITY_HIGH`, to compare with its value in the `options` uniform:
  changing it recompiles nothing.
- For unattended tests, in `[debug]` of `prisma.ini`: `capture_ms`,
  `capture_every_ms` and `try`, which shows other values of the options.

### Fixed

- Translucent nodes and entities were lit with the light of what is behind
  them: a portal's cloth in front of shaded trees showed their dark shapes.
- The same on entities made of nodes, cubes or sprites, opaque ones too:
  Prisma left them out of the G-buffer.
- Opening a menu with a coloured full-screen background while the HUD was
  hidden was taken for being underwater: the pack drew the world behind it
  as if the camera were in a liquid, and the background went missing.

## [1.0.0] — 2026-11-13

The first release.

### Added

- A launcher for Windows and Linux: chooses Luanti and the pack, and starts
  the game with Prisma in it, without changing Luanti's installation. The
  Luanti settings a pack asks for are applied through a copy of the
  player's settings file.
- "Download packs" in the launcher: the packs published in `prisma-packs`,
  eight to a page with their screenshots, installed, updated and removed
  there. Every file is checked against the size and SHA-256 the
  repository lists.
- An in-game menu (Home) with the pack's options by group, the choice of
  pack and keys, the errors, and a debugging page with pass timings and a
  texture viewer. End turns the pack on or off.
- Pack API 1 (`docs/shaderpacks.md`): fragment and compute passes, buffers
  and pass chains, options, changes to Luanti's own shaders, a shadow map,
  a G-buffer, an overhead map, a pack's own light under a hidden sky,
  sounds (Ogg Vorbis and WAV) and screenshots.
- `prisma_check`: compiles a pack and its option variants without the game,
  writes the API declarations for an editor (`--stub`), and compares a
  Luanti installation with the supported version (`--luanti`).
- A GLSL library for packs, under the MIT licence.
- Developer mode for pack authors: reload on save, the shaders as Prisma
  changed them, and a trace of one frame.
- Support for Luanti 5.17.0: the launcher warns about another version, and
  the game writes a compatibility report to `prisma.log`.

### Security

- A pack can change only Luanti's rendering settings, never its security,
  network or account settings.
- Every file a pack refers to must be inside its folder.
- Pack audio is limited to Ogg Vorbis and WAV.
