# Build and Layout

Part of the repository guide; see [../REPOSITORY_GUIDE.md](../../REPOSITORY_GUIDE.md) for the index.

## Repository Layout

- `include/` contains public headers grouped by subsystem.
- `src/` contains the application entry point and grouped C implementations.
- `tools/` contains the PowerShell test helpers (quiet UI driving and screenshots in `labquiet.ps1`, the matter benchmark and frame test runners, and `run_tests.ps1` for the headless tests in `tests/`). They find the repository root from their own location; build outputs and logs stay under `build/`.
- `src/common/` contains shared low-level utilities such as collections, memory, math, colour, and input helpers.
- `src/engine/` contains the runtime engine modules, including physics, world, camera, editor, and UI systems.
- `src/resources/` contains runtime resources copied beside the built executable.
- `tests/` contains the headless engine regression tests and the broad-phase benchmark, built by CMake (see Testing below).
- `docs/` contains technical and architectural notes.
- `build/` contains generated CMake files, object files, executables, and downloaded dependencies. It is generated output, not source.
- `.vscode/tasks.json` defines the supported CMake tasks.
- `.vscode/launch.json` defines the Visual Studio debugger and the PATH-based debugger configurations.

Important source areas include:

| Area | Responsibility |
| --- | --- |
| `src/raylib_game.c` | Application globals, screen lifecycle, transitions, and the main loop. |
| `src/engine/system/` | Cross-cutting systems such as panels, input routing, viewport management, debugging, and utility functions. |
| `src/engine/ui/` | UI element trees, layout, constructors, text fields, rendering, and input handling. |
| `src/engine/world/` | Universe and world state, world rendering, and entity lookup. |
| `src/engine/physics/` | Body2d/entity physics and related simulation data. |
| `src/common/math/` | Vectors, geometry, coordinate spaces, and transforms. |
| `src/common/memory/` and `src/common/collections/` | Allocation wrappers, pools, arrays, and maps (including `flat_map`, header in `include/collections/`). |
| `src/engine/camera/` and `src/common/input/` | Camera transforms and shared pointer/drag input state. |

CMake recursively includes `.c` files under `src/`, excluding generated `CMakeFiles` directories. A new source file under `src/` is therefore normally picked up automatically after CMake reconfiguration.

## Build and Debug

From a terminal (and in Kiro) use the CMake presets in `CMakePresets.json` (MSYS2 UCRT64 gcc and Ninja): `cmake --preset debug` then `cmake --build --preset debug` (or `release`), which writes `build/Debug/raylib-game/raylib-game.exe` (or `build/Release/...`). The Debug preset compiles with `-g -Og` (debug symbols, light optimisation: the simulation runs about twice as fast as with no optimisation, and gdb still works with a few variables shown as optimised out); Release uses `-O3 -DNDEBUG`. In VS Code the task `Build (PATH)` configures Debug output in `build/Debug` and then builds it:

```text
cmake -DCMAKE_BUILD_TYPE=Debug -S . -B build/Debug
cmake --build build/Debug
```

The resulting executable is normally:

```text
build/Debug/raylib-game/raylib-game.exe
```

**One folder per build, nothing else in `build/`.** The presets (`CMakePresets.json`) give each build its own folder, and the VS Code tasks and launch configurations (`.vscode/`) use the same presets, so no build is ever configured into `build/` itself:

| Preset | Folder | Flags | Use |
|---|---|---|---|
| `debug` | `build/Debug` | `-g -Og` | day-to-day work and debugging (reads shaders, styles and prefabs from `src/`) |
| `profile` | `build/Profile` | `-O2 -g` | timing and profiling with symbols |
| `release` | `build/Release` | `-O3` | final performance checks |
| `debug-tests` | `build/Tests` | `-g -Og` | the headless engine tests |

`build/scratch/` is for throw-away output (logs, benchmark results, scripted-run user folders). It is git-ignored with the rest of `build/` and safe to delete at any time. Time the game in Profile or Release: a build configured by hand with plain `-g` is unoptimised and several times slower.
The VS Code launch configurations are `Debug`, `Profile` and `Release`; each builds its preset first. Stop a running debugger before rebuilding if the executable is locked by the active process.
**User data.** The player's own files, `saves/` and `settings.json`, live in the repository's `user/` folder (git-ignored), not in a build folder: every build shares them, and a build folder can be deleted without losing any. `filesystem/user_data.h` resolves the folder: the `GAME_USER_DIR` environment variable when set, else `USER_DATA_DIR` (set by CMake on desktop builds), else the working directory (Web). The lab scripts set `GAME_USER_DIR` to a scratch folder so a scripted run never touches the real saves.

CMake copies `src/resources/` into the executable directory after a native build. The debugger working directory is set to that directory so relative resource paths resolve correctly.

