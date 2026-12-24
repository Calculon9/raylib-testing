/**********************************************************************************************
*
MATTER BENCHMARK MODULE (implementation)
*
**********************************************************************************************/
#include "world/matter_bench.h"

#include <stdarg.h> // va_list (BenchPrint)
#include <stdio.h>  // vprintf / fflush
#include <stdlib.h> // getenv

#include "entities/substance.h"
#include "memory/cmemory.h"     // TryAllocateBytes / Deallocate (the islands' labels)
#include "physics/matter_grid.h"
#include "raylib.h"             // GetTime (a high-resolution clock)
#include "world/matter_break.h"

// Runs of each timed operation (the mean is logged).
#define MATTER_BENCH_RUNS 5

// Print one benchmark line straight to stdout. The log levels are bypassed on purpose: PROFILE is off by default and
// each LOG_* call site is rate-limited (a few lines a second), which would drop most of the results.
static void BenchPrint(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
}

// One grid shape to time.
typedef struct BenchCase
{
    const char *name;
    int dim_x, dim_y, dim_z;
} BenchCase;

// The break's sink in the benchmark: no world, so every new object is refused (its cells become particles) and the
// particles are only counted. Timing then covers the whole break, the particle path included.
typedef struct BenchSink
{
    int particles;
} BenchSink;

// Sink: refuse the new object (its cells are emitted as particles instead).
static EntityId BenchSpawn(void *context, MatterGridId cells, float kick)
{
    (void)context;
    (void)cells;
    (void)kick;
    return INVALID_ENTITY_ID;
}

// Sink: count a particle.
static void BenchParticle(void *context, const MatterGrid *grid, int x, int y, int z, float kick)
{
    (void)grid;
    (void)x;
    (void)y;
    (void)z;
    (void)kick;
    ((BenchSink *)context)->particles++;
}

// A new grid of the case's size, every cell matter (cell size 0.1, origin at 0). MATTER_NO_GRID when it is refused.
static MatterGridId MakeSolid(const BenchCase *bench)
{
    const MatterGridId id = MatterGrid_Create(bench->dim_x, bench->dim_y, bench->dim_z, 0.1f, (Vector3d){0.0f, 0.0f, 0.0f});
    MatterGrid *grid = MatterGrid_Get(id);
    for (int z = 0; grid && z < bench->dim_z; z++)
    {
        for (int y = 0; y < bench->dim_y; y++)
        {
            for (int x = 0; x < bench->dim_x; x++)
            {
                MatterGrid_Set(grid, x, y, z, true);
            }
        }
    }
    return grid ? id : MATTER_NO_GRID;
}

// Time one break of a fresh solid grid of the case, run MATTER_BENCH_RUNS times: a ball of `radius_cells` cells at the
// middle of the grid's +x side (at the cells' height for a one-deep grid), at `severity`. Logs the mean time, the cells
// removed and the particles made.
static void TimeBreak(const BenchCase *bench, const char *label, float radius_cells, float severity)
{
    const Substance substance = Substance_Default();
    double total = 0.0;
    int removed = 0, particles = 0;
    for (int run = 0; run < MATTER_BENCH_RUNS; run++)
    {
        const MatterGridId id = MakeSolid(bench);
        MatterGrid *grid = MatterGrid_Get(id);
        if (!grid)
        {
            BenchPrint("MATTER BENCH: %s %s: no memory\n", bench->name, label);
            return;
        }
        const float size = grid->cell_size;
        const Vector3d centre = {(float)bench->dim_x * size, (float)bench->dim_y * size * 0.5f,
                                 (bench->dim_z == 1) ? size * 0.5f : (float)bench->dim_z * size * 0.5f};
        BenchSink counted = {0};
        const MatterBreakSink sink = {.context = &counted, .spawn = BenchSpawn, .particle = BenchParticle};
        EntityId debris[1];
        int debris_count = 0;
        const double start = GetTime();
        removed = MatterBreak_Apply(grid, &substance, centre, radius_cells * size, severity, (unsigned int)run, 2.0f, 0,
                                    &sink, debris, &debris_count);
        total += GetTime() - start;
        particles = counted.particles;
        MatterGrid_Release(id);
    }
    BenchPrint("MATTER BENCH: %-14s %-22s %9.3f ms  (%d cells removed, %d particles)\n", bench->name, label,
             (total * 1000.0) / MATTER_BENCH_RUNS, removed, particles);
}

// Correctness check of the survivor split: a 41 x 3 x 3 bar broken through its middle must leave one half in the grid
// and send the other off (as particles here, the sink refusing new objects). Logs ok or FAILED.
static void CheckSplit(void)
{
    const BenchCase bar = {"split bar", 41, 3, 3};
    const MatterGridId id = MakeSolid(&bar);
    MatterGrid *grid = MatterGrid_Get(id);
    if (!grid)
    {
        BenchPrint("MATTER BENCH: split check: no memory\n");
        return;
    }
    Substance substance = Substance_Default();
    substance.brittleness = 0.0f; // A smooth edge: the hit takes exactly the middle slice
    substance.cohesion = 1.0f;    // No loose cells either
    const Vector3d centre = {20.5f * grid->cell_size, 1.5f * grid->cell_size, 1.5f * grid->cell_size};
    BenchSink counted = {0};
    const MatterBreakSink sink = {.context = &counted, .spawn = BenchSpawn, .particle = BenchParticle};
    EntityId debris[1];
    int debris_count = 0;
    // A ball of 1.45 cells takes the whole middle slice (its corners are 1.41 cells out) and part of the slices beside
    // it, so two equal halves are left; one stays and the other flies.
    const int removed = MatterBreak_Apply(grid, &substance, centre, 1.45f * grid->cell_size, 0.0f, 0u, 0.0f, 0, &sink,
                                          debris, &debris_count);
    const int left = grid->solid_count;
    const bool ok = removed > 0 && (left * 2) + removed == 41 * 3 * 3 && counted.particles == removed + left;
    BenchPrint("MATTER BENCH: split check: %s (%d removed, %d left, %d particles)\n", ok ? "ok" : "FAILED", removed,
               grid->solid_count, counted.particles);
    MatterGrid_Release(id);
}

