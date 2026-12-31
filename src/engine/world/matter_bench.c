/**********************************************************************************************
*
MATTER BENCHMARK MODULE (implementation)
*
**********************************************************************************************/
#include "world/matter_bench.h"

#include <math.h>   // fabsf
#include <stdarg.h> // va_list (BenchPrint)
#include <stdio.h>  // vprintf / fflush
#include <stdlib.h> // getenv

#include "entities/entity_registry.h" // Ids and matter components of the physics checks' matter bodies
#include "entities/matter.h"    // MatterPalette, Matter_MassProperties
#include "entities/substance.h"
#include "memory/cmemory.h"     // TryAllocateBytes / Deallocate (the islands' labels)
#include "physics/collider2d.h" // Collider2d (the 2D collider check)
#include "physics/matter_grid.h"
#include "raylib.h"             // GetTime (a high-resolution clock)
#include "world/matter_body3d.h"   // MATTER_MAX_RADIUS_CELLS / MATTER_BLAST_SEVERITY (the break-path timing)
#include "world/matter_body2d.h" // MatterBody2d_HullCollider (a 2D matter entity's hull)
#include "world/world2d_internal.h" // World2d_CheckCollisionSat (the 2D cell collision check)
#include "world/world.h"         // World (the frame test's worlds)
#include "world/universe.h"      // G_Universe (the frame test's worlds, and the owner of the 2D pile's world)
#include "system/systems.h"      // frame_counter (the 2D step's time, set for the 2D pile)
#include "editor/undo.h"         // Undo_NoteEdit (the frame test blasts as the Blast tool does)
#include "system/command_system.h"         // EnqueueDeleteEntity (the frame test's clean-up)
#include "system/entities/matter_system.h" // MatterSystem_Blast
#include "world/world3d.h"       // World3d_Create / World3d_Update (the pile test)
#include "world/matter_break.h"
#include "world/matter_debris.h"          // The leak check's drops
#include "entities/fluid_catalogue.h"     // The leak check's water
#include "entities/substance_catalogue.h" // The substance check's presets
#include "system/entities/fluid_system.h" // FluidSystem_UpdateWorld3d (the leak and buoyancy checks)
#include "world/fluid_spill.h"            // The buoyancy check's pool
#include "entities/health.h"              // The buoyancy check's diver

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
    const MatterPalette palette = MatterPalette_Single(Substance_Default());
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
        removed = MatterBreak_Apply(grid, &palette, centre, radius_cells * size, severity, (unsigned int)run, 2.0f, 0,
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
    const MatterPalette palette = MatterPalette_Single(substance);
    const int removed = MatterBreak_Apply(grid, &palette, centre, 1.45f * grid->cell_size, 0.0f, 0u, 0.0f, 0, &sink,
                                          debris, &debris_count);
    const int left = grid->solid_count;
    const bool ok = removed > 0 && (left * 2) + removed == 41 * 3 * 3 && counted.particles == removed + left;
    BenchPrint("MATTER BENCH: split check: %s (%d removed, %d left, %d particles)\n", ok ? "ok" : "FAILED", removed,
               grid->solid_count, counted.particles);
    MatterGrid_Release(id);
}

// Correctness check of the split floods (SettleByFloods): a square ring 41 x 41 cells across, 3 cells thick and 3 deep.
// Cut once through one side, the two ends join the long way round, far beyond the box round the hole, so nothing may
// leave. Cut again through the opposite side, it falls in two equal halves: one stays and the other flies (as particles,
// the sink refusing new objects). Logs ok or FAILED.
static void CheckRing(void)
{
    const MatterGridId id = MatterGrid_Create(41, 41, 3, 0.1f, (Vector3d){0.0f, 0.0f, 0.0f});
    MatterGrid *grid = MatterGrid_Get(id);
    if (!grid)
    {
        BenchPrint("MATTER BENCH: ring split check: no memory\n");
        return;
    }
    for (int z = 0; z < 3; z++)
    {
        for (int y = 0; y < 41; y++)
        {
            for (int x = 0; x < 41; x++)
            {
                MatterGrid_Set(grid, x, y, z, x < 3 || x > 37 || y < 3 || y > 37);
            }
        }
    }
    const int total = grid->solid_count;
    Substance substance = Substance_Default();
    substance.brittleness = 0.0f; // Smooth edges and no loose cells, as CheckSplit
    substance.cohesion = 1.0f;
    const MatterPalette palette = MatterPalette_Single(substance);
    BenchSink counted = {0};
    const MatterBreakSink sink = {.context = &counted, .spawn = BenchSpawn, .particle = BenchParticle};
    EntityId debris[1];
    int debris_count = 0;
    // The middle of the bottom side (x 20, y 0 .. 2), then of the top side (y 38 .. 40): each ball of 1.45 cells takes
    // that side's middle slice whole.
    const float s = grid->cell_size;
    const int first = MatterBreak_Apply(grid, &palette, (Vector3d){20.5f * s, 1.5f * s, 1.5f * s}, 1.45f * s, 0.0f, 0u,
                                        0.0f, 0, &sink, debris, &debris_count);
    const bool whole = first > 0 && grid->solid_count == total - first && counted.particles == first;
    const int after_first = grid->solid_count;
    const int particles_first = counted.particles;
    const int second = MatterBreak_Apply(grid, &palette, (Vector3d){20.5f * s, 39.5f * s, 1.5f * s}, 1.45f * s, 0.0f, 0u,
                                         0.0f, 0, &sink, debris, &debris_count);
    // The second cut leaves two mirror halves: one stays, the other (as many cells) left the grid with the cut, as
    // particles (thinned to MATTER_MAX_PARTICLES a break, so only their presence is checked).
    const int left = grid->solid_count;
    const bool halves = second > 0 && (left * 2) + second == after_first && counted.particles > particles_first;
    BenchPrint("MATTER BENCH: ring split check: %s (one cut: %s; two cuts: %d left of %d)\n", (whole && halves) ? "ok" : "FAILED",
               whole ? "whole" : "SPLIT", left, after_first - second);
    MatterGrid_Release(id);
}

// Correctness check of the remembered hull (MatterGrid_HullStillHolds, which lets a rebuild keep a body's hull): on a
// full 10 x 10 x 10 grid with a hull made, removing an inner cell keeps it; trimming the grid after emptying its
// x = 0 layer (no extreme cell there once the hull is remade) keeps it too; removing a corner cell (furthest along a
// diagonal) drops it; adding a cell drops it. Logs ok or FAILED.
static void CheckHullMemo(void)
{
    const MatterGridId id = MatterGrid_Create(10, 10, 10, 0.1f, (Vector3d){0.0f, 0.0f, 0.0f});
    MatterGrid *grid = MatterGrid_Get(id);
    if (!grid)
    {
        BenchPrint("MATTER BENCH: hull memo check: no memory\n");
        return;
    }
    for (int z = 0; z < 10; z++)
    {
        for (int y = 0; y < 10; y++)
        {
            for (int x = 0; x < 10; x++)
            {
                MatterGrid_Set(grid, x, y, z, true);
            }
        }
    }
    Body3dPiece piece;
    const bool made = MatterGrid_HullPiece(grid, &piece);
    MatterGrid_Set(grid, 5, 5, 5, false); // Inside: no direction's furthest cell
    const bool inner_kept = MatterGrid_HullStillHolds(grid);
    // Empty the x = 0 layer and trim: the hull must be remade (its -x cells went), then trimming shifts the cells.
    for (int z = 0; z < 10; z++)
    {
        for (int y = 0; y < 10; y++)
        {
            MatterGrid_Set(grid, 0, y, z, false);
        }
    }
    const bool layer_dropped = !MatterGrid_HullStillHolds(grid);
    MatterGrid_HullPiece(grid, &piece);
    MatterGrid_Trim(grid);
    const bool trim_kept = grid->dim_x == 9 && MatterGrid_HullStillHolds(grid);
    MatterGrid_Set(grid, 8, 9, 9, false); // The corner furthest along (+x, +y, +z) after the trim
    const bool corner_dropped = !MatterGrid_HullStillHolds(grid);
    MatterGrid_HullPiece(grid, &piece);
    MatterGrid_Set(grid, 4, 5, 5, true); // Gains matter (refilling the hole, one cell lower in x after the trim)
    const bool added_dropped = !MatterGrid_HullStillHolds(grid);
    const bool ok = made && inner_kept && layer_dropped && trim_kept && corner_dropped && added_dropped;
    BenchPrint("MATTER BENCH: hull memo check: %s (inner %s, layer %s, trim %s, corner %s, added %s)\n", ok ? "ok" : "FAILED",
               inner_kept ? "kept" : "DROPPED", layer_dropped ? "dropped" : "KEPT", trim_kept ? "kept" : "DROPPED",
               corner_dropped ? "dropped" : "KEPT", added_dropped ? "dropped" : "KEPT");
    MatterGrid_Release(id);
}

// Count the cells of `grid` holding `material`.
static int CountMaterial(const MatterGrid *grid, int material)
{
    int count = 0;
    for (int z = 0; z < grid->dim_z; z++)
    {
        for (int y = 0; y < grid->dim_y; y++)
        {
            for (int x = 0; x < grid->dim_x; x++)
            {
                count += (MatterGrid_MaterialAt(grid, x, y, z) == material) ? 1 : 0;
            }
        }
    }
    return count;
}

// Break a 32^3 cube with a 16^3 core of material 2 at its middle, struck in the middle of its +x side with a reach of
// 12 cells in the shell (material 1). With a core 100 times harder, the core's reach is a fifth of that (100^(1/3) is
// about 4.6), so it holds while the shell around the hit goes; with one material the same hit cuts into the core.
// Returns the core cells removed.
static int CoreCellsRemoved(float core_hardness, int *out_shell_removed)
{
    const BenchCase cube = {"core cube", 32, 32, 32};
    const MatterGridId id = MakeSolid(&cube);
    MatterGrid *grid = MatterGrid_Get(id);
    if (!grid)
    {
        return -1;
    }
    for (int z = 8; z < 24; z++)
    {
        for (int y = 8; y < 24; y++)
        {
            for (int x = 8; x < 24; x++)
            {
                MatterGrid_SetMaterial(grid, x, y, z, 2);
            }
        }
    }
    Substance shell = Substance_Default();
    shell.brittleness = 0.0f; // Smooth edges and no loose cells, so the counts are exact
    shell.cohesion = 1.0f;
    Substance core = shell;
    core.hardness = core_hardness;
    MatterPalette palette = MatterPalette_Single(shell);
    palette.entries[1] = core;
    palette.count = 2;
    const int core_before = CountMaterial(grid, 2), shell_before = CountMaterial(grid, 1);
    const float s = grid->cell_size;
    BenchSink counted = {0};
    const MatterBreakSink sink = {.context = &counted, .spawn = BenchSpawn, .particle = BenchParticle};
    EntityId debris[1];
    int debris_count = 0;
    MatterBreak_Apply(grid, &palette, (Vector3d){32.0f * s, 16.0f * s, 16.0f * s}, 12.0f * s, 0.0f, 0u, 0.0f, 0, &sink,
                      debris, &debris_count);
    const int core_removed = core_before - CountMaterial(grid, 2);
    *out_shell_removed = shell_before - CountMaterial(grid, 1);
    // A picture of the middle slice (z = 16) after the break, for checking by eye: a binary PPM image, one pixel per
    // cell, y up (empty dark, shell sand, core steel blue).
    char path[64];
    snprintf(path, sizeof path, "bench_core_slice_%s.ppm", (core_hardness > Substance_Default().hardness) ? "hard" : "same");
    FILE *file = fopen(path, "wb");
    if (file)
    {
        static const unsigned char colours[3][3] = {{24, 22, 20}, {214, 186, 130}, {90, 130, 190}};
        fprintf(file, "P6 %d %d 255\n", grid->dim_x, grid->dim_y);
        for (int y = grid->dim_y - 1; y >= 0; y--)
        {
            for (int x = 0; x < grid->dim_x; x++)
            {
                const int material = MatterGrid_MaterialAt(grid, x, y, 16);
                fwrite(colours[(material <= 2) ? material : 1], 1, 3, file);
            }
        }
        fclose(file);
    }
    MatterGrid_Release(id);
    return core_removed;
}

// Correctness checks of the materials: a hard core holds out inside a soft shell, and the mass properties follow the
// densities (a 4 x 1 x 1 row, two cells of density 1 then two of density 3, has its centre of mass 2.5 cells along).
// Logs ok or FAILED.
static void CheckMaterials(void)
{
    int shell_hard = 0, shell_same = 0;
    const int core_hard = CoreCellsRemoved(100.0f * Substance_Default().hardness, &shell_hard);
    const int core_same = CoreCellsRemoved(Substance_Default().hardness, &shell_same);
    const bool core_ok = core_hard == 0 && core_same > 0 && shell_hard > 0;
    BenchPrint("MATTER BENCH: hard core check: %s (hard core: %d shell, %d core cells removed; same hardness: %d shell, "
               "%d core)\n",
               core_ok ? "ok" : "FAILED", shell_hard, core_hard, shell_same, core_same);
    const BenchCase row = {"density row", 4, 1, 1};
    const MatterGridId id = MakeSolid(&row);
    MatterGrid *grid = MatterGrid_Get(id);
    MatterMass mass = {0};
    bool mass_ok = false;
    if (grid)
    {
        MatterGrid_SetMaterial(grid, 2, 0, 0, 2);
        MatterGrid_SetMaterial(grid, 3, 0, 0, 2);
        Substance light = Substance_Default(), heavy = Substance_Default();
        light.density = 1.0f;
        heavy.density = 3.0f;
        MatterPalette palette = MatterPalette_Single(light);
        palette.entries[1] = heavy;
        palette.count = 2;
        const float s = grid->cell_size;
        mass_ok = Matter_MassProperties(grid, &palette, &mass) && fabsf(mass.centre.x - 2.5f * s) < 1e-5f &&
                  fabsf(mass.mass - 8.0f * s * s * s) < 1e-7f;
        MatterGrid_Release(id);
    }
    BenchPrint("MATTER BENCH: density check: %s (centre of mass %.4f, expected %.4f)\n", mass_ok ? "ok" : "FAILED",
               mass.centre.x, 0.25f);
    // The surface a contact finds: a 20 x 4 x 4 bar whose right half is material 2 (grip 0.1, bounce 2). A point on top
    // over each half finds that half's substance (the lookup contacts use: MatterBreak_StruckSubstance).
    const BenchCase bar = {"surface bar", 20, 4, 4};
    const MatterGridId bar_id = MakeSolid(&bar);
    MatterGrid *bar_grid = MatterGrid_Get(bar_id);
    bool surface_ok = false;
    float left_grip = 0.0f, right_grip = 0.0f, right_bounce = 0.0f;
    if (bar_grid)
    {
        for (int z = 0; z < 4; z++)
        {
            for (int y = 0; y < 4; y++)
            {
                for (int x = 10; x < 20; x++)
                {
                    MatterGrid_SetMaterial(bar_grid, x, y, z, 2);
                }
            }
        }
        Substance ice = Substance_Default();
        ice.grip = 0.1f;
        ice.bounce = 2.0f;
        MatterPalette palette = MatterPalette_Single(Substance_Default());
        palette.entries[1] = ice;
        palette.count = 2;
        const float s = bar_grid->cell_size;
        left_grip = MatterBreak_StruckSubstance(bar_grid, &palette, (Vector3d){3.0f * s, 2.0f * s, 4.0f * s})->grip;
        const Substance *right = MatterBreak_StruckSubstance(bar_grid, &palette, (Vector3d){16.0f * s, 2.0f * s, 4.0f * s});
        right_grip = right->grip;
        right_bounce = right->bounce;
        surface_ok = left_grip == 1.0f && right_grip == 0.1f && right_bounce == 2.0f;
        MatterGrid_Release(bar_id);
    }
    BenchPrint("MATTER BENCH: surface check: %s (grip %.2f on the left half, %.2f and bounce %.2f on the right)\n",
               surface_ok ? "ok" : "FAILED", left_grip, right_grip, right_bounce);
}

