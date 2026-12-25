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

// FRAME TEST (when the environment variable MATTER_FRAMETEST is set; any value): a scripted stress test in the running
// game, so each measured frame holds everything a real one does (the physics, the hits, the breaks and their rebuilds,
// the debris and the drawing). After the start-up scene has loaded, it puts a matter object of each of several cell
// counts in the scene's 3D world (a block) and 2D world (a plate), in turn, and for each: lets it rest, throws heavy
// objects into it, then blasts it as the Blast tool does (an undo step, then MatterSystem_Blast with the tool's
// default radius and speed). Each phase's frame times (raylib's GetFrameTime) are logged as "MATTER FRAME: ..." lines:
// the mean, the slowest, and how many frames took longer than 20 ms and 33 ms. What it made is removed after each
// object. Call once per frame after the frame is drawn; returns false when the test has finished (the game then
// closes), true otherwise (always, when the test is not asked for).
bool MatterBench_FrameTestStep(void);

#endif // MATTER_BENCH_H
