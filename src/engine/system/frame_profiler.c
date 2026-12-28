// Frame profiler: per-frame timers and counters folded into one-second figures (see include/system/frame_profiler.h).
#include "system/frame_profiler.h"
#include <stdatomic.h>
#include <stdio.h>
#include "raylib.h"
#include "common/common.h" // LOG_PROFILE, Log_IsLevelEnabled
#include "math/coordinate_space.h"
#include "world/universe.h"

// Short labels used in the report and the STATS tab, indexed by ProfilePhase / ProfileCounter.
static const char *const phase_names[] = {
    "frame", "update", "draw", "enddraw", "cmds", "reset", "physics", "remap", "solid",
    "pairs", "solve", "gridfill", "gridlines", "gridlabels", "worldregion", "physics3d", "matter", "shadows",
    "lightmap", "postfx", "ui", "3d_broad", "3d_detect", "3d_static", "3d_events", "3d_prepare", "3d_iterate", "3d_sleep"};
static const char *const counter_names[] = {"pairs2d", "contacts3d", "warm3d", "pairs_new3d", "pairs_reused3d", "solves3d"};
// One name per phase and counter: a phase or counter added without its name fails to build here.
_Static_assert(ARRAY_COUNT(phase_names) == PROF_COUNT, "phase_names needs one name per ProfilePhase");
_Static_assert(ARRAY_COUNT(counter_names) == PROFC_COUNT, "counter_names needs one name per ProfileCounter");

const char *FrameProfiler_PhaseName(ProfilePhase phase)
{
    return ((int)phase >= 0 && phase < PROF_COUNT) ? phase_names[phase] : "?";
}

const char *FrameProfiler_CounterName(ProfileCounter counter)
{
    return ((int)counter >= 0 && counter < PROFC_COUNT) ? counter_names[counter] : "?";
}

#if FRAME_PROFILER_ENABLED
// Per-phase state: start time, this frame's running total, and the one-second aggregates.
static double phase_start[PROF_COUNT];
static double frame_total[PROF_COUNT];
static double second_sum[PROF_COUNT];
static double second_max[PROF_COUNT];
// Per-counter state. The frame totals are atomic because the physics jobs of several worlds can add at once.
static _Atomic long counter_frame[PROFC_COUNT];
static double counter_second_sum[PROFC_COUNT];
static int second_frames = 0;
static double second_started = -1.0;
static float last_cell_px = 0.0f; // Most recent grid cell size in pixels (set by DrawGridSpace).
static bool wanted = false;       // A consumer (the STATS tab) wants the figures
// Whether this frame is being measured, decided once at FrameBegin so a switch mid-frame cannot leave a phase with a
// stale start time. Begin, End and Add do nothing outside a measured frame.
static bool frame_measured = false;
static FrameProfileSnapshot snapshot;

void FrameProfiler_SetWanted(bool want)
{
    wanted = want;
}

const FrameProfileSnapshot *FrameProfiler_GetSnapshot(void)
{
    return &snapshot;
}

// Record the grid cell size in pixels for the next report line.
void FrameProfiler_SetCellPx(float cell_px)
{
    last_cell_px = cell_px;
}

// Start timing a phase.
void FrameProfiler_Begin(ProfilePhase phase)
{
    if (!frame_measured)
        return; // Nothing wants the figures: skip the clock read entirely.
    phase_start[phase] = GetTime();
}

// Stop timing a phase and accumulate the elapsed seconds into this frame's total.
void FrameProfiler_End(ProfilePhase phase)
{
    if (!frame_measured)
        return;
    frame_total[phase] += GetTime() - phase_start[phase];
}

// Add to a counter's total for this frame.
void FrameProfiler_Add(ProfileCounter counter, long amount)
{
    if (!frame_measured)
        return;
    atomic_fetch_add_explicit(&counter_frame[counter], amount, memory_order_relaxed);
}

// Start the whole-frame timer, when the frame is to be measured.
void FrameProfiler_FrameBegin(void)
{
    frame_measured = wanted || Log_IsLevelEnabled(LOG_LEVEL_PROFILE);
    if (!frame_measured)
        return;
    if (second_started < 0.0)
    {
        second_started = GetTime();
    }
    FrameProfiler_Begin(PROF_FRAME);
}