// Break a solid grid of the case `count` times, `radius_cells` cells at `severity` each, with the sink refusing new
// objects (their cells become particles). The hits spread over the grid by the golden ratio (so they rarely land on
// one another): a one-deep grid is hit inside its area (holes), a solid one on its top and +x faces in turn (craters).
static void BreakRepeatedly(MatterGrid *grid, const MatterPalette *palette, int count, float radius_cells, float severity)
{
    const float size = grid->cell_size;
    const Vector3d extent = {(float)grid->dim_x * size, (float)grid->dim_y * size, (float)grid->dim_z * size};
    for (int k = 0; k < count; k++)
    {
        // Fractions 0.15 .. 0.85 of the way across, from the fractional parts of k times 0.618 and 0.382.
        const float a = 0.15f + (0.7f * fmodf(0.618034f * (float)(k + 1), 1.0f));
        const float b = 0.15f + (0.7f * fmodf(0.381966f * (float)(k + 1), 1.0f));
        Vector3d centre;
        if (grid->dim_z == 1)
        {
            centre = (Vector3d){a * extent.x, b * extent.y, size * 0.5f};
        }
        else
        {
            centre = (k % 2 == 0) ? (Vector3d){a * extent.x, b * extent.y, extent.z}  // Top face
                                  : (Vector3d){extent.x, a * extent.y, b * extent.z}; // +x face
        }
        BenchSink counted = {0};
        const MatterBreakSink sink = {.context = &counted, .spawn = BenchSpawn, .particle = BenchParticle};
        EntityId debris[1];
        int debris_count = 0;
        MatterBreak_Apply(grid, palette, centre, radius_cells * size, severity, (unsigned int)k, 2.0f, 0, &sink, debris,
                          &debris_count);
    }
}

// A matter object's collider work after a change, as the game does it: its hull piece (a 3D grid's MatterGrid_HullPiece,
// written to *out_piece when given; a one-deep grid's 2D hull, MatterBody2d_HullCollider), then the collision boxes of
// every chunk brought up to date (only the dirty ones are rebuilt; all of them the first time). Returns the number of
// collision boxes over all chunks, or 0 when the hull cannot be made.
static int CellCollider(MatterGrid *grid, Body3dPiece *out_piece)
{
    static Collider2d hull2d; // Large: kept off the stack
    Body3dPiece hull3d;
    const bool hull = (grid->dim_z == 1) ? MatterBody2d_HullCollider(grid, &hull2d)
                                         : MatterGrid_HullPiece(grid, out_piece ? out_piece : &hull3d);
    if (!hull)
    {
        return 0;
    }
    int boxes = 0;
    for (int c = 0; c < MatterGrid_ChunkCount(grid); c++)
    {
        int count = 0;
        MatterGrid_ChunkBoxes(grid, c, &count);
        boxes += count;
    }
    return boxes;
}

// The stages of one break of a body and its rebuild, as the game runs them (world/matter_body3d.c, matter_body2d.c), in ms.
typedef enum BreakStage
{
    STAGE_BREAK,    // MatterBreak_Apply: the hit, the loose cells, the split check (and any split)
    STAGE_TRIM,     // MatterGrid_Trim
    STAGE_COLLIDER, // CellCollider: the hull and the changed chunks' collision boxes
    STAGE_MASS,     // Matter_MassProperties
    STAGE_BODY,     // 3D only: Body3d_MakeInPlace from the pieces and the cells' mass
    STAGE_QUADS,    // MatterGrid_UpdateQuads (the drawing's remesh of the changed chunks)
    STAGE_COUNT
} BreakStage;

// Time `breaks` breaks in a row of one solid grid of the case (each `radius_cells` cells at `severity`, spread as in
// BreakRepeatedly but from the grid's current origin, since trimming moves it), each followed by the rebuild's stages.
// New objects are refused (their cells become particles), so the debris bodies' own rebuilds are not counted. Logs the
// mean of each stage over the breaks, and the mean and slowest whole break.
static void TimeBreakPath(const BenchCase *bench, const char *label, int breaks, float radius_cells, float severity)
{
    const MatterPalette palette = MatterPalette_Single(Substance_Default());
    const MatterGridId id = MakeSolid(bench);
    MatterGrid *grid = MatterGrid_Get(id);
    if (!grid)
    {
        BenchPrint("MATTER BENCH: %s break path: no memory\n", bench->name);
        return;
    }
    MatterGrid_UpdateQuads(grid); // Drawn once before, so each remesh is only of the changed chunks
    double stage[STAGE_COUNT] = {0.0};
    double slowest = 0.0;
    int pieces = 0;
    for (int k = 0; k < breaks && grid->solid_count > 0; k++)
    {
        double took[STAGE_COUNT] = {0.0};
        const float size = grid->cell_size;
        const Vector3d o = grid->origin;
        const Vector3d extent = {(float)grid->dim_x * size, (float)grid->dim_y * size, (float)grid->dim_z * size};
        const float a = 0.15f + (0.7f * fmodf(0.618034f * (float)(k + 1), 1.0f));
        const float b = 0.15f + (0.7f * fmodf(0.381966f * (float)(k + 1), 1.0f));
        const Vector3d centre = (grid->dim_z == 1)  ? (Vector3d){o.x + (a * extent.x), o.y + (b * extent.y), o.z + (size * 0.5f)}
                                : (k % 2 == 0) ? (Vector3d){o.x + (a * extent.x), o.y + (b * extent.y), o.z + extent.z}
                                               : (Vector3d){o.x + extent.x, o.y + (a * extent.y), o.z + (b * extent.z)};
        BenchSink counted = {0};
        const MatterBreakSink sink = {.context = &counted, .spawn = BenchSpawn, .particle = BenchParticle};
        EntityId debris[1];
        int debris_count = 0;
        double start = GetTime();
        MatterBreak_Apply(grid, &palette, centre, radius_cells * size, severity, (unsigned int)k, 2.0f, 0, &sink, debris,
                          &debris_count);
        took[STAGE_BREAK] = GetTime() - start;
        if (grid->solid_count <= 0)
        {
            break;
        }
        start = GetTime();
        MatterGrid_Trim(grid);
        took[STAGE_TRIM] = GetTime() - start;
        MatterMass cells = {0};
        start = GetTime();
        Matter_MassProperties(grid, &palette, &cells);
        took[STAGE_MASS] = GetTime() - start;
        if (grid->dim_z == 1)
        {
            start = GetTime();
            pieces = CellCollider(grid, NULL); // The collision boxes, counted as the pieces
            took[STAGE_COLLIDER] = GetTime() - start;
        }
        else
        {
            Body3dParams params = {0};
            params.orientation = IDENTITY_QUATERNION;
            start = GetTime();
            pieces = CellCollider(grid, &params.pieces[0]); // The collision boxes, counted as the pieces
            params.piece_count = (pieces > 0) ? 1 : 0;
            took[STAGE_COLLIDER] = GetTime() - start;
            params.mass = cells.mass;
            params.has_mass_properties = true;
            params.mass_centre = cells.centre;
            params.mass_inertia = cells.inertia;
            params.restitution = 0.1f;
            params.friction = 0.6f;
            Body3d made;
            start = GetTime();
            Body3d_MakeInPlace(&params, &made);
            took[STAGE_BODY] = GetTime() - start;
        }
        start = GetTime();
        MatterGrid_UpdateQuads(grid);
        took[STAGE_QUADS] = GetTime() - start;
        double total = 0.0;
        for (int s = 0; s < STAGE_COUNT; s++)
        {
            stage[s] += took[s];
            total += took[s];
        }
        slowest = (total > slowest) ? total : slowest;
    }
    double whole = 0.0;
    for (int s = 0; s < STAGE_COUNT; s++)
    {
        stage[s] = (stage[s] * 1000.0) / breaks;
        whole += stage[s];
    }
    BenchPrint("MATTER BENCH: %-14s %-8s break %.2f, trim %.2f, collider %.2f, mass %.2f, body %.2f, "
               "quads %.2f = %.2f ms a break (slowest %.2f; %d pieces at the end)\n",
               bench->name, label, stage[STAGE_BREAK], stage[STAGE_TRIM], stage[STAGE_COLLIDER], stage[STAGE_MASS],
               stage[STAGE_BODY], stage[STAGE_QUADS], whole, slowest * 1000.0, pieces);
    MatterGrid_Release(id);
}

// Time the collider of a solid grid of the case after BreakRepeatedly (CellCollider: the hull and every chunk's
// collision boxes, built once, as the first contact after a load would). Logs the time, the collision box count and the
// cells left.
static void TimeBrokenCollider(const BenchCase *bench, const char *label, int count, float radius_cells, float severity)
{
    const MatterPalette palette = MatterPalette_Single(Substance_Default());
    const MatterGridId id = MakeSolid(bench);
    MatterGrid *grid = MatterGrid_Get(id);
    if (!grid)
    {
        BenchPrint("MATTER BENCH: %s collider %s: no memory\n", bench->name, label);
        return;
    }
    BreakRepeatedly(grid, &palette, count, radius_cells, severity);
    // The collision boxes are cached once built, so they are timed once.
    const double start = GetTime();
    const int boxes = CellCollider(grid, NULL);
    const double took = GetTime() - start;
    char line[64];
    snprintf(line, sizeof line, "collider %s", label);
    BenchPrint("MATTER BENCH: %-14s %-22s %9.3f ms  (%d cell boxes, %d cells left)\n", bench->name, line, took * 1000.0,
               boxes, grid->solid_count);
    MatterGrid_Release(id);
}
// A headless 3D world for the physics checks: a zeroed World3d (no space: the bodies leave the WALL role
// out of their mask, so only the floor and each other are collided), gravity 9.8 down, a floor of friction 0.6. False
// when memory runs out.
static bool MakeHostWorld(World3d *host)
{
    MemorySet(host, 0, sizeof *host);
    host->base.height_gravity = 9.8f;
    host->base.grid_space.object.friction = 0.6f; // The floor's friction and restitution
    host->base.grid_space.object.restitution = 0.1f;
    return World3d_InitEngine(host);
}

// The settings every body of the physics checks shares: restitution 0.1, friction 0.6, the default flags without the
// WALL role in the mask (the host world has no walls).
static void SetCheckContactSettings(Body3dParams *params)
{
    params->restitution = 0.1f;
    params->friction = 0.6f;
    params->has_flags = true;
    params->flags = Body3d_DefaultFlags();
    params->flags.collision_role_mask &= ~ENTITY_ROLE_WALL;
}

// Add the cells `grid_id` to the host's 3D world as a matter body, as MatterBody3d_Rebuild makes one: its piece from the
// cells, the cells' mass properties (a `mass` of 0 makes it static), placed in place so the grid's frame starts at `at`
// turned by `orientation` (its origin then moved by the centre shift), with a new id carrying the cells as its matter
// component, so the world collides it by its cells. The grid stays the caller's to release. False when it cannot be made.
static bool AddMatterBody(World3d *host, MatterGridId grid_id, Vector3d at, Quaternion3d orientation, float mass)
{
    MatterGrid *grid = MatterGrid_Get(grid_id);
    if (!grid)
    {
        return false;
    }
    const MatterPalette palette = MatterPalette_Single(Substance_Default());
    Body3dParams params = {0};
    params.position = at;
    params.orientation = orientation;
    params.piece_count = MatterGrid_HullPiece(grid, &params.pieces[0]) ? 1 : 0;
    params.mass = mass;
    MatterMass cells;
    if (mass > 0.0f && Matter_MassProperties(grid, &palette, &cells))
    {
        params.mass = cells.mass;
        params.has_mass_properties = true;
        params.mass_centre = cells.centre;
        params.mass_inertia = cells.inertia;
    }
    SetCheckContactSettings(&params);
    Body3d made;
    if (params.piece_count == 0 || !Body3d_MakeInPlace(&params, &made))
    {
        return false;
    }
    grid->origin = VectorDiff_3d(grid->origin, Body3d_CentreShift(&params, &made));
    const EntityId id = EntityRegistry_AllocateId();
    const MatterComponent component = {.grid = grid_id, .palette = palette, .break_count = 0u};
    if (id == INVALID_ENTITY_ID || !EntityRegistry_AttachMatter(id, &component))
    {
        EntityRegistry_ReleaseId(id);
        return false;
    }
    made.id = id;
    return World3d_AddBody(host, &made) >= 0;
}

// Add a dynamic body of one piece (a sphere of radius size.x, or a box of half extents `size`) of mass 1 at `at`.
static void AddPlainBody(World3d *host, Body3dShape shape, Vector3d size, Vector3d at)
{
    Body3dParams params = {0};
    params.shape = shape;
    params.half_extents = size;
    params.position = at;
    params.orientation = IDENTITY_QUATERNION;
    params.mass = 1.0f;
    SetCheckContactSettings(&params);
    Body3d made;
    if (Body3d_Make(&params, &made))
    {
        World3d_AddBody(host, &made);
    }
}

// A 30 x 20 x 2 slab of 0.1 cells with two square holes 6 cells wide (cells 3 .. 8 and 21 .. 26 along x, 7 .. 12 along y).
static bool FillHoledSlab(int x, int y)
{
    const bool in_y = y >= 7 && y <= 12;
    return !(in_y && ((x >= 3 && x <= 8) || (x >= 21 && x <= 26)));
}

