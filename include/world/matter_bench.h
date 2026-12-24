/**********************************************************************************************
*
MATTER BENCHMARK MODULE
*
A timing benchmark of the matter cell operations, on grids alone (no scene, no world): for a solid 3D cube and a flat
2D plate of several sizes, how long it takes to make and fill the grid, find its exposed faces after a change, build its
collider pieces, label its islands, and break it (a small impact at its surface, and a wide blast). Each operation is
timed over several runs and the mean is logged as "MATTER BENCH: ..." lines (at the PROFILE level, so a release build
logs them too). Sizes over MATTER_MAX_CELLS are reported
as skipped, so the same benchmark can be run before and after the limit is raised.
*
It runs only when asked: at start-up when the environment variable MATTER_BENCH is set (any value), from
InitUniverseSystem after the grid self-check.
*
**********************************************************************************************/
#ifndef MATTER_BENCH_H
#define MATTER_BENCH_H

#include <stdbool.h>

// Run the benchmark when the MATTER_BENCH environment variable is set; returns whether it ran.
bool MatterBench_RunIfRequested(void);

#endif // MATTER_BENCH_H
