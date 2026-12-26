// Headless test of MatterGrid_RayCast (the cell walk that 3D matter picking uses) against a brute-force reference that
// intersects the ray with every solid cell's box. It also shows why the matter frame test (matter_bench.c,
// FrameTest_CheckPick) must not sample a fixed distance past the hit: a ray that clips the corner of the first cell it
// meets is a correct hit with a chord far shorter than any such distance.
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_matter_grid_raycast; see tools/run_tests.ps1).
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include "physics/matter_grid.h"
#define DIM_X 40
#define DIM_Y 40
#define DIM_Z 20
#define CELL 0.025f
static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); g_fail++; } } while (0)
// A small deterministic generator, so a failure replays exactly.
static uint32_t g_seed = 12345u;
static float Random01(void)
{
    g_seed = (g_seed * 1664525u) + 1013904223u;
    return (float)(g_seed >> 8) / (float)(1u << 24);
}
// A rough block: columns of random height (a blasted top surface) with a few spherical craters cut out of it.
static void FillCraterBlock(MatterGrid *grid)
{
    for (int x = 0; x < DIM_X; x++)
    {
        for (int y = 0; y < DIM_Y; y++)
        {
            const int height = 8 + (int)(Random01() * 8.0f);
            for (int z = 0; z < height; z++)
            {
                MatterGrid_Set(grid, x, y, z, true);
            }
        }
    }
    for (int crater = 0; crater < 6; crater++)
    {
        const float cx = Random01() * DIM_X, cy = Random01() * DIM_Y, cz = 10.0f + (Random01() * 4.0f);
        const float radius = 3.0f + (Random01() * 4.0f);
        for (int x = 0; x < DIM_X; x++)
        {
            for (int y = 0; y < DIM_Y; y++)
            {
                for (int z = 0; z < DIM_Z; z++)
                {
                    const float dx = (float)x - cx, dy = (float)y - cy, dz = (float)z - cz;
                    if ((dx * dx) + (dy * dy) + (dz * dz) < radius * radius)
                    {
                        MatterGrid_Set(grid, x, y, z, false);
                    }
                }
            }
        }
    }
}
// Reference: the smallest t at which the ray (origin and direction in cell units) enters a solid cell's box, over every
// cell. `out_chord` is the length of ray inside that box. False when no cell is entered.
static bool ReferenceRay(const MatterGrid *grid, const float p[3], const float d[3], float *out_t, float *out_chord)
{
    bool found = false;
    float best = INFINITY, chord = 0.0f;
    for (int x = 0; x < DIM_X; x++)
    {
        for (int y = 0; y < DIM_Y; y++)
        {
            for (int z = 0; z < DIM_Z; z++)
            {
                if (!MatterGrid_IsSolid(grid, x, y, z))
                {
                    continue;
                }
                const int cell[3] = {x, y, z};
                float t_in = 0.0f, t_out = INFINITY;
                for (int a = 0; a < 3; a++)
                {
                    const float lo = (float)cell[a], hi = lo + 1.0f;
                    if (fabsf(d[a]) < 1e-9f)
                    {
                        if (p[a] < lo || p[a] > hi)
                        {
                            t_out = -1.0f;
                        }
                        continue;
                    }
                    const float t0 = (lo - p[a]) / d[a], t1 = (hi - p[a]) / d[a];
                    t_in = fmaxf(t_in, fminf(t0, t1));
                    t_out = fminf(t_out, fmaxf(t0, t1));
                }
                if (t_in < t_out && t_in < best)
                {
                    best = t_in;
                    chord = t_out - t_in;
                    found = true;
                }
            }
        }
    }
    *out_t = best;
    *out_chord = chord;
    return found;
}
int main(void)
{
    const Vector3d origin = {-0.5f, -0.5f, -0.25f};
    const MatterGridId id = MatterGrid_Create(DIM_X, DIM_Y, DIM_Z, CELL, origin);
    MatterGrid *grid = MatterGrid_Get(id);
    CHECK(grid != NULL);
    if (!grid)
    {
        return 1;
    }
    FillCraterBlock(grid);
    int rays = 0, hits = 0, mismatches = 0, short_chords = 0;
    for (int i = 0; i < 4000; i++)
    {
        // A ray from above the block, tipped by up to ~6 degrees about each horizontal axis (a block that has been
        // knocked about is no longer square to a vertical pick ray).
        const float tilt_x = (Random01() - 0.5f) * 0.2f, tilt_y = (Random01() - 0.5f) * 0.2f;
        const Vector3d from = {origin.x + (Random01() * DIM_X * CELL), origin.y + (Random01() * DIM_Y * CELL), 1.0f};
        const Vector3d dir = {tilt_x, tilt_y, -1.0f};
        float t = 0.0f;
        const bool engine = MatterGrid_RayCast(grid, from, dir, INFINITY, &t);
        // The same ray in cell units, from cell (0,0,0)'s corner (how MatterGrid_RayCast measures it).
        const float p[3] = {(from.x - origin.x) / CELL, (from.y - origin.y) / CELL, (from.z - origin.z) / CELL};
        const float d[3] = {dir.x / CELL, dir.y / CELL, dir.z / CELL};
        float ref_t = 0.0f, chord = 0.0f;
        const bool ref = ReferenceRay(grid, p, d, &ref_t, &chord);
        rays++;
        hits += engine ? 1 : 0;
        // The hit must agree with the reference. The one allowed difference is a graze so slight (a chord under a
        // ten-thousandth of a cell) that float rounding decides whether the ray enters the cell at all.
        const bool agree = (engine == ref) && (!engine || fabsf(t - ref_t) < 1e-3f);
        if (!agree && !(ref && chord < 1e-4f))
        {
            mismatches++;
            if (mismatches <= 5)
            {
                printf("mismatch: ray %d engine %d t %.5f, reference %d t %.5f chord %.6f\n", i, engine, t, ref, ref_t, chord);
            }
        }
        // A hit whose chord through the first cell is under a quarter cell: a sample a quarter cell past the hit
        // would leave the cell, so a check built on it would call this correct hit a miss.
        short_chords += (ref && chord < 0.25f * CELL) ? 1 : 0; // t is world distance (the direction is near unit)
    }
    printf("matter grid raycast: %d rays, %d hit, %d mismatched with the brute-force reference, %d first-cell chords "
           "under a quarter cell\n",
           rays, hits, mismatches, short_chords);
    CHECK(hits > rays / 2);
    CHECK(mismatches == 0);
    CHECK(short_chords > 0); // The case the frame test's old fixed-distance sample got wrong
    MatterGrid_Release(id);
    MatterGrid_Shutdown();
    printf(g_fail ? "FAILED\n" : "ALL OK\n");
    return g_fail ? 1 : 0;
}
