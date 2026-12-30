# Persistence, Scenes and Undo

Part of the repository guide; see [../REPOSITORY_GUIDE.md](../../REPOSITORY_GUIDE.md) for the index.

## Persistence (save/load)

The whole scene (camera, every world, cells and entities with their components) is written to one JSON file per save slot, `saves/<slot>.json` in the user data folder (`user/saves/` in the repository, shared by every build; `filesystem/user_data.h`) (the first slot is `quicksave`), and read back by the same module. Requests are queued and run at ONE point per frame, `SceneIO_Service`, called right after `ProcessCommandQueue` in `UpdateWorldSimulation`, so no world is mid-update while the scene is read or replaced.

**Start-up.** `main` calls `SceneIO_RequestLoadLatest` after the gameplay screen is set up: it queues a load (no confirmation) of the newest `saves/*.json` by modification time (`FS_FileModifiedTime`; `.bak` / `.tmp` files are not matched), which runs at the first frame's service point. With no save the default scene stays.

**Hotkeys and buttons.** Ctrl+S saves, Ctrl+O loads (both ignored while a UI element has focus), both on the CURRENT slot (`SceneIO_CurrentSlot`: the slot last saved or loaded, `quicksave` until then, so after start-up the newest save's). Loading asks first: Ctrl+O and the toolbar Load button call `SceneIO_PromptLoad`, which opens the confirmation dialog (below, naming the slot) and only its LOAD button queues the load. With no such file it shows "No such save" and opens nothing.

**Save slots (Utility panel, SCENES tab).** A dropdown shows the current slot and lists the saves (`SceneIO_ListSlots`: `saves/*.json` whose names are valid slot names, newest first, at most `SCENE_MAX_SLOTS`); picking one asks to load it. SAVE AS SCENE saves to the typed Name (capitals made small, spaces made `_`; empty: the current slot), which becomes the current slot. Wired in `utility_panel_system.c`.

The toolbar file group (`tool_save`, `tool_load`) runs the `save-scene` / `load-scene` commands (`CMD_SAVE_SCENE` / `CMD_LOAD_SCENE`). Ctrl+Alt+R runs the round-trip self-check (below). The result of each action shows for about four seconds in the info strip (`infostrip.status`). Ctrl held disables W/A/S/D panning and the basis editor's O scaling so the shortcuts do not clash.

On Web the requests only report "Not available on Web".

**Undo and redo** (`include/editor/undo.h`, `src/engine/editor/undo.c`). Ctrl+Z undoes, Ctrl+Y or Ctrl+Shift+Z redoes (ignored while a UI element has focus, and refused with "Release the mouse first" while a button is held or a drag is in progress).

A step is the whole scene just before an edit, saved with `SceneIO_SaveToMemory` and restored with `SceneIO_LoadText` at the service point (`Undo_Service`, right after `SceneIO_Service`). The camera is kept as it is across a restore; the selection is cleared, because a load gives every entity a new id.

An undo restores everything, so simulation progress since the step is undone too.
- *When a step is taken.* `Undo_BeginFrame` (first thing in `UpdateInputSystem`) snapshots the scene at every left press, before any tool or drag captures anything (a drag holds transient state, such as zeroed collision roles, that must never be saved). The gesture's first edit promotes that snapshot to a step; the rest of the gesture adds nothing, so a whole drag is one step.
  An edit with no gesture open (a key, a value typed and committed) snapshots there and then. At most one step per frame; up to 64 steps (and 256 MB) are kept, oldest dropped first.
- *Edit hooks* call `Undo_NoteEdit` before they change anything: `EnqueueCommand` for the edit commands (create, delete, move, components, cells, worlds, 3D bodies), the 2D body drag (`MoveEntityByDragDelta`), the world drag, the geometry editor's vertex drag, `Body3dFields_RebuildInPlace`
  (every body reshape: fields, pieces, corners, outline drags, FIT), the transform tool, the nudge tool and the debug spawn key. UI buttons, slider writes and field commits call `Undo_NoteUiAction` instead: they may or may not edit the scene, so a step that turns out identical to the scene is skipped when undoing.
- *Not steps.* Everything inside `UpdateWorldSimulation` (the command drain, the service point, world updates) and firing run between `Undo_Suspend` / `Undo_Resume`, so the simulation's own spawns, deaths and portal moves take none.
- *Redo* is kept only while the scene is as the last undo or redo left it: `Undo_NoteEdit` drops it at once; after `Undo_NoteUiAction` the next redo compares the scene with the restored text first.

**Copy and paste** (`include/persistence/scene_fragment.h`). Ctrl+C copies the selected bodies (2D entities and 3D bodies, any worlds) to the system clipboard as JSON text (`{"fragment":1,"anchor":[x,y],"entities":[...],"bodies":[...]}`), written with the scene codecs' own records, so a copy keeps shape, collider pieces, flags, components and matter cells. Ctrl+V queues `CMD_PASTE_ENTITIES` (one undo step) into the world under the pointer, with the copy's mean position at the pointer; the new bodies are selected. A pasted body gets a new id, starts awake and at rest, and a 3D body keeps its height. References between copied bodies (parent, projectile owner) are remapped; references to anything not copied are dropped. A world's camera marker is not copied, and only bodies of the target world's kind are pasted (2D entities into a 2D world, 3D bodies into a 3D world). Both keys are ignored while a text box has focus.
**Layout** (`include/persistence/`, `src/engine/persistence/`):

- `scene_io.c`: requests, the service point, saved-id assignment, the streaming writer (hand-written `fprintf`, `%.9g` floats so every float round-trips exactly), durable file replacement (write `<file>.tmp`, `FS_FlushToDisk`, then `FS_ReplaceFile`:
  `ReplaceFileA` or `MoveFileExA` with write-through on Windows, copy to `.bak` then `rename()` on POSIX; a failure leaves the previous save intact), the in-memory writer (`SceneIO_SaveToMemory`), the sleeper audit and the self-check.
- `scene_world_codec.c`, `scene_body2d_codec.c`, `scene_component_codec.c`: one codec per level. Components use a table indexed by `EntityComponentType` with `_Static_assert`s on the table size and component sizes, so a new component cannot be forgotten silently.
- `scene_load.c`: the loader. `scene_migrations.c`: schema versions (`SCENE_SCHEMA_MIN`..`SCENE_SCHEMA_CURRENT`; a newer file is refused, unknown keys are ignored and listed in debug logs).
  Schema 2 adds `"engine": "2d" | "3d"` to every world (`world/world_kind.h`, the engine that simulates it, fixed at creation); the 1 -> 2 migration stamps `"2d"` on every world of an older file, and this build refuses a `"3d"` world until the 3D engine exists.
  Schema 3 makes the sun a world component: a world's `components` may hold `"sun": { "heading", "elevation", "strength", "ambient" }`, and a `"light"` is a point light only (`colour`, `radius`, `intensity`, `anchor`, `height`).
  The 2 -> 3 migration (`SceneMigrate_2To3`, which schema 1 files also pass through) turns every saved LIGHT of type sun, and every LIGHT carried by a world itself, into a Sun on the owning world with the same heading, elevation, strength and ambient (a missing elevation becomes overhead); a sun entity is removed from the entity list (only its light when it has other components);
  if one world would get two suns the one the old lookup chose is kept (the world's own light, else the first sun entity) and the others are dropped with a logged warning; point lights are unchanged.
  The same step resets a 3D world whose saved `"gravity"` is exactly 10 to 0 (a logged warning): a 3D world made from the NEW WORLD panel used to take that panel's default of 10 as its y (sideways) pull by accident; a 3D world with any other value keeps it, and 2D worlds are untouched.
  Schema 6 makes spin a component: the 5 -> 6 step (`SceneMigrate_5To6`; older files pass through it too) turns a gear with `is_driver: true` into a `motor` (speed = `drive_angular_velocity`, else the gear's `spin_rate`, else 2 rad/s) and a rotor with `auto_spin` true (the old default) into a `motor`
  (speed = `spin_rate`, 2 rad/s when not positive), both with `max_torque` 1000 N m, and removes the keys `is_driver`, `drive_angular_velocity`, `auto_spin` and `spin_rate`; a gear that was not a driver and a rotor with `auto_spin` false get no motor.
  A file saved by this build (schema 3) is refused by an older build ("Saved by a newer version"); older files load and render as before.

**Ids.** Saved ids ("sid") are dense: root world 1, nested worlds in `Universe.worlds[]` order, then each world's entities in `objects` order. Every cross reference (parent, portal destination, projectile owner, launcher target) is stored as a sid and remapped on load. Live ids are allocated fresh with `EntityRegistry_AllocateId`; the registry is never re-initialised.

**Load phases.** A parse, migrate and validate everything (a bad file changes nothing). B snapshot the live scene to memory. C clear transient input, selection and drag snapshots, then `Universe_Reset`. D create worlds and allocate ids. E build and register each entity. F link worlds, rebuild spatial maps, seed sleep records, restore the camera.

A failure after C reloads the snapshot; if that also fails the universe is left as a fresh empty root.

**Sleeping entities stay asleep.** A sleeper is the SLEEPING flag plus zeroed motion, but the wake rules read `ContactPersist` records, not entity fields. The loader therefore (1) recomputes mass properties with `Body2d_RefreshMassProperties`

(sleepers never get them recomputed, and the wake rules classify a sleeper from its inverse mass), (2) registers with `World2d_AddBodyRestore` (no quiet wake), (3) attaches components before registering so no lifecycle hook runs, (4) calls `Body2d_Sleep` last, and (5) re-creates the sleeping pairs from the file's `sleep_pairs`

(with `ContactPersist_Touch`, which also fixes the pair order after the id remap) and replays `noted_gone`. Never call a waker from the load path (`Body2d_Wake`, `World2d_AddBody`, `World_MoveBody`, `EntityFactory_*` and the others listed at the top of `scene_load.c`). After a load the sleeper count is logged again 120 frames later and the status line warns if sleepers woke.

**Self-check (Ctrl+Alt+R).** Saves to memory (A), loads A, saves again (B) and requires A and B to match byte for byte, every sleeping pair re-seeded and the same sleeper count. It logs and shows PASS or FAIL (with the first differing line). Entity ids change, but the scene is equivalent afterwards.