// Correctness check of collision by cells: a static matter slab with two holes, 1 unit up, and four bodies dropped on it
// for 3 seconds. A ball and a box over the holes fall through to the floor (z under 0.5); a ball and a box over the
// solid part rest on its top (z 1.2 plus their half height). With the slab colliding by its hull, the first two would
// rest on it too. Logs ok or FAILED with the four heights.
static void CheckCellCollision(void)
{
    static World3d host;
    const MatterGridId slab_id = MatterGrid_Create(30, 20, 2, 0.1f, (Vector3d){0.0f, 0.0f, 0.0f});
    MatterGrid *slab = MatterGrid_Get(slab_id);
    if (!slab || !MakeHostWorld(&host))
    {
        BenchPrint("MATTER BENCH: cell collision check: no memory\n");
        MatterGrid_Release(slab_id);
        return;
    }
    for (int z = 0; z < 2; z++)
    {
        for (int y = 0; y < 20; y++)
        {
            for (int x = 0; x < 30; x++)
            {
                MatterGrid_Set(slab, x, y, z, FillHoledSlab(x, y));
            }
        }
    }
    // The slab's frame starts at (9, 9, 1): hole centres at x 9.6 and 11.4, y 10; solid at x 10.55, y 9.45 .. 10.
    const bool slab_added = AddMatterBody(&host, slab_id, (Vector3d){9.0f, 9.0f, 1.0f}, IDENTITY_QUATERNION, 0.0f);
    AddPlainBody(&host, BODY3D_SHAPE_SPHERE, (Vector3d){0.15f, 0.15f, 0.15f}, (Vector3d){9.6f, 10.0f, 2.0f});
    AddPlainBody(&host, BODY3D_SHAPE_BOX, (Vector3d){0.12f, 0.12f, 0.12f}, (Vector3d){11.4f, 10.0f, 2.0f});
    AddPlainBody(&host, BODY3D_SHAPE_SPHERE, (Vector3d){0.15f, 0.15f, 0.15f}, (Vector3d){10.55f, 10.0f, 2.0f});
    AddPlainBody(&host, BODY3D_SHAPE_BOX, (Vector3d){0.12f, 0.12f, 0.12f}, (Vector3d){10.55f, 9.4f, 2.0f});
    for (int s = 0; s < 180; s++)
    {
        World3d_Update(&host, WORLD3D_FIXED_STEP);
    }
    const Body3d *bodies = (const Body3d *)host.bodies.items;
    const bool all = slab_added && host.bodies.count == 5;
    const float z[4] = {all ? bodies[1].position.z : -1.0f, all ? bodies[2].position.z : -1.0f,
                        all ? bodies[3].position.z : -1.0f, all ? bodies[4].position.z : -1.0f};
    const bool ok = all && z[0] < 0.5f && z[1] < 0.5f && fabsf(z[2] - 1.35f) < 0.05f && fabsf(z[3] - 1.32f) < 0.05f;
    BenchPrint("MATTER BENCH: cell collision check: %s (through the holes: ball %.2f, box %.2f; on the slab: ball %.2f, "
               "box %.2f)\n",
               ok ? "ok" : "FAILED", z[0], z[1], z[2], z[3]);
    // Ray casts by cells (picking): straight down from z 5, one through the first hole's centre (it must miss the
    // slab) and one over the solid part (it must meet the slab's top, z 1.2, at t 3.8).
    float t_solid = -1.0f;
    const Vector3d down = {0.0f, 0.0f, -1.0f};
    const bool hole_clear = all && World3d_RayCastPieces(&bodies[0], (Ray3d){{9.6f, 10.0f, 5.0f}, down}, NULL) < 0;
    const bool solid_hit = all && World3d_RayCastPieces(&bodies[0], (Ray3d){{10.55f, 9.7f, 5.0f}, down}, &t_solid) >= 0;
    const bool rays_ok = hole_clear && solid_hit && fabsf(t_solid - 3.8f) < 0.01f;
    BenchPrint("MATTER BENCH: cell ray check: %s (through the hole: %s; on the slab: t %.3f)\n", rays_ok ? "ok" : "FAILED",
               hole_clear ? "clear" : "hit", t_solid);
    World3d_Destroy(&host);
    MatterGrid_Release(slab_id);
}

// Correctness check of matter against matter (sampled surface cells): the slab with two holes of CheckCellCollision, and
// two small matter cubes (3 x 3 x 3 cells of 0.1) dropped on it for 3 seconds: the one over a hole falls through to the
// floor (z under 0.5), the one over the solid part rests on its top (z 1.2 plus its half size, 1.35). Logs ok or FAILED.
static void CheckMatterOnMatter(void)
{
    static World3d host;
    const MatterGridId slab_id = MatterGrid_Create(30, 20, 2, 0.1f, (Vector3d){0.0f, 0.0f, 0.0f});
    MatterGrid *slab = MatterGrid_Get(slab_id);
    MatterGridId cube_ids[2] = {MATTER_NO_GRID, MATTER_NO_GRID};
    for (int k = 0; k < 2; k++)
    {
        cube_ids[k] = MatterGrid_Create(3, 3, 3, 0.1f, (Vector3d){-0.15f, -0.15f, -0.15f});
        MatterGrid *cube = MatterGrid_Get(cube_ids[k]);
        for (int z = 0; cube && z < 3; z++)
        {
            for (int y = 0; y < 3; y++)
            {
                for (int x = 0; x < 3; x++)
                {
                    MatterGrid_Set(cube, x, y, z, true);
                }
            }
        }
    }
    if (!slab || !MatterGrid_Get(cube_ids[0]) || !MatterGrid_Get(cube_ids[1]) || !MakeHostWorld(&host))
    {
        BenchPrint("MATTER BENCH: matter on matter check: no memory\n");
        MatterGrid_Release(slab_id);
        MatterGrid_Release(cube_ids[0]);
        MatterGrid_Release(cube_ids[1]);
        return;
    }
    for (int z = 0; z < 2; z++)
    {
        for (int y = 0; y < 20; y++)
        {
            for (int x = 0; x < 30; x++)
            {
                MatterGrid_Set(slab, x, y, z, FillHoledSlab(x, y));
            }
        }
    }
    const bool added = AddMatterBody(&host, slab_id, (Vector3d){9.0f, 9.0f, 1.0f}, IDENTITY_QUATERNION, 0.0f) &&
                       AddMatterBody(&host, cube_ids[0], (Vector3d){9.6f, 10.0f, 2.0f}, IDENTITY_QUATERNION, 1.0f) &&
                       AddMatterBody(&host, cube_ids[1], (Vector3d){10.55f, 9.7f, 2.0f}, IDENTITY_QUATERNION, 1.0f);
    for (int s = 0; s < 180; s++)
    {
        World3d_Update(&host, WORLD3D_FIXED_STEP);
    }
    const Body3d *bodies = (const Body3d *)host.bodies.items;
    const bool all = added && host.bodies.count == 3;
    const float through = all ? bodies[1].position.z : -1.0f;
    const float resting = all ? bodies[2].position.z : -1.0f;
    const bool ok = all && through < 0.5f && fabsf(resting - 1.35f) < 0.05f;
    BenchPrint("MATTER BENCH: matter on matter check: %s (through the hole: cube %.2f; on the slab: cube %.2f)\n",
               ok ? "ok" : "FAILED", through, resting);
    World3d_Destroy(&host);
    MatterGrid_Release(slab_id);
    MatterGrid_Release(cube_ids[0]);
    MatterGrid_Release(cube_ids[1]);
}

// Correctness check of a leaking container (FluidSystem): a hollow matter cube (10 cells of 0.1 a side, walls one cell
// thick, so its interior is 0.8 m a side) on the floor holding water at 2000 kPa, and a 1 t box 0.5 m beside its +x
// wall. While sealed, nothing leaks. One wall cell near the bottom is then removed and the body remade as a break does:
// over 0.5 s the water must drain through it, its jet must push the box away (+x), and its recoil must push the
// container the other way (-x); drops must fly. Logs ok or FAILED.
static void CheckLeak(void)
{
    static World3d host;
    InitFluidCatalogue(); // Safe when the game has loaded it already
    const MatterGridId tank_id = MatterGrid_Create(10, 10, 10, 0.1f, (Vector3d){0.0f, 0.0f, 0.0f});
    MatterGrid *tank = MatterGrid_Get(tank_id);
    if (!tank || !MakeHostWorld(&host))
    {
        BenchPrint("MATTER BENCH: leak check: no memory\n");
        MatterGrid_Release(tank_id);
        return;
    }
    for (int z = 0; z < 10; z++)
    {
        for (int y = 0; y < 10; y++)
        {
            for (int x = 0; x < 10; x++)
            {
                MatterGrid_Set(tank, x, y, z, x == 0 || y == 0 || z == 0 || x == 9 || y == 9 || z == 9);
            }
        }
    }
    const bool added = AddMatterBody(&host, tank_id, (Vector3d){5.0f, 5.0f, 0.0f}, IDENTITY_QUATERNION, 1.0f);
    AddPlainBody(&host, BODY3D_SHAPE_BOX, (Vector3d){0.2f, 0.2f, 0.2f}, (Vector3d){6.7f, 5.5f, 0.2f});
    Body3d *bodies = World3d_Bodies(&host);
    FluidComponentParams params = FluidComponent_DefaultParams();
    FluidCatalogue_IndexFromName("water", &params.fluid_type);
    params.capacity = 0.512f;
    params.liquid_volume = 0.4f;
    FluidComponent water;
    bool ok = added && World3d_BodyCount(&host) == 2 && FluidComponent_Initialise(&water, &params);
    water.gas_amount = FluidComponent_GasForPressure(&water, 2000.0f);
    ok = ok && EntityRegistry_AttachFluid(bodies[0].id, &water);
    FluidComponent *fluid = ok ? EntityRegistry_GetFluid(bodies[0].id) : NULL;
    // Settle for a moment sealed: the interior is found, and nothing leaks.
    for (int s = 0; fluid && s < 10; s++)
    {
        FluidSystem_UpdateWorld3d(&host, WORLD3D_FIXED_STEP);
        World3d_Update(&host, WORLD3D_FIXED_STEP);
    }
    const bool sealed = fluid && fluid->liquid_volume == 0.4f;
    const float tank_x = bodies[0].position.x, box_x = bodies[1].position.x;
    // The hole: the +x wall's cell at y 5, z 1 (its centre 0.15 m up), and the body remade from its cells.
    ok = ok && MatterGrid_Set(tank, 9, 5, 1, false) && MatterBody3d_Rebuild(&bodies[0]);
    for (int s = 0; ok && s < 30; s++)
    {
        FluidSystem_UpdateWorld3d(&host, WORLD3D_FIXED_STEP);
        World3d_Update(&host, WORLD3D_FIXED_STEP);
    }
    const MatterDebrisStore *store = host.matter;
    const float drained = fluid ? 0.4f - fluid->liquid_volume : 0.0f;
    const float tank_moved = bodies[0].position.x - tank_x, box_moved = bodies[1].position.x - box_x;
    ok = ok && sealed && drained > 0.01f && box_moved > 0.05f && tank_moved < -0.001f && store &&
         store->particle_count > 0;
    BenchPrint("MATTER BENCH: leak check: %s (sealed %s; drained %.3f m3, %.0f kPa left; box moved %.2f, tank %.3f; "
               "%d drops)\n",
               ok ? "ok" : "FAILED", sealed ? "yes" : "no", drained, fluid ? FluidComponent_Pressure(fluid) : 0.0f,
               box_moved, tank_moved, store ? store->particle_count : 0);
    if (fluid)
    {
        EntityRegistry_RemoveFluid(bodies[0].id);
    }
    World3d_Destroy(&host);
    MatterGrid_Release(tank_id);
}

// Add a dynamic box of half extents `half` and `mass` at `at` with a new id (so the fluid system sees it), optionally
// with `health`. Returns its id, or INVALID_ENTITY_ID when it cannot be made.
static EntityId AddNamedBox(World3d *host, Vector3d half, Vector3d at, float mass, const HealthComponent *health)
{
    Body3dParams params = {.shape = BODY3D_SHAPE_BOX, .half_extents = half, .position = at,
                           .orientation = IDENTITY_QUATERNION, .mass = mass};
    SetCheckContactSettings(&params);
    Body3d made;
    const EntityId id = EntityRegistry_AllocateId();
    if (id == INVALID_ENTITY_ID || !Body3d_Make(&params, &made) || (health && !EntityRegistry_AttachHealth(id, health)))
    {
        EntityRegistry_ReleaseId(id);
        return INVALID_ENTITY_ID;
    }
    made.id = id;
    return (World3d_AddBody(host, &made) >= 0) ? id : INVALID_ENTITY_ID;
}

// Correctness check of bodies in spilt liquid (FluidSystem, world/fluid_spill.h): a 6 x 6 world whose floor layer is
// filled 0.8 deep with water, and three boxes dropped in for 15 s. A light 0.8 m cube (0.1 t, a fifth of water's
// density) floats with its top out (centre near 1.04); a heavy one (2 t) sinks to the floor (centre 0.4); a small heavy
// box with health (100) stays under: its breath runs out after FLUID_BREATH_SECONDS and it drowns (health lost, none
// before then). Logs ok or FAILED.
static void CheckBuoyancy(void)
{
    static World3d host;
    static Cell cells[36];
    InitFluidCatalogue();
    if (!MakeHostWorld(&host))
    {
        BenchPrint("MATTER BENCH: buoyancy check: no memory\n");
        return;
    }
    for (int i = 0; i < 36; i++)
    {
        cells[i] = (Cell){.flags = CELL_FLAG_PRESENT};
    }
    Space2d *space = &host.base.grid_space.space;
    space->columns = 6;
    space->rows = 6;
    space->cells.items = cells;
    space->cells.elem_bytes = sizeof(Cell);
    space->cells.count = 36;
    World3d_SyncVolume(&host);
    int water = 0;
    FluidCatalogue_IndexFromName("water", &water);
    for (int y = 0; y < 6; y++)
    {
        for (int x = 0; x < 6; x++)
        {
            FluidSpill_Add(&host, (Vector3d){x + 0.5f, y + 0.5f, 0.5f}, water, 0.8f);
        }
    }
    const HealthComponent health = {.current_health = 100.0f, .max_health = 100.0f};
    const EntityId light = AddNamedBox(&host, (Vector3d){0.4f, 0.4f, 0.4f}, (Vector3d){1.5f, 1.5f, 1.5f}, 0.1f, NULL);
    const EntityId heavy = AddNamedBox(&host, (Vector3d){0.4f, 0.4f, 0.4f}, (Vector3d){4.5f, 1.5f, 1.5f}, 2.0f, NULL);
    const EntityId diver = AddNamedBox(&host, (Vector3d){0.2f, 0.2f, 0.2f}, (Vector3d){3.0f, 4.5f, 0.5f}, 1.0f, &health);
    float health_at_breath = -1.0f;
    for (int s = 0; s < 15 * 60; s++)
    {
        FluidSystem_UpdateWorld3d(&host, WORLD3D_FIXED_STEP);
        World3d_Update(&host, WORLD3D_FIXED_STEP);
        if (s == (int)(FLUID_BREATH_SECONDS * 60.0f) - 30) // Half a second before the breath runs out
        {
            const HealthComponent *h = EntityRegistry_GetHealth(diver);
            health_at_breath = h ? h->current_health : -1.0f;
        }
    }
    // The host world is not in the universe, so its bodies are found by id here.
    const Body3d *light_body = NULL, *heavy_body = NULL;
    for (int i = 0; i < World3d_BodyCount(&host); i++)
    {
        const Body3d *body = &World3d_Bodies(&host)[i];
        light_body = (body->id == light) ? body : light_body;
        heavy_body = (body->id == heavy) ? body : heavy_body;
    }
    const HealthComponent *left = EntityRegistry_GetHealth(diver);
    const float light_z = light_body ? light_body->position.z : -1.0f, heavy_z = heavy_body ? heavy_body->position.z : -1.0f;
    const bool ok = fabsf(light_z - 1.04f) < 0.08f && fabsf(heavy_z - 0.4f) < 0.05f && health_at_breath == 100.0f &&
                    left && left->current_health < 100.0f && FluidSystem_Breath(diver) == 0.0f;
    BenchPrint("MATTER BENCH: buoyancy check: %s (floating box %.2f, sunk box %.2f; diver health %.1f before its breath "
               "ran out, %.1f after)\n",
               ok ? "ok" : "FAILED", light_z, heavy_z, health_at_breath, left ? left->current_health : -1.0f);
    EntityRegistry_RemoveHealth(diver);
    space->cells.items = NULL; // The cells are this check's own array, not the world's to free
    space->cells.count = 0;
    World3d_Destroy(&host);
}

