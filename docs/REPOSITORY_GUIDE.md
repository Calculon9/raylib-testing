# Repository Guide (index)

**Search these files (Select-String) for the subsystem you need; don't read them all.** The detailed guide lives in `docs/guide/*.md`, one file per subsystem.

## Project overview

This is a C11 raylib application with a 2D physics/world simulation, multiple UI panels, coordinate-space helpers, and an editor-oriented gameplay screen. It began from the raylib game template; the top-level README is a short overview of the project as it is now.

The main dependency is raylib 5.5. CMake downloads it through `FetchContent` unless a local raylib source directory is supplied.

Folder layering and the rules for which layer may include which: `docs/ARCHITECTURE_LAYERS.md`.

## Guide files

| File (docs/guide/) | Covers | Main source folders |
| --- | --- | --- |
| build-and-layout.md | Repository layout, CMake presets, debug, tests, working conventions, other docs | `CMakeLists.txt`, `tests/`, `tools/` |
| runtime-structure.md | Screen handler, frame loop, `UIElement` tree | `src/raylib_game.c`, `src/engine/ui/` |
| ui-layout-and-style.md | UI size modes, XML sizing, style, spacing and offsets | `src/engine/ui/`, `include/ui/` |
| confirm-dialog.md | `ConfirmDialog_Open` contract and input gate | `src/engine/system/ui/` |
| components-and-combat.md | Component stores, damage, launchers, flags, projectile templates, polygon hit-boxes, fluid contents and types | `src/engine/entities/`, `combat/`, `projectiles/` |
| prefabs-textures-extrusion.md | Body prefabs, sprite and textures components, extrusion (buildings) | `src/engine/prefabs/`, `entities/` |
| physics-2d.md | 2D collision pipeline, height gate, 2D collider pieces, polygon hit-box details | `src/engine/physics/`, `world/world2d.c` |
| physics-3d.md | 3D worlds, look and collider, compound and convex pieces, 3D broad phase | `src/engine/world/world3d*.c`, `physics/body3d*` |
| universe-and-worlds.md | World containers, state and ownership, selection, world growth, nested worlds | `src/engine/world/`, `system/` |
| matter.md | Matter bodies, substances, breaking | `entities/matter.h`, `physics/matter_grid.h` |
| meshes-and-mechanisms.md | Render meshes, segmented animation, gears, motors | `entities/mesh.h`, `system/entities/` |
| rendering-and-graphics.md | Per-world render style, post-process, dither, draw order, layers, graphics settings | `src/engine/system/post_process.c`, `world/world_renderer*.c` |
| camera-and-play-mode.md | 3D camera, eye camera, play mode | `src/engine/camera/`, `system/player_system.c` |
| sun-and-lighting.md | Sun and light components, point lights, darkness, sun shadows | `entities/sun.h`, `entities/light.c`, `world/sun_shadow.c` |
| editor-tools.md | Transform gizmo, prism outline and corner editing | `src/engine/editor/` |
| persistence-and-scenes.md | Save/load, scene file format, migrations, undo and redo | `src/engine/persistence/`, `editor/undo` |

## Where to look

- 2D collider pieces and fitting: physics-2d.md
- 3D compound and convex pieces, 3D broad phase: physics-3d.md
- 2.5D height gate, arcing shots: physics-2d.md
- Scene file format, save/load, migrations, undo: persistence-and-scenes.md
- Selection, picking, marquee, choosing a collider piece by click: universe-and-worlds.md
- Nested worlds, drag to nest, world growth: universe-and-worlds.md
- Matter breaking and substances: matter.md
- Entity Manager panel (COMP, PHYS, LOOK tabs): physics-3d.md (3D bodies), prefabs-textures-extrusion.md (Prefab card); shared component cards: sun-and-lighting.md
- Panels, sizing, spacing, style: ui-layout-and-style.md
- Confirm dialogs: confirm-dialog.md
- Launchers, projectiles, damage: components-and-combat.md
- Prefabs, SAVE AS PREFAB, textures, extrusion: prefabs-textures-extrusion.md
- Dither, post-process, layers, line width: rendering-and-graphics.md
- Graphics settings (window mode, options): rendering-and-graphics.md
- Lights, suns, shadows, darkness: sun-and-lighting.md
- Gears, motors, meshes, animation: meshes-and-mechanisms.md
- Transform tool, geometry editor: editor-tools.md
- Camera, play mode: camera-and-play-mode.md
- Build, tests, conventions, memory rules: build-and-layout.md
## Terms
Four words that are easy to mix up, and what each means in the code:
- **Substance** (`entities/substance.h`): what a stuff is made of, physically: density, hardness, brittleness, cohesion, grip, bounce. Today a matter object's palette holds one per material.
- **Look**: how a thing appears: a texture, a colour, a variety (a matter palette's `MatterLook`, a tile's colour and texture).
- **Material**: a substance with a look. An entry of a matter object's palette (the number each of its cells holds) or, in the world volume, a tile (`World3d_MaterialOfTile`).
- **Textures** (`TexturesComponent`, the COMP card TEXTURES): texture slots painted over a body's footprint surfaces (its top and walls). Appearance only: it has no substance. Saved as `"textures"` (older files and prefabs say `"material"`, which is still read).
- A **mesh** is file geometry (OBJ) drawn instead of a body's shape; its colours and textures come from the file's own MTL materials, which stay inside the mesh registry.
