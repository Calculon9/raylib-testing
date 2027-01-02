# Architecture layers

The code under `src/engine/` (headers in `include/`) is meant to depend downwards only. A module may include headers
from its own layer and from layers above it in this list (lower down the stack), never the other way.

| Layer | Folders | Notes |
| --- | --- | --- |
| 1. Foundations | `common`, `math`, `memory`, `collections`, `filesystem`, `colour` | No game knowledge. |
| 2. Physics | `physics`, `camera` | Bodies, colliders, matter grid. |
| 3. Entities and resources | `entities`, `combat`, `resources` | Component stores. `resources` holds the texture and mesh registries and the texture catalogue; they depend only on layer 1 and raylib, so entities can use them. |
| 4. Worlds | `world` | Universe, 2D and 3D worlds, rendering of worlds. |
| 5. Persistence and editor | `persistence`, `editor` | Scene save and load, undo, gizmos. |
| 6. UI | `ui`, `system/ui` | Panels and dialogs. |
| 7. Application | `system`, `input` | Systems, the frame loop, everything that wires the layers together. |

## How upper layers are reached from below

Persistence needs the camera, the drag state and a way to clear selection, all of which live in the application layer.
It asks through the `SceneHost` hooks (`persistence/scene_host.h`). `system/scene_session.c` registers them at start-up
and also owns the load confirmation dialog (`ScenePrompt_Load`), which calls `SceneIO_CanLoad` first. Use the same
pattern (a small struct of function pointers, registered once, null-safe wrappers) when a lower layer needs to call up.

## Known exceptions

- `persistence/scene_fragment.c` includes `system/clipboard.h`, and `persistence/scene_world_codec.c` includes
  `system/post_process.h` (world style names).
- `entities/entity_registry.c` includes world headers.
- `world/world.h` includes `system/systems.h`.
- `common/input/input_system.c` is application code filed under `common`.
- `G_Universe` and `G_UIState` are global singletons reachable from `system` and `system/ui`, which also hold a large
  number of file-level mutable statics.
- Several modules form include cycles through `system`.

New code should not add to this list. Fix an exception when you are already working in that file.