// Correctness check of breaking a world's volume (MatterBody3d_BreakVolume): a 6 x 6 world with a solid floor-layer
// cell at (2, 2) (a 2D solid cell), volume cells stacked on it at layers 1 .. 3, a cell at layer 3 over (3, 2) held up by
// that stack, and a far cell at (5, 5, 1). A break of radius 1.2 at the middle of layer 1 over (2, 2) must take cells,
// take the floor cell from the 2D grid too (so the next mirror keeps it gone), leave the far cell, and leave the
// overhang where it was (terrain is anchored). Logs ok or FAILED.
static void CheckVolumeBreak(void)
{
    static World3d host;
    static Cell cells[36];
    if (!MakeHostWorld(&host))
    {
        BenchPrint("MATTER BENCH: volume break check: no memory\n");
        return;
    }
    for (int i = 0; i < 36; i++)
    {
        cells[i] = (Cell){.flags = CELL_FLAG_PRESENT};
    }
    cells[(2 * 6) + 2].flags |= CELL_FLAG_SOLID;
    Space2d *space = &host.base.grid_space.space;
    space->columns = 6;
    space->rows = 6;
    space->cells.items = cells;
    space->cells.elem_bytes = sizeof(Cell);
    space->cells.count = 36;
    World3d_SyncVolume(&host);
    MatterGrid *volume = World3d_Volume(&host);
    const int material = World3d_MaterialOfTile(0);
    bool built = volume && MatterGrid_CellAt(volume, 2, 2, 0);
    for (int z = 1; built && z <= 3; z++)
    {
        built = MatterGrid_SetMaterial(volume, 2, 2, z, material);
    }
    built = built && MatterGrid_SetMaterial(volume, 3, 2, 3, material) && MatterGrid_SetMaterial(volume, 5, 5, 1, material);
    const int removed = built ? MatterBody3d_BreakVolume(&host, (Vector3d){2.5f, 2.5f, 1.5f}, 1.2f, (Vector3d){0.0f, 0.0f, 1.0f},
                                                         2.0f, 1.0f)
                              : 0;
    const bool floor_gone = !(cells[(2 * 6) + 2].flags & CELL_FLAG_SOLID);
    World3d_SyncVolume(&host); // The mirror again, after the 2D grid's change
    volume = World3d_Volume(&host);
    const bool mirrored = volume && !MatterGrid_CellAt(volume, 2, 2, 0);
    const bool far_kept = volume && MatterGrid_CellAt(volume, 5, 5, 1);
    const bool overhang_kept = volume && MatterGrid_CellAt(volume, 3, 2, 3);
    const bool ok = built && removed >= 2 && floor_gone && mirrored && far_kept && overhang_kept;
    BenchPrint("MATTER BENCH: volume break check: %s (%d cells removed; floor cell gone from the grid %s and the mirror "
               "%s; far cell %s; overhang %s)\n",
               ok ? "ok" : "FAILED", removed, floor_gone ? "yes" : "no", mirrored ? "yes" : "no",
               far_kept ? "kept" : "gone", overhang_kept ? "kept" : "gone");
    space->cells.items = NULL; // The cells are this check's own array, not the world's to free
    space->cells.count = 0;
    World3d_Destroy(&host);
}

