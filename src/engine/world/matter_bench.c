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
#include "world/matter_body.h"   // MATTER_MAX_RADIUS_CELLS / MATTER_BLAST_SEVERITY (the break-path timing)
#include "world/matter_entity.h" // MatterEntity_BuildCollider
#include "world/world.h"         // World2d (the host of the headless 3D world in the pile test)
#include "world/world3d.h"       // World3d_AttachToWorld / World3d_Update (the pile test)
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

// Cell tests for the 2D collider shapes (a 32 x 32 one-deep grid). A round hole of radius 8 cells in the middle:
static bool FillRoundHole2d(int x, int y)
{
    const float dx = (float)x - 15.5f, dy = (float)y - 15.5f;
    return (dx * dx) + (dy * dy) >= 64.0f;
}
// A diamond (a square turned 45 degrees), all stepped edges:
static bool FillDiamond2d(int x, int y)
{
    return fabsf((float)x - 15.5f) + fabsf((float)y - 15.5f) <= 15.0f;
}
// A checkerboard, too ragged for any pieces but the hull:
static bool FillChecker2d(int x, int y)
{
    return ((x + y) & 1) == 0;
}

// Build the 2D collider of a 32 x 32 one-deep grid filled by `fill` (cell size 0.1, origin at 0) into `out`, and
// report whether `point` (in the grid's frame) is inside any piece. False when the grid or collider cannot be made.
static bool BuildCollider2d(bool (*fill)(int, int), Vector2d point, Collider2d *out, bool *out_covers)
{
    const MatterGridId id = MatterGrid_Create(32, 32, 1, 0.1f, (Vector3d){0.0f, 0.0f, 0.0f});
    MatterGrid *grid = MatterGrid_Get(id);
    for (int y = 0; grid && y < 32; y++)
    {
        for (int x = 0; x < 32; x++)
        {
            MatterGrid_Set(grid, x, y, 0, fill(x, y));
        }
    }
    const bool built = grid && MatterEntity_BuildCollider(grid, out);
    MatterGrid_Release(id);
    *out_covers = false;
    for (int i = 0; built && i < out->piece_count; i++)
    {
        // Inside a convex counter-clockwise polygon: on the left of (or on) every edge.
        Vector2d corners[COLLIDER2D_MAX_PIECE_POINTS];
        const int n = Collider2d_PiecePolygon(out, i, corners, COLLIDER2D_MAX_PIECE_POINTS);
        bool inside = n >= 3;
        for (int c = 0; inside && c < n; c++)
        {
            const Vector2d a = corners[c], b = corners[(c + 1) % n];
            inside = ((b.x - a.x) * (point.y - a.y)) - ((b.y - a.y) * (point.x - a.x)) >= 0.0f;
        }
        *out_covers = *out_covers || inside;
    }
    return built;
}

