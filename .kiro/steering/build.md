---
inclusion: fileMatch
fileMatchPattern: ["**/CMakeLists.txt", "CMakePresets.json", "**/*.cmake", "tests/CMakeLists.txt"]
---
# Build system

C11, built with CMake. raylib, cJSON and Mini-XML are fetched by `FetchContent` during configure.

## Toolchain
Only the MSYS2 UCRT64 (gcc) + Ninja toolchain is installed:
- Compiler `C:/Tools/msys64/ucrt64/bin/cc.exe` (gcc 15.2.0), generator Ninja (`C:/Tools/msys64/ucrt64/bin/ninja.exe`),
  debugger `C:/Tools/msys64/ucrt64/bin/gdb.exe`.
- Output: `build/Debug/raylib-game/raylib-game.exe` (and `build/Profile/...`, `build/Release/...`). One folder per build
  under `build/`, nothing else configured into `build/` itself; throw-away output goes in `build/scratch/`.
- Saves and `settings.json` are in `user/` (git-ignored), shared by every build; scripts set `GAME_USER_DIR` to a scratch
  folder (`filesystem/user_data.h`).
- `.vscode/tasks.json` and `launch.json` are VS Code only and use the same presets; Kiro cannot run them.
  Never use npm, yarn, pnpm or bun.

## Commands (presets in `CMakePresets.json`)
```powershell
$env:PATH = "C:/Tools/msys64/ucrt64/bin;$env:PATH"   # the presets set this; needed if the compiler is not found
cmake --preset debug          # configure (first time, after CMakeLists changes or new source files: sources are globbed)
cmake --build --preset debug  # build; optimised: --preset profile (-O2 -g) or --preset release (-O3)
powershell -File tools\run_tests.ps1   # tests (opt-in BUILD_TESTS, presets debug-tests / tests)
```
Stop a running `raylib-game` first, or the link fails.
