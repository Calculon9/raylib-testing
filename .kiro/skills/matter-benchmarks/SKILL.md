---
name: matter-benchmarks
description: Run the matter and physics benchmark and the frame test, and read their results. Use after changes to 2D or 3D physics, colliders, contacts, sleep, the matter grid, matter breaking or debris.
---
# Matter benchmark and frame test

## Benchmark
```powershell
Get-Process raylib-game -ErrorAction SilentlyContinue | Stop-Process
powershell -File tools\run_matter_bench.ps1 -Config Release   # or -Config Debug
```
- Logs: `build\bench_release_log.txt`, `build\bench_debug_log.txt`.
- Pass: every line containing `check: ` reads `check: ok` (there are 14), and the Debug log contains
  `MATTER GRID: 0 self-check(s) failed`.
- Count failures: `Select-String -Path build\bench_release_log.txt -Pattern 'check: (?!ok)'`.
- The pile lines must keep their counts. Current values: 2D piles `12 bodies, 12 boxes, 16 contacts, 12 asleep,
  lowest centre 0.40`; 3D `pile of matter ... 67 contacts, 12 asleep, lowest centre 0.34` and
  `pile of boxes ... 60 contacts, 12 asleep, lowest centre 0.39`. Timings vary about 20% between runs.
- To compare before and after, copy the log first (e.g. `build\bench_before.txt`) and compare the check and count
  lines with the timings ignored.

## Frame test
```powershell
powershell -File tools\run_matter_frametest.ps1 -Config Release [-Profile]
```
- Log: `build\frametest_release_log.txt`.
- Pass: every ` pick ` line reads `ok` or `skipped: <reason>`.
- Frame times are capped at 60 fps (16.67 ms), so they cannot show a physics slowdown: use the bench for that.