// Correctness check of the 2D collider: a round hole stays open (no piece covers its centre), a diamond becomes a few
// 4-corner convex pieces rather than the hull, and a checkerboard falls back to the one hull piece. Logs ok or FAILED.
static void CheckCollider2d(void)
{
    static Collider2d collider; // Large: kept off the stack
    const Vector2d centre = {1.6f, 1.6f};
    bool covers = true;
    const bool hole_built = BuildCollider2d(FillRoundHole2d, centre, &collider, &covers);
    const int hole_pieces = collider.piece_count;
    const bool hole_ok = hole_built && !covers;
    const char *hole_kind = (hole_built && collider.pieces[0].shape == PIECE2D_POLYGON) ? "convex" : "box";
    const bool diamond_built = BuildCollider2d(FillDiamond2d, centre, &collider, &covers);
    bool diamond_ok = diamond_built && covers && collider.piece_count >= 2;
    for (int i = 0; diamond_ok && i < collider.piece_count; i++)
    {
        diamond_ok = collider.pieces[i].shape == PIECE2D_POLYGON && collider.pieces[i].count == 4;
    }
    const int diamond_pieces = collider.piece_count;
    const bool checker_ok = BuildCollider2d(FillChecker2d, centre, &collider, &covers) && collider.piece_count == 1;
    BenchPrint("MATTER BENCH: 2D collider check: %s (round hole %d %s pieces, open %s; diamond %d convex pieces; "
               "checkerboard %d piece)\n",
               (hole_ok && diamond_ok && checker_ok) ? "ok" : "FAILED", hole_pieces, hole_kind, hole_ok ? "yes" : "no",
               diamond_pieces, collider.piece_count);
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

// A 3D matter body's collider work after a change, as the game does it: its hull piece (MatterGrid_HullPiece, written to
// *out_piece), then the collision boxes of every chunk brought up to date (only the dirty ones are rebuilt; all of them
// the first time). Returns the number of collision boxes over all chunks, or 0 when the hull cannot be made.
static int Collider3d(MatterGrid *grid, Body3dPiece *out_piece)
{
    if (!MatterGrid_HullPiece(grid, out_piece))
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

// The stages of one break of a body and its rebuild, as the game runs them (world/matter_body.c, matter_entity.c), in ms.
typedef enum BreakStage
{
    STAGE_BREAK,    // MatterBreak_Apply: the hit, the loose cells, the split check (and any split)
    STAGE_TRIM,     // MatterGrid_Trim
    STAGE_COLLIDER, // 3D Collider3d (the hull and the changed chunks' collision boxes), 2D MatterEntity_BuildCollider
    STAGE_MASS,     // Matter_MassProperties
    STAGE_ISLANDS,  // 2D only: the island count before tracing the outline (a full MatterGrid_LabelIslands)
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
            const size_t label_bytes = (size_t)MatterGrid_CellCount(grid) * sizeof(int);
            start = GetTime();
            int *labels = (int *)TryAllocateBytes(label_bytes);
            if (labels)
            {
                MatterGrid_LabelIslands(grid, labels);
                Deallocate((void **)&labels, label_bytes);
            }
            took[STAGE_ISLANDS] = GetTime() - start;
            static Collider2d collider; // Large: kept off the stack
            start = GetTime();
            pieces = MatterEntity_BuildCollider(grid, &collider) ? collider.piece_count : 0;
            took[STAGE_COLLIDER] = GetTime() - start;
        }
        else
        {
            Body3dParams params = {0};
            params.orientation = IDENTITY_QUATERNION;
            start = GetTime();
            pieces = Collider3d(grid, &params.pieces[0]); // The collision boxes, counted as the pieces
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
    BenchPrint("MATTER BENCH: %-14s %-8s break %.2f, trim %.2f, collider %.2f, mass %.2f, islands %.2f, body %.2f, "
               "quads %.2f = %.2f ms a break (slowest %.2f; %d pieces at the end)\n",
               bench->name, label, stage[STAGE_BREAK], stage[STAGE_TRIM], stage[STAGE_COLLIDER], stage[STAGE_MASS],
               stage[STAGE_ISLANDS], stage[STAGE_BODY], stage[STAGE_QUADS], whole, slowest * 1000.0, pieces);
    MatterGrid_Release(id);
}

// Time the collider of a solid grid of the case after BreakRepeatedly: a 3D grid's (Collider3d: the hull and every
// chunk's collision boxes, built once, as the first contact after a load would), a one-deep grid's 2D collider
// (MatterEntity_BuildCollider, the mean of MATTER_BENCH_RUNS builds). Logs the time, the count and what they are
// (collision boxes in 3D; boxes, convex pieces or the one hull in 2D).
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
    static Collider2d collider; // Large: kept off the stack
    Body3dPiece hull;
    int piece_count = 0;
    const char *kind = "none";
    double total = 0.0;
    // The 3D collision boxes are cached once built, so they are timed once.
    const int runs = (grid->dim_z == 1) ? MATTER_BENCH_RUNS : 1;
    for (int run = 0; run < runs; run++)
    {
        const double start = GetTime();
        if (grid->dim_z == 1)
        {
            piece_count = MatterEntity_BuildCollider(grid, &collider) ? collider.piece_count : 0;
        }
        else
        {
            piece_count = Collider3d(grid, &hull);
            kind = "cell boxes";
        }
        total += GetTime() - start;
    }
    if (grid->dim_z == 1 && piece_count > 0)
    {
        kind = (collider.pieces[0].shape == PIECE2D_BOX) ? "boxes" : (piece_count == 1) ? "hull" : "convex";
    }
    char line[64];
    snprintf(line, sizeof line, "collider %s", label);
    BenchPrint("MATTER BENCH: %-14s %-22s %9.3f ms  (%d %s, %d cells left)\n", bench->name, line,
               (total * 1000.0) / runs, piece_count, kind, grid->solid_count);
    MatterGrid_Release(id);
}

// A headless 3D world for the physics checks: a zeroed 2D world as its host (no space: the bodies leave the WALL role
// out of their mask, so only the floor and each other are collided), gravity 9.8 down, a floor of friction 0.6. False
// when memory runs out.
static bool MakeHostWorld(World2d *host)
{
    MemorySet(host, 0, sizeof *host);
    host->height_gravity = 9.8f;
    host->grid_space.object.friction = 0.6f; // The floor's material
    host->grid_space.object.restitution = 0.1f;
    return World3d_AttachToWorld(host);
}

// The settings every body of the physics checks shares: restitution 0.1, friction 0.6, the default flags without the
// WALL role in the mask (the host world has no walls).
static void SetCheckMaterial(Body3dParams *params)
{
    params->restitution = 0.1f;
    params->friction = 0.6f;
    params->has_flags = true;
    params->flags = Body3d_DefaultFlags();
    params->flags.collision_role_mask &= ~ENTITY_ROLE_WALL;
}

// Add the cells `grid_id` to the host's 3D world as a matter body, as MatterBody_Rebuild makes one: its piece from the
// cells, the cells' mass properties (a `mass` of 0 makes it static), placed in place so the grid's frame starts at `at`
// turned by `orientation` (its origin then moved by the centre shift), with a new id carrying the cells as its matter
// component, so the world collides it by its cells. The grid stays the caller's to release. False when it cannot be made.
static bool AddMatterBody(World2d *host, MatterGridId grid_id, Vector3d at, Quaternion3d orientation, float mass)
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
    SetCheckMaterial(&params);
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
    return World3d_AddBody(host->world3d, &made) >= 0;
}