// Correctness check of piece roles (physics/body3d.h): the hull a matter body derives is marked MATTER_HULL and stays a
// CONVEX piece, so the convex collector (World3d_CollectConvexSolids, which marks every CONVEX piece) keeps its solid
// across a break and rebuild; a plain body's piece is ordinary; pieces baked from cells are ordinary too; and a rebuild
// keeps a piece the body has of its own beside the hull. Logs ok or FAILED.
static void CheckPieceRole(void)
{
    static World3d host;
    const MatterGridId grid_id = MatterGrid_Create(6, 6, 6, 0.1f, (Vector3d){0.0f, 0.0f, 0.0f});
    MatterGrid *grid = MatterGrid_Get(grid_id);
    if (!grid || !MakeHostWorld(&host))
    {
        BenchPrint("MATTER BENCH: piece role check: no memory\n");
        MatterGrid_Release(grid_id);
        return;
    }
    for (int i = 0; i < 6 * 6 * 6; i++)
    {
        MatterGrid_Set(grid, i % 6, (i / 6) % 6, i / 36, true);
    }
    const bool added = AddMatterBody(&host, grid_id, (Vector3d){5.0f, 5.0f, 2.0f}, IDENTITY_QUATERNION, 1.0f);
    AddPlainBody(&host, BODY3D_SHAPE_BOX, (Vector3d){0.1f, 0.1f, 0.1f}, (Vector3d){7.0f, 5.0f, 2.0f});
    Body3d *bodies = (Body3d *)host.bodies.items;
    const bool two = added && host.bodies.count == 2;
    const bool derived = two && bodies[0].piece_count == 1 && bodies[0].pieces[0].shape == BODY3D_SHAPE_CONVEX &&
                         bodies[0].pieces[0].role == PIECE_ROLE_MATTER_HULL;
    const bool plain = two && bodies[1].pieces[0].role == PIECE_ROLE_ORDINARY;
    // A break (a corner cell gone) and a rebuild: the hull is derived again and is still the marked convex piece.
    MatterGrid_Set(grid, 0, 0, 0, false);
    const bool rebuilt = two && MatterBody3d_Rebuild(&bodies[0]);
    const bool kept = rebuilt && bodies[0].pieces[0].shape == BODY3D_SHAPE_CONVEX &&
                      bodies[0].pieces[0].role == PIECE_ROLE_MATTER_HULL;
    // The collector marks every CONVEX piece of every body, then frees the rest: the hull must still be there.
    bool survives = false;
    if (kept)
    {
        Body3dConvex_BeginCollect();
        for (int i = 0; i < host.bodies.count; i++)
        {
            for (int p = 0; p < bodies[i].piece_count; p++)
            {
                if (bodies[i].pieces[p].shape == BODY3D_SHAPE_CONVEX)
                {
                    Body3dConvex_Mark(bodies[i].pieces[p].convex);
                }
            }
        }
        Body3dConvex_EndCollect();
        survives = Body3dConvex_Get(bodies[0].pieces[0].convex) != NULL;
    }
    // A body's own piece beside the hull: the rebuilds below must keep it (a box 0.5 along x, half size 0.1), whether
    // the hull is made again (a layer of cells goes, so it shrinks) or kept (nothing changed).
    Body3dParams with_box = Body3d_ParamsOf(&bodies[0]);
    with_box.pieces[1] = (Body3dPiece){.shape = BODY3D_SHAPE_BOX, .half_extents = {0.1f, 0.1f, 0.1f},
                                       .offset = {0.5f, 0.0f, 0.0f}, .orientation = IDENTITY_QUATERNION};
    with_box.piece_count = 2;
    Body3d composite;
    const bool built = kept && Body3d_MakeInPlace(&with_box, &composite);
    if (built)
    {
        composite.id = bodies[0].id;
        bodies[0] = composite;
    }
    bool composite_ok = built && MatterBody3d_Rebuild(&bodies[0]); // Nothing changed: the hull is kept
    for (int pass = 0; composite_ok && pass < 2; pass++)
    {
        if (pass == 1)
        {
            for (int i = 0; i < 6 * 6 * 6; i++)
            {
                MatterGrid_Set(grid, i % 6, (i / 6) % 6, i / 36, (i % 6) < 5); // The layer at x = 5 goes
            }
            composite_ok = MatterBody3d_Rebuild(&bodies[0]); // The hull is derived again
        }
        int hulls = 0, boxes = 0;
        for (int p = 0; composite_ok && p < bodies[0].piece_count; p++)
        {
            hulls += bodies[0].pieces[p].role == PIECE_ROLE_MATTER_HULL ? 1 : 0;
            boxes += (bodies[0].pieces[p].role == PIECE_ROLE_ORDINARY && bodies[0].pieces[p].shape == BODY3D_SHAPE_BOX &&
                      fabsf(bodies[0].pieces[p].half_extents.x - 0.1f) < 1e-4f)
                         ? 1
                         : 0;
        }
        composite_ok = composite_ok && bodies[0].piece_count == 2 && hulls == 1 && boxes == 1;
    }
    // Pieces baked from the cells belong to the body: ordinary.
    Body3dPiece baked[BODY3D_MAX_PIECES];
    const int baked_count = MatterGrid_BakePieces(grid, baked);
    bool baked_ordinary = baked_count > 0;
    for (int i = 0; i < baked_count; i++)
    {
        baked_ordinary = baked_ordinary && baked[i].role == PIECE_ROLE_ORDINARY;
    }
    const bool ok = derived && plain && kept && survives && baked_ordinary && composite_ok;
    BenchPrint("MATTER BENCH: piece role check: %s (hull marked %d; plain ordinary %d; kept by rebuild %d; survives "
               "collection %d; baked ordinary %d; own piece kept %d)\n",
               ok ? "ok" : "FAILED", derived, plain, kept, survives, baked_ordinary, composite_ok);
    World3d_Destroy(&host);
    MatterGrid_Release(grid_id);
}
// Give the matter body at index `index` of `host` a piece of its own besides its hull, and rebuild it from its cells (so
// the grid's origin and the pieces are measured from the cells' centre of mass again). False when it cannot be made.
static bool AddOwnPiece(World3d *host, int index, const Body3dPiece *piece)
{
    Body3d *body = &((Body3d *)host->bodies.items)[index];
    MatterGrid *grid = Matter_GridOf(body->id);
    if (!grid || body->piece_count >= BODY3D_MAX_PIECES)
    {
        return false;
    }
    Body3dParams params = Body3d_ParamsOf(body);
    params.pieces[params.piece_count++] = *piece;
    Body3d made;
    if (!Body3d_MakeInPlace(&params, &made))
    {
        return false;
    }
    grid->origin = VectorDiff_3d(grid->origin, Body3d_CentreShift(&params, &made));
    made.id = body->id;
    *body = made;
    return MatterBody3d_Rebuild(body);
}
// Correctness check of a body of matter cells and a piece of its own (a composite), 3 seconds of physics. A dynamic one
// whose own box hangs 0.3 below its cells must stand on the box (the cells stay 0.3 above the floor: with the floor
// tested by cells alone they would touch it). A static one with a wide box beside its cells holds a ball on the box and
// another on the cells, each resting on its top. Then a ray over the box hits it. Logs ok or FAILED.
static void CheckCompositeCollision(void)
{
    static World3d host;
    const MatterGridId stand_id = MatterGrid_Create(4, 4, 4, 0.1f, (Vector3d){0.0f, 0.0f, 0.0f});
    const MatterGridId fixed_id = MatterGrid_Create(4, 4, 4, 0.1f, (Vector3d){0.0f, 0.0f, 0.0f});
    MatterGrid *stand = MatterGrid_Get(stand_id);
    MatterGrid *fixed = MatterGrid_Get(fixed_id);
    if (!stand || !fixed || !MakeHostWorld(&host))
    {
        BenchPrint("MATTER BENCH: composite check: no memory\n");
        MatterGrid_Release(stand_id);
        MatterGrid_Release(fixed_id);
        return;
    }
    for (int i = 0; i < 64; i++)
    {
        MatterGrid_Set(stand, i % 4, (i / 4) % 4, i / 16, true);
        MatterGrid_Set(fixed, i % 4, (i / 4) % 4, i / 16, true);
    }
    // Body 0: dynamic, cells with a box 0.3 below them. Body 1: static, cells with a wide box beside them.
    const bool added = AddMatterBody(&host, stand_id, (Vector3d){5.0f, 5.0f, 1.0f}, IDENTITY_QUATERNION, 1.0f) &&
                       AddMatterBody(&host, fixed_id, (Vector3d){8.0f, 5.0f, 1.0f}, IDENTITY_QUATERNION, 0.0f);
    const Body3dPiece hanging = {.shape = BODY3D_SHAPE_BOX, .half_extents = {0.2f, 0.2f, 0.05f},
                                 .offset = {0.0f, 0.0f, -0.45f}, .orientation = IDENTITY_QUATERNION};
    const Body3dPiece wide = {.shape = BODY3D_SHAPE_BOX, .half_extents = {0.3f, 0.2f, 0.1f},
                              .offset = {0.5f, 0.0f, 0.0f}, .orientation = IDENTITY_QUATERNION};
    const bool built = added && AddOwnPiece(&host, 0, &hanging) && AddOwnPiece(&host, 1, &wide);
    // Balls above the wide box (x 8.5) and above the cells (x 8), from 2 up.
    AddPlainBody(&host, BODY3D_SHAPE_SPHERE, (Vector3d){0.1f, 0.1f, 0.1f}, (Vector3d){8.5f, 5.0f, 3.0f});
    AddPlainBody(&host, BODY3D_SHAPE_SPHERE, (Vector3d){0.1f, 0.1f, 0.1f}, (Vector3d){8.0f, 5.0f, 3.0f});
    for (int s = 0; built && s < 180; s++)
    {
        World3d_Update(&host, WORLD3D_FIXED_STEP);
    }
    const Body3d *bodies = (const Body3d *)host.bodies.items;
    bool stands = false, ball_on_box = false, ball_on_cells = false, ray_hits = false;
    float stand_gap = -1.0f, box_ball = -1.0f, cells_ball = -1.0f;
    if (built && host.bodies.count == 4)
    {
        // The dynamic body: its box (the piece that is not the hull) rests on the floor, its cells hang 0.3 above it.
        const Body3d *dyn = &bodies[0];
        const int box = (dyn->pieces[0].role == PIECE_ROLE_MATTER_HULL) ? 1 : 0;
        const float box_bottom = dyn->position.z + dyn->pieces[box].offset.z - dyn->pieces[box].half_extents.z;
        stand_gap = dyn->position.z + stand->origin.z; // The cells' lowest height
        stands = fabsf(box_bottom) < 0.03f && stand_gap > 0.25f;
        // The static body: a ball on each part rests on its top.
        const Body3d *fix = &bodies[1];
        const int wide_index = (fix->pieces[0].role == PIECE_ROLE_MATTER_HULL) ? 1 : 0;
        const float box_top = fix->position.z + fix->pieces[wide_index].offset.z + fix->pieces[wide_index].half_extents.z;
        const float cells_top = fix->position.z + fixed->origin.z + 0.4f;
        box_ball = bodies[2].position.z - 0.1f - box_top;
        cells_ball = bodies[3].position.z - 0.1f - cells_top;
        ball_on_box = fabsf(box_ball) < 0.04f;
        ball_on_cells = fabsf(cells_ball) < 0.04f;
        // A ray straight down over the wide box: it must hit the box (the piece that is not the hull).
        float t = -1.0f;
        const int hit = World3d_RayCastPieces(fix, (Ray3d){{fix->position.x + fix->pieces[wide_index].offset.x, 5.0f, 6.0f},
                                                           {0.0f, 0.0f, -1.0f}}, &t);
        ray_hits = hit == wide_index && fabsf(t - (6.0f - box_top)) < 0.02f;
    }
    const bool ok = built && stands && ball_on_box && ball_on_cells && ray_hits;
    BenchPrint("MATTER BENCH: composite check: %s (cells %.2f above the floor on their own box %d; ball on the box %.3f "
               "off, on the cells %.3f off; ray hits the box %d)\n",
               ok ? "ok" : "FAILED", stand_gap, stands, box_ball, cells_ball, ray_hits);
    World3d_Destroy(&host);
    MatterGrid_Release(stand_id);
    MatterGrid_Release(fixed_id);
}
// Correctness check of the mass of a body of matter cells and a piece of its own: a cube of 4 x 4 x 4 cells of 0.1 (density
// 1, mass 0.064) and a box of half size 0.1 (volume 0.008) 0.5 along x. The piece weighs the density of the palette
// material it names (material 1: 0.008; material 2 of density 10: 0.08), the centre of mass lies between them (the weighted
// offsets of the cells' centre and the piece sum to zero about it) and the body's inverse mass follows. Logs ok or FAILED.
static void CheckCompositeMass(void)
{
    static World3d host;
    const MatterGridId grid_id = MatterGrid_Create(4, 4, 4, 0.1f, (Vector3d){0.0f, 0.0f, 0.0f});
    MatterGrid *grid = MatterGrid_Get(grid_id);
    if (!grid || !MakeHostWorld(&host))
    {
        BenchPrint("MATTER BENCH: composite mass check: no memory\n");
        MatterGrid_Release(grid_id);
        return;
    }
    for (int i = 0; i < 64; i++)
    {
        MatterGrid_Set(grid, i % 4, (i / 4) % 4, i / 16, true);
    }
    const bool added = AddMatterBody(&host, grid_id, (Vector3d){5.0f, 5.0f, 2.0f}, IDENTITY_QUATERNION, 1.0f);
    const float cells_only = added ? ((const Body3d *)host.bodies.items)[0].mass : 0.0f;
    const Body3dPiece own = {.shape = BODY3D_SHAPE_BOX, .half_extents = {0.1f, 0.1f, 0.1f}, .offset = {0.5f, 0.0f, 0.0f},
                             .orientation = IDENTITY_QUATERNION};
    const bool built = added && AddOwnPiece(&host, 0, &own);
    Body3d *body = &((Body3d *)host.bodies.items)[0];
    MatterComponent *matter = added ? EntityRegistry_GetMatter(body->id) : NULL;
    // Material 1: the piece weighs the cells' density (1), so 0.008 more.
    const float first = built ? body->mass : 0.0f;
    bool balanced = false;
    float second = 0.0f;
    if (built && matter)
    {
        const int piece = (body->pieces[0].role == PIECE_ROLE_MATTER_HULL) ? 1 : 0;
        const Vector3d cells_centre = {grid->origin.x + 0.2f, grid->origin.y + 0.2f, grid->origin.z + 0.2f};
        const Vector3d moment = VectorSum_3d(VectorScale_3d(cells_centre, 0.064f), VectorScale_3d(body->pieces[piece].offset, 0.008f));
        balanced = fabsf(moment.x) < 1e-5f && fabsf(moment.y) < 1e-5f && fabsf(moment.z) < 1e-5f;
        // Material 2 (density 10): the piece names it, and the body is rebuilt.
        Substance dense = Substance_Default();
        dense.density = 10.0f;
        matter->palette.entries[1] = dense;
        matter->palette.looks[1] = matter->palette.looks[0];
        matter->palette.count = 2;
        body->pieces[piece].material = 2;
        second = MatterBody3d_Rebuild(body) ? body->mass : 0.0f;
    }
    const bool first_ok = built && fabsf(cells_only - 0.064f) < 1e-4f && fabsf(first - 0.072f) < 1e-4f;
    const bool second_ok = built && fabsf(second - 0.144f) < 1e-4f && fabsf(body->inv_mass * second - 1.0f) < 1e-4f;
    const bool ok = first_ok && balanced && second_ok;
    BenchPrint("MATTER BENCH: composite mass check: %s (cells %.4f, with the piece %.4f, with it dense %.4f; centre between "
               "them %d)\n",
               ok ? "ok" : "FAILED", cells_only, first, second, balanced);
    World3d_Destroy(&host);
    MatterGrid_Release(grid_id);
}
// Correctness check of what a break that takes every cell leaves of a body of matter cells and a piece of its own (a cube
// of 4 x 4 x 4 cells of 0.1 and a box of half size 0.1, 0.5 along x): with half the cells gone it is rebuilt a matter body of
// the cells left and the box (hull marked, box ordinary, their mass); with every cell gone MatterBody3d_KeepOwnPieces makes
// it an ordinary body of the box alone (no matter component, one ordinary piece, the box's mass); and a matter body with no
// piece of its own has nothing to keep (false, still matter). Logs ok or FAILED.
static void CheckCompositeBreak(void)
{
    static World3d host;
    const MatterGridId mixed_id = MatterGrid_Create(4, 4, 4, 0.1f, (Vector3d){0.0f, 0.0f, 0.0f});
    const MatterGridId pure_id = MatterGrid_Create(4, 4, 4, 0.1f, (Vector3d){0.0f, 0.0f, 0.0f});
    MatterGrid *mixed = MatterGrid_Get(mixed_id);
    MatterGrid *pure = MatterGrid_Get(pure_id);
    if (!mixed || !pure || !MakeHostWorld(&host))
    {
        BenchPrint("MATTER BENCH: composite break check: no memory\n");
        MatterGrid_Release(mixed_id);
        MatterGrid_Release(pure_id);
        return;
    }
    for (int i = 0; i < 64; i++)
    {
        MatterGrid_Set(mixed, i % 4, (i / 4) % 4, i / 16, true);
        MatterGrid_Set(pure, i % 4, (i / 4) % 4, i / 16, true);
    }
    const Body3dPiece own = {.shape = BODY3D_SHAPE_BOX, .half_extents = {0.1f, 0.1f, 0.1f}, .offset = {0.5f, 0.0f, 0.0f},
                             .orientation = IDENTITY_QUATERNION};
    const bool built = AddMatterBody(&host, mixed_id, (Vector3d){5.0f, 5.0f, 3.0f}, IDENTITY_QUATERNION, 1.0f) &&
                       AddOwnPiece(&host, 0, &own) &&
                       AddMatterBody(&host, pure_id, (Vector3d){8.0f, 5.0f, 3.0f}, IDENTITY_QUATERNION, 1.0f);
    Body3d *bodies = (Body3d *)host.bodies.items;
    bool partial_ok = false, whole_ok = false, pure_ok = false;
    float partial_mass = 0.0f, whole_mass = 0.0f;
    if (built)
    {
        // Half the cells go (the layers at x 2 and 3): rebuilt, it is still matter and a box.
        for (int i = 0; i < 64; i++)
        {
            MatterGrid_Set(mixed, i % 4, (i / 4) % 4, i / 16, (i % 4) < 2);
        }
        partial_ok = MatterBody3d_Rebuild(&bodies[0]);
        partial_mass = bodies[0].mass;
        partial_ok = partial_ok && bodies[0].piece_count == 2 &&
                     Body3d_PieceCountWithRole(&bodies[0], PIECE_ROLE_MATTER_HULL) == 1 &&
                     Body3d_PieceCountWithRole(&bodies[0], PIECE_ROLE_ORDINARY) == 1 &&
                     fabsf(partial_mass - (0.032f + 0.008f)) < 2e-4f;
        // A matter body with nothing of its own has nothing to keep.
        pure_ok = !MatterBody3d_KeepOwnPieces(&bodies[1]) && Matter_IsMatter(bodies[1].id);
        // Every cell goes: the box alone stays, as an ordinary body weighing what it did.
        const EntityId id = bodies[0].id;
        for (int i = 0; i < 64; i++)
        {
            MatterGrid_Set(mixed, i % 4, (i / 4) % 4, i / 16, false);
        }
        const bool kept = MatterBody3d_KeepOwnPieces(&bodies[0]);
        whole_mass = bodies[0].mass;
        whole_ok = kept && !Matter_IsMatter(id) && bodies[0].piece_count == 1 &&
                   bodies[0].pieces[0].role == PIECE_ROLE_ORDINARY && bodies[0].pieces[0].shape == BODY3D_SHAPE_BOX &&
                   fabsf(whole_mass - 0.008f) < 2e-4f && fabsf((bodies[0].inv_mass * whole_mass) - 1.0f) < 1e-4f;
    }
    const bool ok = built && partial_ok && whole_ok && pure_ok;
    BenchPrint("MATTER BENCH: composite break check: %s (half the cells gone: matter with its box, %.4f %d; every cell gone: "
               "the box alone, %.4f %d; a pure matter body keeps nothing %d)\n",
               ok ? "ok" : "FAILED", partial_mass, partial_ok, whole_mass, whole_ok, pure_ok);
    World3d_Destroy(&host);
    MatterGrid_Release(pure_id);
}
// Correctness check of the SUBSTANCE component (entities/substance.h) next to matter: it attaches to a body; an invalid
// substance is refused; it and MATTER refuse each other (a matter body's palette holds its substances); a conversion seeds
// material 1 from it, keeping the mass's density; and a grid's dominant material is the one most cells hold. Logs ok or FAILED.
static void CheckSubstanceComponent(void)
{
    Substance steel = Substance_Default();
    steel.hardness = 5000.0f;
    steel.grip = 0.5f;
    Substance bad = steel;
    bad.density = 0.0f;
    const EntityId plain = EntityRegistry_AllocateId();
    const EntityId id = EntityRegistry_AllocateId();
    const bool refused_bad = plain != INVALID_ENTITY_ID && !EntityRegistry_AttachSubstance(plain, &bad);
    const bool attached = id != INVALID_ENTITY_ID && EntityRegistry_AttachSubstance(id, &steel);
    // A 2 x 2 x 2 grid of 0.1 cells: five cells of material 1, three of material 2.
    const MatterGridId grid_id = MatterGrid_Create(2, 2, 2, 0.1f, ZERO_VECTOR_3D);
    MatterGrid *grid = MatterGrid_Get(grid_id);
    for (int i = 0; grid && i < 8; i++)
    {
        MatterGrid_SetMaterial(grid, i & 1, (i >> 1) & 1, i >> 2, (i < 5) ? 1 : 2);
    }
    const bool dominant_first = grid && MatterGrid_DominantMaterial(grid) == 1;
    MatterGrid_SetMaterial(grid, 0, 0, 0, 2); // Four and four: the tie goes to the lower number
    const bool tie_low = grid && MatterGrid_DominantMaterial(grid) == 1;
    MatterGrid_SetMaterial(grid, 1, 0, 0, 2); // Three and five
    const bool dominant_second = grid && MatterGrid_DominantMaterial(grid) == 2;
    // Seeded: a mass of 8 over eight 0.1 cells (0.008 volume) is density 1000; hardness and grip are the SUBSTANCE's.
    const MatterComponent matter = grid ? MatterComponent_ForGrid(grid_id, grid, 8.0f, &steel) : (MatterComponent){0};
    const Substance *seeded = &matter.palette.entries[0];
    const bool seeds = grid && seeded->hardness == steel.hardness && seeded->grip == steel.grip &&
                       fabsf(seeded->density - 1000.0f) < 0.5f;
    const bool matter_refused = attached && grid && !EntityRegistry_AttachMatter(id, &matter);
    const bool removed = attached && EntityRegistry_RemoveSubstance(id);
    const bool matter_attached = removed && grid && EntityRegistry_AttachMatter(id, &matter);
    const bool substance_refused = matter_attached && !EntityRegistry_AttachSubstance(id, &steel);
    // The presets (substances/): loaded, each valid, found by name, and recognised by their values until one changes.
    InitSubstanceCatalogue(); // Safe when the game has loaded it already
    bool presets_ok = SubstanceCatalogue_Count() > 0;
    for (int i = 0; presets_ok && i < SubstanceCatalogue_Count(); i++)
    {
        const SubstancePreset *preset = SubstanceCatalogue_Get(i);
        presets_ok = Substance_IsValid(&preset->substance) && SubstanceCatalogue_Find(preset->name) == preset &&
                     SubstanceCatalogue_NameOf(&preset->substance) != NULL;
    }
    const int preset_count = SubstanceCatalogue_Count();
    SubstanceCatalogue_Refresh(); // Re-reading the folder gives the same list
    presets_ok = presets_ok && SubstanceCatalogue_Count() == preset_count;
    const SubstancePreset *first = SubstanceCatalogue_Get(0);
    Substance edited = first ? first->substance : Substance_Default();
    edited.hardness += 1.0f;
    presets_ok = presets_ok && first && !SubstanceCatalogue_NameOf(&edited) && !SubstanceCatalogue_Find("no such preset");
    const bool ok = refused_bad && attached && dominant_first && tie_low && dominant_second && seeds && matter_refused &&
                    matter_attached && substance_refused && presets_ok;
    BenchPrint("MATTER BENCH: substance check: %s (invalid refused %d; attached %d; dominant %d / tie %d / second %d; seeded %d; "
               "refused beside matter %d and matter beside it %d; presets %d)\n",
               ok ? "ok" : "FAILED", refused_bad, attached, dominant_first, tie_low, dominant_second, seeds, matter_refused,
               substance_refused, presets_ok);
    EntityRegistry_RemoveMatter(id);
    EntityRegistry_RemoveSubstance(id);
    MatterGrid_Release(grid_id);
    EntityRegistry_ReleaseId(id);
    EntityRegistry_ReleaseId(plain);
}
// One 2D box of half size 0.12 at `at` against the matter entity `matter` through the 2D narrow phase
// (World2d_CheckCollisionSat, which collides a matter entity by its cells).
static CollisionResult_SAT TouchMatter2d(Body2d *matter, Vector2d at)
{
    static Body2d box; // Large: kept off the stack
    MemorySet(&box, 0, sizeof box);
    box.id = INVALID_ENTITY_ID; // An entity of pieces
    box.anchor_position = at;
    box.local_axis_x = (Vector2d){1.0f, 0.0f};
    box.local_axis_y = (Vector2d){0.0f, 1.0f};
    const Piece2d piece = {.shape = PIECE2D_BOX, .half_extents = {0.12f, 0.12f}};
    Collider2d_SetPieces(&box.collider, &piece, 1, NULL, 0);
    return World2d_CheckCollisionSat(matter, &box);
}

