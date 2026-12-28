<!-- SPDX-FileCopyrightText: 2026 Flay Krunegan -->
<!-- SPDX-License-Identifier: CC-BY-4.0 -->

# Changelog

Notable changes to Prisma. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the program
follows [Semantic Versioning](https://semver.org/). The pack API has its own
version, `api` in `pack.toml`.

## [Unreleased]

## [1.3.0] — 2026-12-28

### Added

- `gbuffer_layers = true`: the colour of each surface as its texture has it,
  without Luanti's light or fog (`gbufferAlbedo()`); and glass and liquids
  apart (`gbufferGlass()`), with the G-buffer and its depth
  (`gbufferDepthTex`) telling of what is behind them. For clear water that
  takes colour with its depth, refraction, or things lit behind glass.
- `gbuffer_relief`: normals with the relief that the textures suggest
  (`gbufferReliefNormal()`, `gbufferReliefOpen()`). The joints of bricks,
  boards and cobbles sink, darker or lighter than the rest.
- `[lamp_shadows]`: the shadows that players and creatures cast from the lamps
  of the world grid (`lampShadow()`), each lamp apart.
- `[water_mirror]`: the world above the nearest water drawn again as its
  reflection (`waterMirrorAt()` and the rest). It reaches the edges of the
  screen and stays when the camera looks down.
- `[places.<id>]`: a pack can give another look to one dimension of a game, such
  as the End of Mineclonia and VoxeLibre. Prisma knows it by its sky box
  (`prisma.place`), and can cast its shadows from a light that stands
  somewhere in it (`light_at`, `prisma.shadowPoint`).
- Textures that cover several nodes (`align_style = "world"` with a `scale`)
  have their relief worked out for each node, and mirrors show them at their size.
- `width_override` and `height_override` in `[world]`: the size of the grid by
  a second option, besides the profile.
- Packs can have up to 15 screenshots, shown one by one as they load. Older
  launchers show the first five.
- `min_prisma` in `pack.toml`: the oldest Prisma a pack works with. An older one
  says so and does not use the pack.
- The launcher shows the packs that need a newer Prisma, but does not install
  them or update to them.
- The launcher opens maximized.
- The launcher looks for new versions of Prisma and of the downloaded packs
  when it opens, and says when there are any. It can be turned off on Settings
  (`check_updates=0`).

### Fixed

- On servers, the blocks that a texture pack changes with its `override.txt`
  keep their material, their colour and their texture for the packs.
- Under a sky box without sun or moon, `skyHidden` is true from the first frame,
  and packs also draw when only the sky box is in view.
- With no land in view, the camera keeps its position through a long frame, as
  when changing the profile.
- Where several faces of liquids overlap, `gbufferLightTex` tells of the nearest.
- The G-buffer has the second layer of tiles, as the grass on the sides of
  dirt, and not only what is under it.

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
