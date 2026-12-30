# raylib-testing

A C11 game and editor built on [raylib](https://www.raylib.com/) 5.5. It simulates a universe of nested worlds. Each world runs either a 2D physics engine (Body2d entities on a cell grid) or a 3D rigid-body engine, and either kind can be viewed in a 2D or a tilted 3D camera. It has an in-game editor with XML-defined UI panels, prefabs, components, matter (destructible cell bodies), post-processing and JSON scene saving.

## Build

Dependencies (raylib, cJSON, Mini-XML) are fetched by CMake during configure. The supported toolchain on this machine is MSYS2 UCRT64 (gcc) with Ninja, through the presets in `CMakePresets.json`:

```powershell
cmake --preset debug          # configure (first time, or after CMakeLists.txt changes)
cmake --build --preset debug  # build; "profile" (-O2 with symbols) and "release" (-O3) are the optimised builds
```

The executable is `build/Debug/raylib-game/raylib-game.exe` (`build/Profile/...`, `build/Release/...`). Each build has its own folder under `build/`; the player's saves and settings are in `user/`, shared by all of them.

## Tests

Headless regression tests live in `tests/` and are opt-in:

```powershell
powershell -File tools\run_tests.ps1
```

## Where things are

- `src/` and `include/`: engine and application code, grouped by subsystem.
- `docs/`: `REPOSITORY_GUIDE.md` (subsystems and behaviour), `UI_STYLE_GUIDE.md`, `UI_MARKUP_SYNTAX.md`.
- `tools/`: PowerShell helpers (tests, matter benchmark, UI driving and screenshots).
- `OWNERSHIP.md`: memory and collection ownership rules. `AGENTS.md`: instructions for automated coding work.

Licence: see `LICENSE`.