// Correctness check of 2D collision by cells: a one-deep matter slab (the 30 x 20 slab with two holes of
// CheckCellCollision, 0.1 cells, from the origin) and a small box. Inside a hole the box touches nothing (a hull
// collider would have it collide); across the hole's lower edge, and across the slab's top edge, it collides with a
// normal along y and a depth of about half its size. Logs ok or FAILED.
static void CheckCellCollision2d(void)
{
    const MatterGridId slab_id = MatterGrid_Create(30, 20, 1, 0.1f, (Vector3d){0.0f, 0.0f, 0.0f});
    MatterGrid *slab = MatterGrid_Get(slab_id);
    const EntityId id = slab ? EntityRegistry_AllocateId() : INVALID_ENTITY_ID;
    const MatterComponent component = {.grid = slab_id, .palette = MatterPalette_Single(Substance_Default())};
    if (!slab || id == INVALID_ENTITY_ID || !EntityRegistry_AttachMatter(id, &component))
    {
        BenchPrint("MATTER BENCH: 2D cell collision check: no memory\n");
        EntityRegistry_ReleaseId(id);
        MatterGrid_Release(slab_id);
        return;
    }
    for (int y = 0; y < 20; y++)
    {
        for (int x = 0; x < 30; x++)
        {
            MatterGrid_Set(slab, x, y, 0, FillHoledSlab(x, y));
        }
    }
    static Body2d matter;
    MemorySet(&matter, 0, sizeof matter);
    matter.id = id;
    matter.local_axis_x = (Vector2d){1.0f, 0.0f};
    matter.local_axis_y = (Vector2d){0.0f, 1.0f};
    // The first hole spans x 0.3 .. 0.9 and y 0.7 .. 1.3; the slab's top edge is y 2.
    const CollisionResult_SAT inside = TouchMatter2d(&matter, (Vector2d){0.6f, 1.0f});
    const CollisionResult_SAT hole_edge = TouchMatter2d(&matter, (Vector2d){0.6f, 0.7f});
    const CollisionResult_SAT top_edge = TouchMatter2d(&matter, (Vector2d){1.5f, 2.0f});
    const bool ok = !inside.is_colliding && hole_edge.is_colliding && fabsf(hole_edge.collision_normal.y) > 0.99f &&
                    fabsf(hole_edge.penetration_depth - 0.12f) < 0.01f && top_edge.is_colliding &&
                    fabsf(top_edge.collision_normal.y) > 0.99f && fabsf(top_edge.penetration_depth - 0.12f) < 0.01f;
    BenchPrint("MATTER BENCH: 2D cell collision check: %s (in the hole: %s; the hole's edge: depth %.3f; the top edge: "
               "depth %.3f)\n",
               ok ? "ok" : "FAILED", inside.is_colliding ? "touches" : "clear", hole_edge.penetration_depth,
               top_edge.penetration_depth);
    // Picking by cells: a point in the hole is not on the matter, one on the solid part is.
    const bool pick_ok = !MatterBody2d_HoldsPoint(&matter, (Vector2d){0.6f, 1.0f}) &&
                         MatterBody2d_HoldsPoint(&matter, (Vector2d){1.5f, 1.5f});
    BenchPrint("MATTER BENCH: 2D cell pick check: %s\n", pick_ok ? "ok" : "FAILED");
    EntityRegistry_ReleaseId(id);
    MatterGrid_Release(slab_id);
}

// Correctness check of 2D piece roles: the hull collider matter derives is marked MATTER_HULL, a scaled copy keeps the mark,
// Collider2d_Refit leaves it alone (a derived collider is custom, so it never follows the outline), and a collider fitted to
// an outline is ordinary. Logs ok or FAILED.
static void CheckPieceRole2d(void)
{
    const MatterGridId grid_id = MatterGrid_Create(6, 6, 1, 0.1f, (Vector3d){0.0f, 0.0f, 0.0f});
    MatterGrid *grid = MatterGrid_Get(grid_id);
    if (!grid)
    {
        BenchPrint("MATTER BENCH: 2D piece role check: no memory\n");
        return;
    }
    for (int i = 0; i < 36; i++)
    {
        MatterGrid_Set(grid, i % 6, i / 6, 0, true);
    }
    Collider2d hull;
    const bool made = MatterBody2d_HullCollider(grid, &hull);
    const bool marked = made && hull.piece_count == 1 && hull.pieces[0].role == PIECE_ROLE_MATTER_HULL;
    const Collider2d scaled = Collider2d_Scaled(&hull, (Vector2d){2.0f, 2.0f});
    const bool scaled_marked = made && scaled.piece_count == 1 && scaled.pieces[0].role == PIECE_ROLE_MATTER_HULL;
    const Vector2d square[4] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
    const bool refit_left = made && !Collider2d_Refit(&hull, square, 4) && hull.pieces[0].role == PIECE_ROLE_MATTER_HULL;
    Collider2d fitted = {0};
    Collider2d_FitToOutline(&fitted, square, 4);
    const bool fit_ordinary = fitted.piece_count > 0 && fitted.pieces[0].role == PIECE_ROLE_ORDINARY;
    const bool ok = marked && scaled_marked && refit_left && fit_ordinary;
    BenchPrint("MATTER BENCH: 2D piece role check: %s (hull marked %d; scaled copy keeps it %d; refit leaves it %d; "
               "outline fit ordinary %d)\n",
               ok ? "ok" : "FAILED", marked, scaled_marked, refit_left, fit_ordinary);
    MatterGrid_Release(grid_id);
}
// The pile timings (3D and 2D) settle 12 bodies in 3 layers of 4 for 300 fixed steps (5 seconds).
#define PILE_BODIES 12
#define PILE_STEPS 300

// The wall-clock time of a pile's steps: the total and the slowest, in seconds.
typedef struct PileTiming
{
    double total, slowest;
} PileTiming;

// Add one step's time to a pile's timing.
static void PileTiming_Note(PileTiming *timing, double took)
{
    timing->total += took;
    timing->slowest = (took > timing->slowest) ? took : timing->slowest;
}

// Log a pile's line, the same for the 3D and 2D piles: `what` names the kind of pile, then the bodies and collision
// boxes, the mean and slowest step in milliseconds, the contacts and sleepers after the last step, and the lowest body
// centre (a check that nothing sank through the floor).
static void PrintPileLine(const char *what, int bodies, int boxes, const PileTiming *timing, int contacts, int asleep,
                          float lowest)
{
    BenchPrint("MATTER BENCH: pile of %-7s %d bodies, %d boxes: %.3f ms a step (slowest %.3f), %d contacts, %d asleep, "
               "lowest centre %.2f\n",
               what, bodies, boxes, (timing->total * 1000.0) / PILE_STEPS, timing->slowest * 1000.0, contacts, asleep,
               lowest);
}

// Time a pile of 12 bodies settling in a headless 3D world (300 steps, 5 seconds): 3 layers of 2 x 2, each layer turned
// a little and shifted half a body so it lies across the one below. With `ragged`, each body is a 16 x 16 x 8 grid of
// 0.1 cells with 3 craters, as its matter collider (up to BODY3D_MAX_PIECES boxes); otherwise each is one box of the
// same size. The bodies leave the WALL role out of their mask, so only the floor and each other are collided (the host
// world needs no space). Logs the mean and slowest step, the pieces, the contacts and sleepers at the end, and the
// lowest body centre (a check that nothing sank through the floor).
static void TimePile(bool ragged)
{
    static World3d host; // Large: kept off the stack, zeroed for each run
    if (!MakeHostWorld(&host))
    {
        BenchPrint("MATTER BENCH: pile: no memory\n");
        return;
    }
    const MatterPalette palette = MatterPalette_Single(Substance_Default());
    const BenchCase block = {"pile block", 16, 16, 8};
    MatterGridId grids[PILE_BODIES] = {MATTER_NO_GRID}; // The matter bodies' cells, released after the world
    int total_boxes = 0;
    for (int n = 0; n < PILE_BODIES; n++)
    {
        // Place: layer n / 4, column (n % 4) of a 2 x 2 at 1.7 apart, each layer half a body over and a turn of 0.1.
        const int layer = n / 4;
        const float shift = (layer % 2) * 0.85f;
        const Vector3d at = {10.0f + ((float)(n % 2) * 1.7f) + shift, 10.0f + ((float)((n / 2) % 2) * 1.7f) + shift,
                             0.2f + ((float)layer * 1.0f)};
        const Quaternion3d turn = Quaternion_FromAxisAngle((Vector3d){0.0f, 0.0f, 1.0f}, 0.1f * (float)layer);
        if (ragged)
        {
            grids[n] = MakeSolid(&block);
            MatterGrid *grid = MatterGrid_Get(grids[n]);
            if (grid)
            {
                BreakRepeatedly(grid, &palette, 3 + (n % 3), 4.0f, 8.0f);
                MatterGrid_Trim(grid);
                AddMatterBody(&host, grids[n], at, turn, 10.0f);
                for (int c = 0; c < MatterGrid_ChunkCount(grid); c++)
                {
                    int count = 0;
                    MatterGrid_ChunkBoxes(grid, c, &count);
                    total_boxes += count;
                }
            }
            continue;
        }
        Body3dParams params = {0};
        params.piece_count = 1;
        params.pieces[0] = (Body3dPiece){.shape = BODY3D_SHAPE_BOX,
                                         .half_extents = {0.8f, 0.8f, 0.4f},
                                         .offset = {0.8f, 0.8f, 0.4f},
                                         .orientation = IDENTITY_QUATERNION};
        params.position = at;
        params.orientation = turn;
        params.mass = 10.0f;
        SetCheckContactSettings(&params);
        Body3d body;
        if (Body3d_MakeInPlace(&params, &body))
        {
            World3d_AddBody(&host, &body);
        }
        total_boxes++;
    }
    PileTiming timing = {0};
    for (int s = 0; s < PILE_STEPS; s++)
    {
        const double start = GetTime();
        World3d_Update(&host, WORLD3D_FIXED_STEP);
        PileTiming_Note(&timing, GetTime() - start);
    }
    const World3d *w = &host;
    const Body3d *bodies = (const Body3d *)w->bodies.items;
    int asleep = 0;
    float lowest = INFINITY;
    for (int i = 0; i < w->bodies.count; i++)
    {
        asleep += bodies[i].asleep ? 1 : 0;
        lowest = fminf(lowest, bodies[i].position.z);
    }
    PrintPileLine(ragged ? "matter" : "boxes", w->bodies.count, total_boxes, &timing, w->contacts.count, asleep, lowest);
    World3d_Destroy(&host);
    for (int n = 0; n < PILE_BODIES; n++)
    {
        MatterGrid_Release(grids[n]);
    }
}

