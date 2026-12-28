/**********************************************************************************************
*
FRAME PROFILER MODULE
*
Per-frame timers and counters, kept as a snapshot other code can read.
PHASES are timed stretches of a frame (PROFILE_BEGIN / PROFILE_END around the code; a phase adds up across several calls in
one frame, and must not nest with itself). COUNTERS are things counted in a frame (PROFILE_COUNT_ADD), such as the pairs
tested, so a slow phase can be read beside what it worked through.
Nothing is measured unless something wants it: the PROFILE log level is on, or a consumer (the STATS tab) has asked with
FrameProfiler_SetWanted. Then every phase's and counter's value for each frame is folded into one-second figures (the
average and the largest frame), published as the snapshot; with the PROFILE level on they are also logged once a second.
Compile it out with FRAME_PROFILER_ENABLED 0, when every macro below expands to nothing.
*
**********************************************************************************************/
#ifndef FRAME_PROFILER_H
#define FRAME_PROFILER_H
#include <stdbool.h>

#define FRAME_PROFILER_ENABLED 1

// Phase identifiers. Each phase accumulates across multiple calls within one frame.
typedef enum
{
    PROF_FRAME = 0, // Whole frame wall time (includes the SetTargetFPS wait inside EndDrawing)
    PROF_UPDATE,    // Update half of the frame
    PROF_DRAW,      // Draw half, between BeginDrawing and EndDrawing
    PROF_ENDDRAW,   // EndDrawing() itself (buffer swap, vsync/driver wait, target-FPS sleep)
    PROF_CMDS,      // ProcessCommandQueue()
    PROF_RESET,     // collisions + resolved_collisions reset, CellOccupancy_Reset/Reserve
    PROF_PHYSICS,   // World2d_PhysicsJob via ExecuteJobs
    PROF_REMAP,     // Attachment/container remap loop
    PROF_SOLID,     // ResolveSolidCellCollisions
    PROF_PAIRS,     // Entity-pair broadphase loop (detection: SAT, gates, callbacks, contact emit)
    PROF_SOLVE,     // Contact solve: sort, warm start, iterations, apply results, clamp
    PROF_GRIDFILL,  // DrawGridSpace fill pass (includes textured cells)
    PROF_GRIDLINES, // DrawGridSpace line pass
    PROF_GRIDLABELS,// DrawGridSpace debug label pass
    PROF_WORLDREGION, // DrawWorldGround + DrawWorldEntities calls
    PROF_PHYSICS3D, // World3d_Update of every 3D world (its fixed steps)
    PROF_MATTER,    // MatterSystem_UpdateWorld3d: stored impacts, breaking and debris
    PROF_SHADOWS,   // The sun's shadow map and the point lights' shadow faces
    PROF_LIGHTMAP,  // The 2D light map: ambience, point lights and their shadows
    PROF_POSTFX,    // PostFX_EndScene: the scene layers, light map multiply, look and dither
    PROF_UI,        // DrawUI: every panel
    PROF_3D_BROAD,   // A 3D step: the sweep that finds candidate pairs
    PROF_3D_DETECT,  // A 3D step: contact detection against the static world and each candidate pair
    PROF_3D_STATIC,  // Of that, the part against the static world (the floor, walls and blocks)
    PROF_3D_EVENTS,  // A 3D step: waking, touch events and which contacts are solved
    PROF_3D_PREPARE, // A 3D step: contact set-up and warm start
    PROF_3D_ITERATE, // A 3D step: the velocity and position iterations
    PROF_3D_SLEEP,   // A 3D step: integration, keeping impulses and putting quiet islands to sleep
    PROF_COUNT
} ProfilePhase;

// Counter identifiers. Each is summed over a frame, then averaged over the second like a phase.
typedef enum
{
    PROFC_PAIRS_2D = 0, // Entity pairs the 2D broad phase handed to detection
    PROFC_CONTACTS_3D,  // Contacts the 3D worlds' steps found
    PROFC_WARM_HITS_3D, // Of those, the ones that found the last step's impulses
    PROFC_PAIRS_DETECTED_3D, // 3D body pairs whose contacts were detected afresh
    PROFC_PAIRS_REUSED_3D,   // 3D body pairs whose contacts were used again (unchanged, or brought up to date)
    PROFC_CONTACT_SOLVES_3D, // 3D contacts solved, summed over the velocity passes (8 a contact at most)
    PROFC_COUNT
} ProfileCounter;

// One second's figures, as published by the last report. `valid` is false until the first second has passed.
typedef struct FrameProfileSnapshot
{
    bool valid;
    int frames;                      // Frames the figures are taken over
    double phase_avg_ms[PROF_COUNT]; // Mean per frame
    double phase_max_ms[PROF_COUNT]; // Worst frame
    double counter_avg[PROFC_COUNT]; // Mean per frame
    long cells;                      // Grid cells over every world (a gauge, counted once a second)
    long cells_present;              // Of those, the ones that exist
} FrameProfileSnapshot;

// The short label of a phase or counter (for reports and the STATS tab).
const char *FrameProfiler_PhaseName(ProfilePhase phase);
const char *FrameProfiler_CounterName(ProfileCounter counter);

#if FRAME_PROFILER_ENABLED
// Start timing a phase (stores the start time; phases must not nest with themselves).
void FrameProfiler_Begin(ProfilePhase phase);
// Stop timing a phase and add the elapsed time to this frame's total for it.
void FrameProfiler_End(ProfilePhase phase);
// Add `amount` to a counter's total for this frame (safe from the physics jobs' threads).
void FrameProfiler_Add(ProfileCounter counter, long amount);
// Call once at the very start of a frame: starts the whole-frame timer.
void FrameProfiler_FrameBegin(void);
// Call once after EndDrawing: folds the frame into the per-second aggregates, publishes the snapshot each second and, with
// the PROFILE log level on, prints the report.
void FrameProfiler_FrameEnd(void);
// Record the grid cell size in pixels (printed as cellpx= on the first report line).
void FrameProfiler_SetCellPx(float cell_px);
// A consumer (the STATS tab) wants the figures: call each frame with whether it is showing them. The profiler measures
// while this is set or the PROFILE log level is on, and costs nothing otherwise.
void FrameProfiler_SetWanted(bool wanted);
// The last published second (all zeros, `valid` false, before the first).
const FrameProfileSnapshot *FrameProfiler_GetSnapshot(void);
#define PROFILE_BEGIN(id) FrameProfiler_Begin(id)
#define PROFILE_END(id) FrameProfiler_End(id)
#define PROFILE_COUNT_ADD(id, amount) FrameProfiler_Add((id), (long)(amount))
#define PROFILE_FRAME_BEGIN() FrameProfiler_FrameBegin()
#define PROFILE_FRAME_END() FrameProfiler_FrameEnd()
#define PROFILE_SET_CELL_PX(px) FrameProfiler_SetCellPx(px)
#else
static inline void FrameProfiler_SetWanted(bool wanted) { (void)wanted; }
static inline const FrameProfileSnapshot *FrameProfiler_GetSnapshot(void)
{
    static const FrameProfileSnapshot empty = {0};
    return &empty;
}
#define PROFILE_BEGIN(id) ((void)0)
#define PROFILE_END(id) ((void)0)
#define PROFILE_COUNT_ADD(id, amount) ((void)0)
#define PROFILE_FRAME_BEGIN() ((void)0)
#define PROFILE_FRAME_END() ((void)0)
#define PROFILE_SET_CELL_PX(px) ((void)0)
#endif // FRAME_PROFILER_ENABLED
#endif // FRAME_PROFILER_H