### Testing
`tests/` holds headless regression tests (no window or GPU) and the broad-phase benchmark. They are opt-in (`BUILD_TESTS`, off by default) so the game target is built exactly as before. Run them with `powershell -File tools\run_tests.ps1` (optionally `-Filter <regex>`), or by hand: `cmake --preset debug-tests`, `cmake --build --preset tests`, `ctest --preset tests`.

Each test is one executable (`test_<name>`, output in `build/Tests/tests/`) registered with CTest, defined in `tests/CMakeLists.txt`.

The covered areas are: cell occupancy, cell walls and world growth / trim (pure grid helpers), collision pair keys and container correction, the 2D contact cache and solver, static sleepers and event waking, the line raster width rule, log formatting, the shared convex solid store, the 3D solver (its last section, the sleep round trip, is a hard check: a settled stack rebuilt

from exactly what the scene codec saves stays asleep and wakes on the same frames as the original, and one rebuilt without the sleep keys loads awake), the 3D ray picking, and the matter cell walk (`test_matter_grid_raycast`: `MatterGrid_RayCast` against a brute-force ray / cell-box reference on a cratered block, with tilted rays).

The 3D tests link the `world3d*.c` files with stubs for the registry, universe and matter calls (`tests/world3d_matter_stubs.c` and the stubs in the test files). `bench_world3d_broad_phase [bodies]` times the 3D broad phase and prints a checksum.

Runtime behaviour beyond these is checked through the game (`tools/` scripts, the matter benchmark `tools\run_matter_bench.ps1`, and the matter frame test `tools\run_matter_frametest.ps1`, `MatterBench_FrameTestStep` in `matter_bench.c`).

The frame test's pick check (`FrameTest_CheckPick`) casts a ray down onto each blast centre and requires the hit to sit on a cell: matter touches the hit point (`FrameTest_SolidNear`, the 8 cells within a thousandth of a cell, since the hit lies on a cell boundary) and a quarter cell short of it is empty.

It used to sample a quarter cell PAST the hit instead, which wrongly failed when the throws had tipped the block slightly and the ray clipped only the corner of its first cell (a chord shorter than a quarter cell); whether that happened depended on frame timing, so the check failed now and then.

## Working Conventions

Follow the coding style in [AGENTS.md](../../AGENTS.md) and match the surrounding code for C naming (`Type_Verb` functions, a `2d` / `3d` suffix on kind-specific types), indentation and file naming. Keep public declarations in the appropriate `include/` module header and implementations in the matching `src/` area.

Prefer existing subsystem helpers over ad-hoc state or duplicated UI construction. Keep generated build output under `build/` and do not add generated CMake files to source directories.

## Existing Documentation

- [README.md](../../README.md) is a short overview: what the project is, how to build it, where the docs and tools live.
- [OWNERSHIP.md](../../OWNERSHIP.md) documents manual memory and collection ownership rules.
- [PERFORMANCE_TECHNICAL_ANALYSIS.md](../PERFORMANCE_TECHNICAL_ANALYSIS.md) records the performance optimisation analysis and reported results.
- [UI_STYLE_GUIDE.md](../UI_STYLE_GUIDE.md) is the UI standard: colour roles, typography, spacing and component patterns.
- [AGENTS.md](../../AGENTS.md) contains repository-specific instructions for automated coding work.

**Frame profiler** (`system/frame_profiler.h`, `frame_profiler.c`). Timed PHASES (`PROFILE_BEGIN(PROF_x)` / `PROFILE_END(PROF_x)`, adding up across calls in a frame, never nested with themselves) and COUNTERS (`PROFILE_COUNT_ADD(PROFC_x, n)`, safe from the physics jobs) are folded each second into a `FrameProfileSnapshot` (mean and worst frame per phase, mean per frame per counter, grid cell counts) read with `FrameProfiler_GetSnapshot`. It measures only while the PROFILE log level is on (`RAYLIB_LOG=+profile`, or the LOG tab) or a consumer has called `FrameProfiler_SetWanted(true)` (the STATS tab does while shown); otherwise each call returns at once. Whether a frame is measured is decided at `PROFILE_FRAME_BEGIN`, so switching it on mid-frame cannot leave a stale start time. The STATS tab shows the Frame, Physics and Rendering cards from the snapshot. To add a phase: a `ProfilePhase` entry, its name in `phase_names`, the BEGIN / END pair, and a row in `utility_phase_fields` (`utility_panel_system.c`) with a field in `utility_panel.xml`; a counter is the same with `ProfileCounter`. The draw phases time CPU submission, not the GPU. Code linked into the headless tests (`world3d*.c`) does not call it: its counts are taken by its caller.

**Hashing** (`common/hash.h`). FNV-1a in 64 and 32 bits (`Hash_Fnv1a64`, `Hash_Fnv1a32`, with their seeds), folded over bytes so any type, floats included, hashes without casts. Used by the 3D shape keys (`ShapeKey`, `StaticWorldKey`) and the convex solid store (`ConvexHash`). For change detection and hash tables, not security.