// Time the same pile in a 2D world, stepped through the normal 2D world step (World2d_Update: the container and pair
// detection, then the contact solver and sleep rules of world2d_contact_solver.c and world2d_sleep_wake.c): 12 boxes of
// 0.8 x 0.8 in 3 layers of 4, each layer half a body over, dropped 0.2 above the bottom wall of a 12 x 8 world with
// gravity 9.8 toward +y. The 2D step reads the frame's time, so it is set to the fixed step (and restored) to make the
// run the same every time. With `matter`, each box is converted to a 2D matter entity of 0.1 cells (MatterBody2d_Convert),
// which the world collides by its cells' boxes. Logs as TimePile does, except that the contacts are the most any step
// had (the pile is asleep and holds none at the end); the lowest centre is its height above the bottom wall.
static void TimePile2d(bool matter)
{
    const float columns = 12.0f, rows = 8.0f;
    GridSpace2d space = NewGridSpace2d(ZERO_VECTOR_2D, (Vector2d){columns, rows}, IDENTITY_BASIS_2D, COLOURLESS_RGBA,
                                       COLOURLESS_RGBA);
    space.object.id = INVALID_ENTITY_ID;
    space.object.constraints = ENTITY_CONSTRAINT_NONE;
    space.object.status_flags = ENTITY_STATUS_FLAG_ALIVE;
    space.object.collision_role_mask = ENTITY_DEFAULT_COLLISION_ROLE_MASK;
    space.object.roles = ENTITY_ROLE_WALL;
    // A world of the universe (the 2D step finds its entities through the universe), deleted again at the end. It is made
    // before the game's own worlds exist, as the bench runs at start-up.
    World *created_world = NULL;
    // The world's lists are sized from the universe's object count, which start-up sets to 1 only after the bench.
    const int saved_object_count = G_Universe.next_object_count;
    G_Universe.next_object_count = 16;
    const EntityId world_id = Universe_CreateWorldRaw(&G_Universe, WORLD_KIND_2D, &space, 9.8f, INVALID_ENTITY_ID, &created_world);
    G_Universe.next_object_count = saved_object_count;
    if (world_id == INVALID_ENTITY_ID)
    {
        BenchPrint("MATTER BENCH: 2D pile: no memory\n");
        return;
    }
    World2d *world = World_As2d(created_world);
    World_RefreshBoundsFromFrame(created_world);
    const Body2dPrimitiveParams shape = {.dimensions = {0.8f, 0.8f}, .colour = {{200, 90, 60, 255}}};
    int total_boxes = 0;
    for (int n = 0; n < PILE_BODIES; n++)
    {
        // Place: layer n / 4, column n % 4 at 0.9 apart, each odd layer half a body over, a layer 1.0 above the last.
        const int layer = n / 4;
        const float shift = (layer % 2) * 0.45f;
        const Vector2d at = {4.0f + ((float)(n % 4) * 0.9f) + shift, rows - 0.6f - ((float)layer * 1.0f)};
        Body2d box = Body2d_MakePrimitive(SHAPE_RECTANGLE, shape, 10.0f, at, ZERO_VECTOR_2D, ZERO_VECTOR_2D);
        Body2d_ConfigureMetadata(&box, ENTITY_ROLE_BODY, ENTITY_DEFAULT_COLLISION_ROLE_MASK, ENTITY_CAPABILITY_NONE,
                                    ENTITY_CONSTRAINT_NONE, ENTITY_STATUS_FLAG_ALIVE, (ColourRgba){{30, 30, 40, 255}},
                                    (ColourRgba){{200, 90, 60, 255}});
        const EntityId id = World2d_AddBody(world, &box, world_id);
        if (matter && id != INVALID_ENTITY_ID && MatterBody2d_Convert(id, 0.1f))
        {
            // Count the collision boxes of its cells, as the 3D matter pile does.
            const MatterComponent *component = EntityRegistry_GetMatter(id);
            MatterGrid *grid = component ? MatterGrid_Get(component->grid) : NULL;
            for (int c = 0; grid && c < MatterGrid_ChunkCount(grid); c++)
            {
                int count = 0;
                MatterGrid_ChunkBoxes(grid, c, &count);
                total_boxes += count;
            }
        }
        else
        {
            total_boxes++;
        }
    }
    const float saved_delta = frame_counter.delta_time;
    frame_counter.delta_time = WORLD3D_FIXED_STEP; // What World2d_PhysicsDeltaTime reads
    PileTiming timing = {0};
    int peak_contacts = 0; // The 2D solver keeps no contacts of sleepers, so the last step's count would be 0
    for (int s = 0; s < PILE_STEPS; s++)
    {
        const double start = GetTime();
        World2d_Update(world, WORLD3D_FIXED_STEP);
        PileTiming_Note(&timing, GetTime() - start);
        peak_contacts = (world->contact_cache.stats.contacts > peak_contacts) ? world->contact_cache.stats.contacts : peak_contacts;
    }
    frame_counter.delta_time = saved_delta;
    int asleep = 0;
    float lowest = INFINITY;
    const Body2d *entities = (const Body2d *)world->bodies.items;
    for (int i = 0; i < world->bodies.count; i++)
    {
        asleep += (entities[i].status_flags & ENTITY_STATUS_FLAG_SLEEPING) ? 1 : 0;
        lowest = fminf(lowest, rows - entities[i].anchor_position.y);
    }
    PrintPileLine(matter ? "2D matter" : "2D boxes", world->bodies.count, total_boxes, &timing, peak_contacts, asleep,
                  lowest);
    Universe_DeleteWorld(&G_Universe, world_id);
    EntityRegistry_ReleaseId(world_id); // The world's own id, which deleting the world does not release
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
        Body3dPiece hull;
        start = GetTime();
        piece_count = CellCollider(grid, &hull); // The hull and the first build of every chunk's collision boxes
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
    BenchPrint("MATTER BENCH: %-14s %-22s %9.3f ms  (%d cell boxes)\n", bench->name, "collider", (pieces * 1000.0) / runs,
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
    CheckRing();
    CheckHullMemo();
    CheckMaterials();
    // Colliders of broken matter (the hull and the first build of every chunk's collision boxes).
    static const BenchCase ragged[] = {
        {"cube 64^3", 64, 64, 64}, {"cube 128^3", 128, 128, 128}, {"plate 512^2", 512, 512, 1}, {"plate 1000^2", 1000, 1000, 1},
    };
    for (size_t i = 0; i < sizeof ragged / sizeof ragged[0]; i++)
    {
        const float scale = (float)ragged[i].dim_x / 64.0f; // Blasts grow with the object
        TimeBrokenCollider(&ragged[i], "after 6 blasts", 6, 10.0f * scale, 8.0f);
        TimeBrokenCollider(&ragged[i], "after 20 dents", 20, 3.0f, 0.25f);
    }
    CheckCellCollision();
    CheckMatterOnMatter();
    CheckLeak();
    CheckBuoyancy();
    CheckVolumeBreak();
    CheckSubstanceComponent();
    CheckPieceRole();
    CheckCompositeCollision();
    CheckCompositeMass();
    CheckCompositeBreak();
    CheckCellCollision2d();
    CheckPieceRole2d();
    TimePile(true);
    TimePile(false);
    TimePile2d(true);
    TimePile2d(false);
    // The whole break path, 8 breaks in a row of each size: impacts (the biggest an impact can make, 12 cells) and blasts.
    static const BenchCase bodies[] = {
        {"cube 32^3", 32, 32, 32},     {"cube 64^3", 64, 64, 64},   {"cube 128^3", 128, 128, 128},
        {"plate 128^2", 128, 128, 1}, {"plate 512^2", 512, 512, 1}, {"plate 1000^2", 1000, 1000, 1},
    };
    for (size_t i = 0; i < sizeof bodies / sizeof bodies[0]; i++)
    {
        TimeBreakPath(&bodies[i], "impacts", 8, (float)MATTER_MAX_RADIUS_CELLS, 1.0f);
        TimeBreakPath(&bodies[i], "blasts", 8, (float)MATTER_MAX_RADIUS_CELLS, MATTER_BLAST_SEVERITY);
    }
    BenchPrint("MATTER BENCH: done\n");
    fflush(stdout); // The lines reach a redirected log before the game is closed
    return true;
}

// ---- Frame test (MatterBench_FrameTestStep) --------------------------------------------------------------------------

// Frames the scene is given to load and settle before the test starts, and the length of each phase of an object.
#define FRAME_TEST_WAIT 240
#define FRAME_TEST_REST 60
#define FRAME_TEST_IMPACTS 180
#define FRAME_TEST_BLASTS 180
#define FRAME_TEST_CLEANUP 30
// Frames between two thrown objects, and between two blasts.
#define FRAME_TEST_THROW_EVERY 30
#define FRAME_TEST_BLAST_EVERY 45
// Most bodies or entities a world's snapshot of ids holds (WORLD3D_MAX_BODIES).
#define FRAME_TEST_MAX_IDS 4096

// One object of the frame test, at `cell` size: a `size` x `size` x `size` / 2 block in the 3D world, or a `size` x
// `size` plate in the 2D world.
typedef struct FrameTestCase
{
    bool is_3d;
    float cell;
    float size;
} FrameTestCase;

// The frame times of one phase.
typedef struct FrameStats
{
    double total, slowest;
    int frames, over_20ms, over_33ms;
} FrameStats;

typedef enum FrameTestPhase
{
    FRAME_PHASE_WAIT,
    FRAME_PHASE_REST,
    FRAME_PHASE_IMPACTS,
    FRAME_PHASE_BLASTS,
    FRAME_PHASE_CLEANUP,
    FRAME_PHASE_DONE
} FrameTestPhase;

// The test's state across frames. The worlds are kept by id and fetched again each frame.
static struct
{
    bool asked, checked;
    FrameTestPhase phase;
    int phase_frame;
    int case_index;
    EntityId world_3d, world_2d;
    EntityId target;   // The matter object of the current case
    char name[48];     // Its description in the log
    FrameStats stats;
    int picks, picks_ok, picks_deeper; // The blast phase's pick checks (FrameTest_CheckPick)
    int blasts;                        // Blasts the phase tried, so a phase that picked nothing can say why
    const char *pick_skip_reason;      // Why the latest blast could not be pick-checked (NULL when it was)
    double undo_slowest, blast_slowest; // The blast phase's slowest undo step and blast call, in seconds
    int snapshot_count; // Ids in the world before the case (what is not among them is removed afterwards)
    EntityId snapshot[FRAME_TEST_MAX_IDS];
} g_frame_test;

static const FrameTestCase kFrameTestCases[] = {
    {true, 0.1f, 2.0f},   {true, 0.05f, 2.0f},  {true, 0.025f, 2.0f}, {true, 0.0156f, 2.0f},
    {false, 0.05f, 3.0f}, {false, 0.02f, 3.0f}, {false, 0.01f, 3.0f}, {false, 0.01f, 6.0f}, {false, 0.01f, 10.0f},
};
#define FRAME_TEST_CASE_COUNT ((int)(sizeof kFrameTestCases / sizeof kFrameTestCases[0]))

// Log a phase's frame times and start the next phase's afresh.
static void FrameTest_EndPhase(const char *phase)
{
    const FrameStats *s = &g_frame_test.stats;
    BenchPrint("MATTER FRAME: %-24s %-8s mean %6.2f ms, slowest %6.2f ms, %3d of %3d frames over 20 ms, %3d over 33 ms\n",
               g_frame_test.name, phase, s->frames ? (s->total * 1000.0) / s->frames : 0.0, s->slowest * 1000.0,
               s->over_20ms, s->frames, s->over_33ms);
    if (g_frame_test.blasts > 0 && g_frame_test.picks == 0)
    {
        // The check could not run (not "passed"): say so, with why, so a missing line is never read as a pass.
        BenchPrint("MATTER FRAME: %-24s pick     skipped: %s\n", g_frame_test.name,
                   g_frame_test.pick_skip_reason ? g_frame_test.pick_skip_reason : "no blast could be checked");
    }
    if (g_frame_test.picks > 0)
    {
        BenchPrint("MATTER FRAME: %-24s pick     %s: %d of %d rays met the cells right, %d into the crater\n",
                   g_frame_test.name, (g_frame_test.picks_ok == g_frame_test.picks) ? "ok" : "FAILED",
                   g_frame_test.picks_ok, g_frame_test.picks, g_frame_test.picks_deeper);
        BenchPrint("MATTER FRAME: %-24s slowest undo step %.2f ms, slowest blast call %.2f ms\n", g_frame_test.name,
                   g_frame_test.undo_slowest * 1000.0, g_frame_test.blast_slowest * 1000.0);
    }
    g_frame_test.undo_slowest = g_frame_test.blast_slowest = 0.0;
    g_frame_test.stats = (FrameStats){0};
    g_frame_test.picks = g_frame_test.picks_ok = g_frame_test.picks_deeper = 0;
    g_frame_test.blasts = 0;
    g_frame_test.pick_skip_reason = NULL;
}

// Pick the scene's 3D world (the one with the largest floor) and 2D world (the non-root one with the most entities).
static void FrameTest_FindWorlds(void)
{
    int best_floor = -1, best_objects = -1;
    for (int i = 0; i < Universe_GetWorldCount(&G_Universe); i++)
    {
        const EntityId id = Universe_GetWorldIdByIndex(&G_Universe, i);
        World *world = Universe_GetWorldById(&G_Universe, id);
        if (world && world->mode == PAUSED)
        {
            // The scene may be saved with worlds paused; the test needs them running (a paused world is not stepped, so
            // its thrown objects would never move or hit). The test run ends the program, so nothing is put back.
            world->mode = RUNNING;
        }
        if (!world || Universe_IsRootWorldId(&G_Universe, id))
        {
            continue;
        }
        const int floor = world->grid_space.space.columns * world->grid_space.space.rows;
        if (world->kind == WORLD_KIND_3D && floor > best_floor)
        {
            best_floor = floor;
            g_frame_test.world_3d = id;
        }
        else if (world->kind == WORLD_KIND_2D && (int)World_Entities2d(world)->count > best_objects)
        {
            best_objects = (int)World_Entities2d(world)->count;
            g_frame_test.world_2d = id;
        }
    }
    BenchPrint("MATTER FRAME: 3D world %d, 2D world %d\n", (int)g_frame_test.world_3d, (int)g_frame_test.world_2d);
}

// The ids now in `world` (its bodies in 3D, its entities in 2D), written to `out`; returns how many.
static int FrameTest_IdsOf(const World *world, EntityId *out)
{
    int count = 0;
    if (world->kind == WORLD_KIND_3D)
    {
        const World3d *world_3d = World_AsConst3d(world);
        for (int i = 0; i < World3d_BodyCount(world_3d) && count < FRAME_TEST_MAX_IDS; i++)
        {
            out[count++] = World3d_Bodies(world_3d)[i].id;
        }
        return count;
    }
    const LArray *entities = World_Entities2d(world);
    const Body2d *objects = (const Body2d *)entities->items;
    for (int i = 0; i < (int)entities->count && count < FRAME_TEST_MAX_IDS; i++)
    {
        out[count++] = objects[i].id;
    }
    return count;
}

// The world's middle (on its floor's grid), in its own units.
static Vector2d FrameTest_Middle(const World *world)
{
    const Space2d *space = &world->grid_space.space;
    return (Vector2d){space->grid_origin.x + ((float)space->columns * 0.5f),
                      space->grid_origin.y + ((float)space->rows * 0.5f)};
}

// Start case `index`: note the world's ids, then make its matter object at the world's middle (timed and logged).
// False when it cannot be made.
static bool FrameTest_StartCase(int index)
{
    const FrameTestCase *c = &kFrameTestCases[index];
    World *world = Universe_GetWorldById(&G_Universe, c->is_3d ? g_frame_test.world_3d : g_frame_test.world_2d);
    if (!world)
    {
        return false;
    }
    g_frame_test.snapshot_count = FrameTest_IdsOf(world, g_frame_test.snapshot);
    const Vector2d middle = FrameTest_Middle(world);
    const double start = GetTime();
    bool made = false;
    if (c->is_3d)
    {
        Body3dParams params = {0};
        params.shape = BODY3D_SHAPE_BOX;
        params.half_extents = (Vector3d){c->size * 0.5f, c->size * 0.5f, c->size * 0.25f};
        params.position = (Vector3d){middle.x, middle.y, c->size * 0.25f};
        params.orientation = IDENTITY_QUATERNION;
        params.mass = 100.0f;
        params.restitution = 0.2f;
        params.friction = 0.6f;
        params.fill_colour = (ColourRgba){{200, 90, 60, 255}};
        params.line_colour = (ColourRgba){{40, 20, 10, 255}};
        Body3d body;
        g_frame_test.target = Body3d_Make(&params, &body) ? World3d_SpawnBody(World_As3d(world), &body) : INVALID_ENTITY_ID;
        made = g_frame_test.target != INVALID_ENTITY_ID && MatterBody3d_Convert(g_frame_test.target, c->cell);
        snprintf(g_frame_test.name, sizeof g_frame_test.name, "3D block %dx%dx%d", (int)ceilf(c->size / c->cell - 1e-3f),
                 (int)ceilf(c->size / c->cell - 1e-3f), (int)ceilf(c->size * 0.5f / c->cell - 1e-3f));
    }
    else
    {
        const Body2dPrimitiveParams shape = {.dimensions = {c->size, c->size}, .colour = {{200, 90, 60, 255}}};
        Body2d plate = Body2d_MakePrimitive(SHAPE_RECTANGLE, shape, 100.0f, middle, ZERO_VECTOR_2D, ZERO_VECTOR_2D);
        Body2d_ConfigureMetadata(&plate, ENTITY_ROLE_BODY, ENTITY_DEFAULT_COLLISION_ROLE_MASK, ENTITY_CAPABILITY_NONE,
                                    ENTITY_CONSTRAINT_NONE, ENTITY_STATUS_FLAG_ALIVE | ENTITY_STATUS_DEFAULT_PRESENTATION,
                                    (ColourRgba){{40, 20, 10, 255}}, (ColourRgba){{200, 90, 60, 255}});
        g_frame_test.target = World2d_AddBody(World_As2d(world), &plate, world->grid_space.object.id);
        made = g_frame_test.target != INVALID_ENTITY_ID && MatterBody2d_Convert(g_frame_test.target, c->cell);
        snprintf(g_frame_test.name, sizeof g_frame_test.name, "2D plate %dx%d", (int)ceilf(c->size / c->cell - 1e-3f),
                 (int)ceilf(c->size / c->cell - 1e-3f));
    }
    BenchPrint("MATTER FRAME: %-24s made in %.1f ms%s\n", g_frame_test.name, (GetTime() - start) * 1000.0,
               made ? "" : " (FAILED)");
    return made;
}

// The matter object's place now (a 3D body's centre, a 2D body's anchor at its height), or false when it is gone.
static bool FrameTest_TargetAt(World *world, Vector3d *out)
{
    if (world->kind == WORLD_KIND_3D)
    {
        const Body3d *body = World3d_GetBody(g_frame_test.target, NULL);
        if (body)
        {
            *out = body->position;
        }
        return body != NULL;
    }
    const Body2d *entity = MatterBody2d_Get(g_frame_test.target, NULL);
    if (entity)
    {
        *out = (Vector3d){entity->anchor_position.x, entity->anchor_position.y, entity->z};
    }
    return entity != NULL;
}

// Throw throw number `k` at the matter object: a heavy ball (3D) or box (2D) from one of its four sides in turn, at 12
// units a second straight at it.
static void FrameTest_Throw(World *world, int k)
{
    Vector3d at;
    if (!FrameTest_TargetAt(world, &at))
    {
        return;
    }
    const Vector2d sides[4] = {{1.0f, 0.0f}, {-1.0f, 0.0f}, {0.0f, 1.0f}, {0.0f, -1.0f}};
    const Vector2d side = sides[k % 4];
    const float speed = 12.0f;
    const float reach = (kFrameTestCases[g_frame_test.case_index].size * 0.5f) + 1.0f; // From just beyond its side
    if (world->kind == WORLD_KIND_3D)
    {
        Body3dParams params = {0};
        params.shape = BODY3D_SHAPE_SPHERE;
        params.half_extents = (Vector3d){0.1f, 0.1f, 0.1f};
        params.position = (Vector3d){at.x + (side.x * reach), at.y + (side.y * reach), 0.25f};
        params.linear_velocity = (Vector3d){-side.x * speed, -side.y * speed, 0.0f};
        params.orientation = IDENTITY_QUATERNION;
        params.mass = 20.0f;
        params.restitution = 0.2f;
        params.friction = 0.6f;
        params.fill_colour = (ColourRgba){{220, 220, 230, 255}};
        params.line_colour = (ColourRgba){{30, 30, 40, 255}};
        Body3d body;
        if (Body3d_Make(&params, &body))
        {
            World3d_SpawnBody(World_As3d(world), &body);
        }
        return;
    }
    const Body2dPrimitiveParams shape = {.dimensions = {0.25f, 0.25f}, .colour = {{220, 220, 230, 255}}};
    Body2d box = Body2d_MakePrimitive(SHAPE_RECTANGLE, shape, 20.0f,
                                                  (Vector2d){at.x + (side.x * reach), at.y + (side.y * reach)},
                                                  (Vector2d){-side.x * speed, -side.y * speed}, ZERO_VECTOR_2D);
    Body2d_ConfigureMetadata(&box, ENTITY_ROLE_BODY, ENTITY_DEFAULT_COLLISION_ROLE_MASK, ENTITY_CAPABILITY_NONE,
                                ENTITY_CONSTRAINT_NONE, ENTITY_STATUS_FLAG_ALIVE | ENTITY_STATUS_DEFAULT_PRESENTATION,
                                (ColourRgba){{30, 30, 40, 255}}, (ColourRgba){{220, 220, 230, 255}});
    World2d_AddBody(World_As2d(world), &box, world->grid_space.object.id);
}

// Whether the world-frame `point` lies in a cell of `grid` holding matter, the cells of the matter body `body`.
static bool FrameTest_SolidAt(const Body3d *body, const MatterGrid *grid, Vector3d point)
{
    const Basis3d axes = Quaternion_ToBasis(body->orientation);
    const Vector3d from_body = VectorDiff_3d(point, body->position);
    const float s = grid->cell_size;
    const Vector3d in_body = Basis3d_TransposeMultiplyVector(axes, from_body);
    const int x = (int)floorf((in_body.x - grid->origin.x) / s);
    const int y = (int)floorf((in_body.y - grid->origin.y) / s);
    const int z = (int)floorf((in_body.z - grid->origin.z) / s);
    return MatterGrid_IsSolid(grid, x, y, z);
}

// Whether matter touches the world-frame `point`: any of the 8 cells within a thousandth of a cell of it is solid. A ray
// that stops on the face, edge or corner of a cell has that point on the cell's boundary, where FrameTest_SolidAt would
// name whichever neighbour the rounding picks.
static bool FrameTest_SolidNear(const Body3d *body, const MatterGrid *grid, Vector3d point)
{
    const Basis3d axes = Quaternion_ToBasis(body->orientation);
    const float reach = grid->cell_size * 0.001f;
    for (int corner = 0; corner < 8; corner++)
    {
        // The point moved by +- reach along each of the body's three axes (the grid's own frame).
        const float su = (corner & 1) ? reach : -reach;
        const float sv = (corner & 2) ? reach : -reach;
        const float sw = (corner & 4) ? reach : -reach;
        const Vector3d moved = VectorSum_3d(point, Basis3d_MultiplyVector(axes, (Vector3d){su, sv, sw}));
        if (FrameTest_SolidAt(body, grid, moved))
        {
            return true;
        }
    }
    return false;
}

// Check picking on the blasted object, straight after a blast, with the ray `down` onto the blast centre (`t_before`:
// where it met the object before the blast, INFINITY for not at all). 3D: the ray must stop where its cells start (matter
// touches the stop, a quarter cell short of it is not matter); a stop more than half a cell below t_before went
// into the crater. 2D: the centre must no longer be on the entity (MatterBody2d_HoldsPoint). Tallied for the phase's
// log line.
static void FrameTest_CheckPick(World *world, Ray3d down, float t_before)
{
    if (world->kind != WORLD_KIND_3D)
    {
        const Body2d *entity = MatterBody2d_Get(g_frame_test.target, NULL);
        if (entity)
        {
            g_frame_test.picks++;
            g_frame_test.picks_ok += !MatterBody2d_HoldsPoint(entity, (Vector2d){down.origin.x, down.origin.y}) ? 1 : 0;
        }
        else
        {
            g_frame_test.pick_skip_reason = "the 2D matter entity was gone after the blast";
        }
        return;
    }
    const Body3d *body = World3d_GetBody(g_frame_test.target, NULL);
    const MatterComponent *matter = body ? EntityRegistry_GetMatter(g_frame_test.target) : NULL;
    const MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid)
    {
        g_frame_test.pick_skip_reason = "the 3D matter body was blown away entirely by the blast";
        return;
    }
    float t = 0.0f;
    g_frame_test.picks++;
    if (World3d_RayCastPieces(body, down, &t) < 0)
    {
        // A miss is right only when no cell lies under the ray at all.
        bool any = false;
        for (float u = 0.0f; u < 6.0f && !any; u += grid->cell_size * 0.5f)
        {
            any = FrameTest_SolidAt(body, grid, Ray3d_PointAt(down, u));
        }
        g_frame_test.picks_ok += any ? 0 : 1;
        return;
    }
    // The hit must sit on a cell: matter touches the hit point, and a quarter cell short of it there is none. The
    // matter test is FrameTest_SolidNear and not a sample further along the ray, because a body tipped by the throws
    // can have the ray clip only the corner of the first cell, whose chord is shorter than any fixed distance.
    const float quarter = grid->cell_size * 0.25f;
    const bool on_surface = FrameTest_SolidNear(body, grid, Ray3d_PointAt(down, t)) &&
                            !FrameTest_SolidAt(body, grid, Ray3d_PointAt(down, t - quarter));
    g_frame_test.picks_ok += on_surface ? 1 : 0;
    g_frame_test.picks_deeper += (t > t_before + (grid->cell_size * 0.5f)) ? 1 : 0;
}