// Add a dynamic body of one piece (a sphere of radius size.x, or a box of half extents `size`) of mass 1 at `at`.
static void AddPlainBody(World2d *host, Body3dShape shape, Vector3d size, Vector3d at)
{
    Body3dParams params = {0};
    params.shape = shape;
    params.half_extents = size;
    params.position = at;
    params.orientation = IDENTITY_QUATERNION;
    params.mass = 1.0f;
    SetCheckMaterial(&params);
    Body3d made;
    if (Body3d_Make(&params, &made))
    {
        World3d_AddBody(host->world3d, &made);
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
    static World2d host;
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
    const Body3d *bodies = (const Body3d *)host.world3d->bodies.items;
    const bool all = slab_added && host.world3d->bodies.count == 5;
    const float z[4] = {all ? bodies[1].position.z : -1.0f, all ? bodies[2].position.z : -1.0f,
                        all ? bodies[3].position.z : -1.0f, all ? bodies[4].position.z : -1.0f};
    const bool ok = all && z[0] < 0.5f && z[1] < 0.5f && fabsf(z[2] - 1.35f) < 0.05f && fabsf(z[3] - 1.32f) < 0.05f;
    BenchPrint("MATTER BENCH: cell collision check: %s (through the holes: ball %.2f, box %.2f; on the slab: ball %.2f, "
               "box %.2f)\n",
               ok ? "ok" : "FAILED", z[0], z[1], z[2], z[3]);
    World3d_Destroy(&host.world3d);
    MatterGrid_Release(slab_id);
}

// Time a pile of 12 bodies settling in a headless 3D world (300 steps, 5 seconds): 3 layers of 2 x 2, each layer turned
// a little and shifted half a body so it lies across the one below. With `ragged`, each body is a 16 x 16 x 8 grid of
// 0.1 cells with 3 craters, as its matter collider (up to BODY3D_MAX_PIECES boxes); otherwise each is one box of the
// same size. The bodies leave the WALL role out of their mask, so only the floor and each other are collided (the host
// world needs no space). Logs the mean and slowest step, the pieces, the contacts and sleepers at the end, and the
// lowest body centre (a check that nothing sank through the floor).
static void TimePile(bool ragged)
{
    static World2d host; // Large: kept off the stack, zeroed for each run
    if (!MakeHostWorld(&host))
    {
        BenchPrint("MATTER BENCH: pile: no memory\n");
        return;
    }
    const MatterPalette palette = MatterPalette_Single(Substance_Default());
    const BenchCase block = {"pile block", 16, 16, 8};
    MatterGridId grids[12] = {MATTER_NO_GRID}; // The matter bodies' cells, released after the world
    int total_boxes = 0;
    for (int n = 0; n < 12; n++)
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
        SetCheckMaterial(&params);
        Body3d body;
        if (Body3d_MakeInPlace(&params, &body))
        {
            World3d_AddBody(host.world3d, &body);
        }
        total_boxes++;
    }
    double total = 0.0, slowest = 0.0;
    const int steps = 300;
    for (int s = 0; s < steps; s++)
    {
        const double start = GetTime();
        World3d_Update(&host, WORLD3D_FIXED_STEP);
        const double took = GetTime() - start;
        total += took;
        slowest = (took > slowest) ? took : slowest;
    }
    const World3d *w = host.world3d;
    const Body3d *bodies = (const Body3d *)w->bodies.items;
    int asleep = 0;
    float lowest = INFINITY;
    for (int i = 0; i < w->bodies.count; i++)
    {
        asleep += bodies[i].asleep ? 1 : 0;
        lowest = fminf(lowest, bodies[i].position.z);
    }
    BenchPrint("MATTER BENCH: pile of %-7s %d bodies, %d boxes: %.3f ms a step (slowest %.3f), %d contacts, %d asleep, "
               "lowest centre %.2f\n",
               ragged ? "matter" : "boxes", w->bodies.count, total_boxes, (total * 1000.0) / steps, slowest * 1000.0,
               w->contacts.count, asleep, lowest);
    World3d_Destroy(&host.world3d);
    for (int n = 0; n < 12; n++)
    {
        MatterGrid_Release(grids[n]);
    }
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
        piece_count = Collider3d(grid, &hull); // The hull and the first build of every chunk's collision boxes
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
    CheckMaterials();
    CheckCollider2d();
    // Colliders of broken matter (the slow path: no axis order fits straight away).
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
    TimePile(true);
    TimePile(false);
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
