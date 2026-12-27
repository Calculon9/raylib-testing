---
inclusion: always
---
# Reading and verifying

## Reading
- `docs/REPOSITORY_GUIDE.md` is a short index. Read it, then search (`Select-String`) the one `docs/guide/*.md` file
  for the subsystem you need. Do not read every guide file.
- Search for a symbol rather than reading whole large files (`state_manager_system.c`, `world3d*.c`).

## How much to verify
| Change | Checks |
|---|---|
| Comments, docs, text, UI wording or layout | Debug build |
| UI behaviour, input, selection | Debug build, `tools\run_tests.ps1`, one UI check (skill `ui-testing`) |
| 2D/3D physics, colliders, contacts, sleep | Debug build, tests, Release matter bench once (skill `matter-benchmarks`) |
| Matter grid, breaking, debris | Debug build, tests, Release and Debug bench, frame test (skill `matter-benchmarks`) |
| Scene/prefab format | Debug build, tests, one load and re-save of a scene |
| Before a push | Release build as well |

Debug build: `Get-Process raylib-game -ErrorAction SilentlyContinue | Stop-Process; $env:PATH="C:/Tools/msys64/ucrt64/bin;$env:PATH"; cmake --build --preset debug`
(`--preset release` for Release). Skip any check the user has said to skip.

## Sub-agents
Keep briefs short (point at files, don't restate them) and reports to a short summary. Do small edits (one or two
files) directly, without a sub-agent.