// Count the grid cells of every world: all of them, and those that exist. Once a second only, so the count does not
// distort the measurement.
static void CountCells(long *out_total, long *out_present)
{
    long total_cells = 0;
    long present_cells = 0;
    for (int w = 0; w < G_Universe.world_count; w++)
    {
        const DArray *cells = &G_Universe.worlds[w].base.grid_space.space.cells;
        const Cell *items = (const Cell *)cells->items;
        total_cells += (long)cells->count;
        for (size_t c = 0; c < cells->count; c++)
        {
            if (items[c].flags & CELL_FLAG_PRESENT)
            {
                present_cells++;
            }
        }
    }
    *out_total = total_cells;
    *out_present = present_cells;
}

// Print the second's figures as two log lines: totals, then each phase's and counter's mean and worst frame.
static void LogReport(void)
{
    LOG_PROFILE("cells=%ld present=%ld fps=%d frames=%d cellpx=%.2f", snapshot.cells, snapshot.cells_present, GetFPS(),
                snapshot.frames, last_cell_px);
    // Build line 2 in a buffer so it reaches the logger as one message (snprintf stays within the buffer).
    char phases[32 * PROF_COUNT + 32]; // About 30 characters a phase
    size_t used = (size_t)snprintf(phases, sizeof(phases), "ms avg/max:");
    for (int p = 0; p < PROF_COUNT && used < sizeof(phases); p++)
    {
        used += (size_t)snprintf(phases + used, sizeof(phases) - used, " %s=%.2f/%.2f%s", phase_names[p],
                                 snapshot.phase_avg_ms[p], snapshot.phase_max_ms[p], (p == PROF_COUNT - 1) ? "" : " |");
    }
    LOG_PROFILE("%s", phases);
    char counters[160];
    used = (size_t)snprintf(counters, sizeof(counters), "per frame:");
    for (int c = 0; c < PROFC_COUNT && used < sizeof(counters); c++)
    {
        used += (size_t)snprintf(counters + used, sizeof(counters) - used, " %s=%.1f", counter_names[c],
                                 snapshot.counter_avg[c]);
    }
    LOG_PROFILE("%s", counters);
}

// Fold the finished frame into the per-second aggregates; once a second, publish the snapshot (and print it when the
// PROFILE level is on) and reset.
void FrameProfiler_FrameEnd(void)
{
    if (!frame_measured)
        return;
    FrameProfiler_End(PROF_FRAME);
    frame_measured = false; // The frame is over: nothing more is added to it
    // Fold this frame's totals into the sums and maxima, then clear them for the next frame.
    for (int p = 0; p < PROF_COUNT; p++)
    {
        second_sum[p] += frame_total[p];
        if (frame_total[p] > second_max[p])
        {
            second_max[p] = frame_total[p];
        }
        frame_total[p] = 0.0;
    }
    for (int c = 0; c < PROFC_COUNT; c++)
    {
        counter_second_sum[c] += (double)atomic_exchange_explicit(&counter_frame[c], 0, memory_order_relaxed);
    }
    second_frames++;
    if (GetTime() - second_started < 1.0)
    {
        return;
    }
    // Publish the second.
    snapshot.valid = true;
    snapshot.frames = second_frames;
    for (int p = 0; p < PROF_COUNT; p++)
    {
        snapshot.phase_avg_ms[p] = 1000.0 * second_sum[p] / second_frames;
        snapshot.phase_max_ms[p] = 1000.0 * second_max[p];
        second_sum[p] = 0.0;
        second_max[p] = 0.0;
    }
    for (int c = 0; c < PROFC_COUNT; c++)
    {
        snapshot.counter_avg[c] = counter_second_sum[c] / second_frames;
        counter_second_sum[c] = 0.0;
    }
    CountCells(&snapshot.cells, &snapshot.cells_present);
    if (Log_IsLevelEnabled(LOG_LEVEL_PROFILE))
    {
        LogReport();
    }
    second_frames = 0;
    second_started = GetTime();
}
#endif // FRAME_PROFILER_ENABLED