// Blast number `k` at the matter object, as the Blast tool does: an undo step, then a blast of the tool's default
// radius (0.35) and speed (6) on its top (3D) or its middle (2D), moved about between blasts.
static void FrameTest_Blast(World *world, int k)
{
    Vector3d at;
    g_frame_test.blasts++;
    if (!FrameTest_TargetAt(world, &at))
    {
        g_frame_test.pick_skip_reason = "the blast target was destroyed before the blast phase";
        return;
    }
    const float offsets[4][2] = {{0.4f, 0.0f}, {-0.4f, 0.3f}, {0.0f, -0.4f}, {0.3f, 0.3f}};
    const Vector3d centre = {at.x + offsets[k % 4][0], at.y + offsets[k % 4][1],
                             (world->kind == WORLD_KIND_3D) ? at.z + 0.45f : at.z};
    // Picking through the crater: a ray straight down onto the blast centre, before and after (FrameTest_CheckPick).
    const Ray3d down = {{centre.x, centre.y, centre.z + 3.0f}, {0.0f, 0.0f, -1.0f}};
    float t_before = INFINITY;
    const Body3d *before = (world->kind == WORLD_KIND_3D) ? World3d_GetBody(g_frame_test.target, NULL) : NULL;
    if (!before || World3d_RayCastPieces(before, down, &t_before) < 0)
    {
        t_before = INFINITY;
    }
    // The undo step and the blast are timed apart, as both land in the blast's frame.
    const double t0 = GetTime();
    Undo_NoteEdit();
    const double t1 = GetTime();
    MatterSystem_Blast(world, centre, 0.35f, 6.0f);
    const double t2 = GetTime();
    g_frame_test.undo_slowest = fmax(g_frame_test.undo_slowest, t1 - t0);
    g_frame_test.blast_slowest = fmax(g_frame_test.blast_slowest, t2 - t1);
    FrameTest_CheckPick(world, down, t_before);
}

// Remove what the case made: every body or entity of the world that was not there before it.
static void FrameTest_Cleanup(World *world)
{
    static EntityId now[FRAME_TEST_MAX_IDS];
    const int count = FrameTest_IdsOf(world, now);
    for (int i = 0; i < count; i++)
    {
        bool old = false;
        for (int j = 0; j < g_frame_test.snapshot_count && !old; j++)
        {
            old = now[i] == g_frame_test.snapshot[j];
        }
        if (old)
        {
            continue;
        }
        if (world->kind == WORLD_KIND_3D)
        {
            World3d_RemoveBody(now[i]);
        }
        else
        {
            EnqueueDeleteEntity(now[i]);
        }
    }
}

bool MatterBench_FrameTestStep(void)
{
    if (!g_frame_test.checked)
    {
        g_frame_test.checked = true;
        g_frame_test.asked = getenv("MATTER_FRAMETEST") != NULL;
    }
    if (!g_frame_test.asked)
    {
        return true;
    }
    // This frame's time (raylib's: from the last frame's end to this one's, so it holds what this step did before).
    const double frame = (double)GetFrameTime();
    const FrameTestPhase phase = g_frame_test.phase;
    if (phase == FRAME_PHASE_REST || phase == FRAME_PHASE_IMPACTS || phase == FRAME_PHASE_BLASTS)
    {
        // The rest's first frame holds the object's making, which is logged on its own.
        if (!(phase == FRAME_PHASE_REST && g_frame_test.phase_frame == 0))
        {
            FrameStats *s = &g_frame_test.stats;
            s->total += frame;
            s->frames++;
            s->slowest = (frame > s->slowest) ? frame : s->slowest;
            s->over_20ms += (frame > 0.020) ? 1 : 0;
            s->over_33ms += (frame > 0.0334) ? 1 : 0;
        }
    }
    const FrameTestCase *c = (g_frame_test.case_index < FRAME_TEST_CASE_COUNT) ? &kFrameTestCases[g_frame_test.case_index] : NULL;
    World *world = c ? Universe_GetWorldById(&G_Universe, c->is_3d ? g_frame_test.world_3d : g_frame_test.world_2d) : NULL;
    const int f = g_frame_test.phase_frame++;
    switch (phase)
    {
    case FRAME_PHASE_WAIT:
        if (f + 1 >= FRAME_TEST_WAIT)
        {
            FrameTest_FindWorlds();
            g_frame_test.phase = FrameTest_StartCase(0) ? FRAME_PHASE_REST : FRAME_PHASE_CLEANUP;
            g_frame_test.phase_frame = 0;
        }
        break;
    case FRAME_PHASE_REST:
        if (f + 1 >= FRAME_TEST_REST)
        {
            FrameTest_EndPhase("rest");
            g_frame_test.phase = FRAME_PHASE_IMPACTS;
            g_frame_test.phase_frame = 0;
        }
        break;
    case FRAME_PHASE_IMPACTS:
        if (world && f % FRAME_TEST_THROW_EVERY == 0)
        {
            FrameTest_Throw(world, f / FRAME_TEST_THROW_EVERY);
        }
        if (f + 1 >= FRAME_TEST_IMPACTS)
        {
            FrameTest_EndPhase("impacts");
            g_frame_test.phase = FRAME_PHASE_BLASTS;
            g_frame_test.phase_frame = 0;
        }
        break;
    case FRAME_PHASE_BLASTS:
        if (world && f % FRAME_TEST_BLAST_EVERY == 0)
        {
            FrameTest_Blast(world, f / FRAME_TEST_BLAST_EVERY);
        }
        if (f + 1 >= FRAME_TEST_BLASTS)
        {
            FrameTest_EndPhase("blasts");
            if (world)
            {
                FrameTest_Cleanup(world);
            }
            g_frame_test.phase = FRAME_PHASE_CLEANUP;
            g_frame_test.phase_frame = 0;
        }
        break;
    case FRAME_PHASE_CLEANUP:
        // A few frames for the removals to go through, then the next case (or the end).
        if (f + 1 >= FRAME_TEST_CLEANUP)
        {
            g_frame_test.case_index++;
            g_frame_test.phase_frame = 0;
            if (g_frame_test.case_index >= FRAME_TEST_CASE_COUNT)
            {
                g_frame_test.phase = FRAME_PHASE_DONE;
            }
            else
            {
                g_frame_test.phase = FrameTest_StartCase(g_frame_test.case_index) ? FRAME_PHASE_REST : FRAME_PHASE_CLEANUP;
            }
        }
        break;
    case FRAME_PHASE_DONE:
        BenchPrint("MATTER FRAME: done\n");
        fflush(stdout);
        return false;
    }
    return true;
}