// Time every operation for one case.
static void RunCase(const BenchCase *bench)
{
    const long long cells = (long long)bench->dim_x * bench->dim_y * bench->dim_z;
    if (cells > MATTER_MAX_CELLS)
    {
        BenchPrint("MATTER BENCH: %-14s skipped: %lld cells is over the limit of %d\n", bench->name, cells, MATTER_MAX_CELLS);
        return;
    }
    double fill = 0.0, faces = 0.0, pieces = 0.0, islands = 0.0;
    int face_count = 0, piece_count = 0, quad_count = 0;
    double quads_full = 0.0, quads_change = 0.0;
    size_t storage = 0;
    for (int run = 0; run < MATTER_BENCH_RUNS; run++)
    {
        double start = GetTime();
        const MatterGridId id = MakeSolid(bench);
        fill += GetTime() - start;
        MatterGrid *grid = MatterGrid_Get(id);
        if (!grid)
        {
            BenchPrint("MATTER BENCH: %-14s no memory\n", bench->name);
            return;
        }
        // Faces after a change (a corner cell emptied), as after an edit or a break.
        MatterGrid_Set(grid, 0, 0, 0, false);
        start = GetTime();
        MatterGrid_Faces(grid, &face_count);
        faces += GetTime() - start;
        // Quads: the first build meshes every chunk; after one more cell changes only its chunk (and any across its
        // sides) is remeshed.
        start = GetTime();
        quad_count = MatterGrid_UpdateQuads(grid);
        quads_full += GetTime() - start;
        MatterGrid_Set(grid, 1, 0, 0, false);
        start = GetTime();
        MatterGrid_UpdateQuads(grid);
        quads_change += GetTime() - start;
        Body3dPiece out[BODY3D_MAX_PIECES];
        start = GetTime();
        piece_count = MatterGrid_BuildPieces(grid, out, NULL);
        pieces += GetTime() - start;
        storage = MatterGrid_StorageBytes(grid); // One MIXED chunk (the emptied corner), the rest FULL
        const size_t label_bytes = (size_t)cells * sizeof(int);
        int *labels = (int *)TryAllocateBytes(label_bytes);
        if (labels)
        {
            start = GetTime();
            MatterGrid_LabelIslands(grid, labels);
            islands += GetTime() - start;
            Deallocate((void **)&labels, label_bytes);
        }
        MatterGrid_Release(id);
    }
    const double runs = (double)MATTER_BENCH_RUNS;
    BenchPrint("MATTER BENCH: %-14s %lld cells (%d x %d x %d)\n", bench->name, cells, bench->dim_x, bench->dim_y, bench->dim_z);
    BenchPrint("MATTER BENCH: %-14s %-22s %9.1f KB  (%.1f KB at a byte a cell)\n", bench->name, "cell storage",
               (double)storage / 1024.0, (double)cells / 1024.0);
    BenchPrint("MATTER BENCH: %-14s %-22s %9.3f ms\n", bench->name, "create + fill", (fill * 1000.0) / runs);
    BenchPrint("MATTER BENCH: %-14s %-22s %9.3f ms  (%d faces)\n", bench->name, "faces after a change", (faces * 1000.0) / runs,
             face_count);
    BenchPrint("MATTER BENCH: %-14s %-22s %9.3f ms  (%d quads)\n", bench->name, "quads, full build",
               (quads_full * 1000.0) / runs, quad_count);
    BenchPrint("MATTER BENCH: %-14s %-22s %9.3f ms\n", bench->name, "quads after a change", (quads_change * 1000.0) / runs);
    BenchPrint("MATTER BENCH: %-14s %-22s %9.3f ms  (%d pieces)\n", bench->name, "collider pieces", (pieces * 1000.0) / runs,
             piece_count);
    BenchPrint("MATTER BENCH: %-14s %-22s %9.3f ms\n", bench->name, "label islands", (islands * 1000.0) / runs);
    TimeBreak(bench, "impact (r 3 cells)", 3.0f, 0.25f);
    TimeBreak(bench, "blast (r 10 cells)", 10.0f, 8.0f);
}

bool MatterBench_RunIfRequested(void)
{
    if (!getenv("MATTER_BENCH"))
    {
        return false;
    }
    static const BenchCase cases[] = {
        {"cube 32^3", 32, 32, 32},     {"cube 64^3", 64, 64, 64},      {"cube 100^3", 100, 100, 100},
        {"cube 128^3", 128, 128, 128}, {"plate 512^2", 512, 512, 1},   {"plate 1000^2", 1000, 1000, 1},
    };
    BenchPrint("MATTER BENCH: start (limit %d cells, %d runs each)\n", MATTER_MAX_CELLS, MATTER_BENCH_RUNS);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++)
    {
        RunCase(&cases[i]);
    }
    CheckSplit();
    BenchPrint("MATTER BENCH: done\n");
    fflush(stdout); // The lines reach a redirected log before the game is closed
    return true;
}
