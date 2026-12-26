// Unit test of the pure world-growth helpers (include/world/world_growth.h).
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_world_growth; see tools/run_tests.ps1).
// Uses stand-in Cell / Vector2d / Basis2d types (same pattern as cell_walls_test.c) and a local copy of
// Cell_CopyAuthored (the real one is in coordinate_space.c and lists the same fields).
#include <stdio.h>
#include <stdbool.h>
#include <math.h>
#include <string.h>

typedef struct Vector2d { float x, y; } Vector2d;
typedef struct Basis2d { Vector2d u, v; } Basis2d;
#define IDENTITY_BASIS_2D (Basis2d){(Vector2d){1, 0}, (Vector2d){0, 1}}
typedef enum CellFlags { CELL_FLAG_NONE = 0, CELL_FLAG_SOLID = 1, CELL_FLAG_PRESENT = 16 } CellFlags;
typedef struct CellEffect { int type_flags; float magnitude, duration; } CellEffect;
typedef struct Cell
{
    Vector2d local_origin;
    int object_ids[24];
    int occupancy;
    CellFlags flags;
    CellEffect effect;
    float value;
    Basis2d warp_basis;
    int tile_type;
} Cell;

static void Cell_CopyAuthored(Cell *dst, const Cell *src)
{
    dst->flags = src->flags;
    dst->tile_type = src->tile_type;
    dst->warp_basis = src->warp_basis;
    dst->effect = src->effect;
    dst->value = src->value;
}

#include "world/world_growth.h"

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
// Old dense index -> new dense index after the plan (re-based by the plan's shifts). The engine no longer has this
// helper (WorldGrowth_CopyCells does the mapping), so the test keeps the formula to check the plan's shift fields.
static int WorldGrowth_MapIndex(const GridGrowthPlan *plan, int old_index)
{
    int r = old_index / plan->old_columns;
    int c = old_index % plan->old_columns;
    return (r + plan->shift_rows) * plan->new_columns + (c + plan->shift_cols);
}

// Mirrors GetIndexFromCoords.
static int RefIndex(int columns, int rows, int ox, int oy, float x, float y)
{
    int i = (int)floorf(y - oy), j = (int)floorf(x - ox);
    if (i < 0 || j < 0 || i >= rows || j >= columns) return -1;
    return i * columns + j;
}

static Vector2d ToParent(Vector2d o, Basis2d b, float x, float y)
{
    return (Vector2d){o.x + b.u.x * x + b.v.x * y, o.y + b.u.y * x + b.v.y * y};
}

static void Square(Vector2d q[4], float x0, float y0, float x1, float y1)
{
    q[0] = (Vector2d){x0, y0}; q[1] = (Vector2d){x1, y0}; q[2] = (Vector2d){x1, y1}; q[3] = (Vector2d){x0, y1};
}

int main(void)
{
    GridGrowthPlan p;

    // 1. Four directions on 7x5 at origin (0,0).
    CHECK(WorldGrowth_Plan(7, 5, 0, 0, -1, 2, 512, &p) == GROWTH_OK);
    CHECK(p.new_columns == 8 && p.new_rows == 5 && p.new_origin_x == -1 && p.new_origin_y == 0 && p.shift_cols == 1 && p.shift_rows == 0);
    CHECK(WorldGrowth_Plan(7, 5, 0, 0, 3, -1, 512, &p) == GROWTH_OK);
    CHECK(p.new_columns == 7 && p.new_rows == 6 && p.new_origin_y == -1 && p.shift_rows == 1 && p.shift_cols == 0);
    CHECK(WorldGrowth_Plan(7, 5, 0, 0, 7, 2, 512, &p) == GROWTH_OK);
    CHECK(p.new_columns == 8 && p.new_rows == 5 && p.new_origin_x == 0 && p.shift_cols == 0);
    CHECK(WorldGrowth_Plan(7, 5, 0, 0, 3, 5, 512, &p) == GROWTH_OK);
    CHECK(p.new_columns == 7 && p.new_rows == 6 && p.shift_rows == 0);

    // 2. Diagonal growth as two sequential plans (left then top).
    GridGrowthPlan p1, p2;
    CHECK(WorldGrowth_Plan(7, 5, 0, 0, -1, 0, 512, &p1) == GROWTH_OK);
    CHECK(WorldGrowth_Plan(p1.new_columns, p1.new_rows, p1.new_origin_x, p1.new_origin_y, -1, -1, 512, &p2) == GROWTH_OK);
    CHECK(p2.new_columns == 8 && p2.new_rows == 6 && p2.new_origin_x == -1 && p2.new_origin_y == -1);

    // 3. Cap and not-needed.
    CHECK(WorldGrowth_Plan(511, 5, 0, 0, 511, 2, 512, &p) == GROWTH_OK && p.new_columns == 512);
    CHECK(WorldGrowth_Plan(512, 5, 0, 0, 512, 2, 512, &p) == GROWTH_REFUSED_CAP);
    CHECK(WorldGrowth_Plan(512, 5, 0, 0, -1, 2, 512, &p) == GROWTH_REFUSED_CAP);
    CHECK(WorldGrowth_Plan(7, 511, 0, 0, 3, 511, 512, &p) == GROWTH_OK && p.new_rows == 512);
    CHECK(WorldGrowth_Plan(7, 512, 0, 0, 3, -1, 512, &p) == GROWTH_REFUSED_CAP);
    CHECK(WorldGrowth_Plan(600, 5, 0, 0, 600, 2, 512, &p) == GROWTH_REFUSED_CAP);
    CHECK(WorldGrowth_Plan(600, 5, 0, 0, 3, 2, 512, &p) == GROWTH_NOT_NEEDED);
    CHECK(WorldGrowth_Plan(7, 5, 0, 0, 3, 2, 512, &p) == GROWTH_NOT_NEEDED && p.new_columns == 7 && p.shift_cols == 0);
    CHECK(WorldGrowth_Plan(7, 5, 0, 0, 2000000000, 2, 512, &p) == GROWTH_REFUSED_CAP); // no overflow
    CHECK(WorldGrowth_Plan(7, 5, 0, 0, -2000000000, 2, 512, &p) == GROWTH_REFUSED_CAP);

    // 4. Adjacency.
    Cell grid[35];
    memset(grid, 0, sizeof(grid));
    for (int k = 0; k < 35; k++) grid[k].flags = CELL_FLAG_PRESENT;
    CHECK(WorldGrowth_TouchesPresentCell(grid, 7, 5, 0, 0, -1, 2));   // beside left edge
    CHECK(WorldGrowth_TouchesPresentCell(grid, 7, 5, 0, 0, 7, 4));    // beside right edge
    CHECK(WorldGrowth_TouchesPresentCell(grid, 7, 5, 0, 0, 3, -1));   // above top edge
    CHECK(WorldGrowth_TouchesPresentCell(grid, 7, 5, 0, 0, 3, 5));    // below bottom edge
    CHECK(!WorldGrowth_TouchesPresentCell(grid, 7, 5, 0, 0, -1, -1)); // diagonal corner only
    CHECK(!WorldGrowth_TouchesPresentCell(grid, 7, 5, 0, 0, 8, 2));   // 2 away
    CHECK(!WorldGrowth_TouchesPresentCell(grid, 7, 5, 0, 0, -3, 2));  // far
    grid[2 * 7 + 0].flags = CELL_FLAG_NONE; // hole at the left edge cell (0,2)
    CHECK(!WorldGrowth_TouchesPresentCell(grid, 7, 5, 0, 0, -1, 2));  // neighbour absent
    grid[2 * 7 + 1].flags = CELL_FLAG_PRESENT; // present only beyond the hole
    CHECK(!WorldGrowth_TouchesPresentCell(grid, 7, 5, 0, 0, -1, 2));
    CHECK(!WorldGrowth_TouchesPresentCell(grid, 7, 5, 0, 0, -1, 7));
    grid[2 * 7 + 0].flags = CELL_FLAG_PRESENT;
    CHECK(WorldGrowth_TouchesPresentCell(grid, 7, 5, -5, 0, -6, 2));   // origin offset: left of column -5
    CHECK(!WorldGrowth_TouchesPresentCell(grid, 7, 5, -5, 0, -7, 2));  // two away
    CHECK(WorldGrowth_TouchesPresentCell(grid, 7, 5, -5, 0, 2, 2) == true);   // (2,2) right of last column (1,2)

    // 5. Data preservation after negative growth (3x3, then left and top).
    Cell src[9], dst[5 * 4];
    memset(src, 0, sizeof(src));
    for (int k = 0; k < 9; k++)
    {
        src[k].flags = (CellFlags)(CELL_FLAG_PRESENT | ((k & 1) ? CELL_FLAG_SOLID : 0));
        src[k].tile_type = 10 + k;
        src[k].warp_basis = (Basis2d){(Vector2d){1.0f + k, 0}, (Vector2d){0, 2.0f + k}};
        src[k].effect = (CellEffect){k, 0.5f * k, 1.5f * k};
        src[k].value = 100.0f + k;
        src[k].occupancy = 7;           // transient: must NOT be copied
        src[k].object_ids[0] = 99;
    }
    CHECK(WorldGrowth_Plan(3, 3, 0, 0, -1, 0, 512, &p1) == GROWTH_OK); // 4x3, origin (-1,0)
    CHECK(WorldGrowth_Plan(4, 3, -1, 0, 0, -1, 512, &p2) == GROWTH_OK); // 4x4, origin (-1,-1)
    Cell mid[12], fin[16];
    memset(mid, 0, sizeof(mid));
    memset(fin, 0, sizeof(fin));
    WorldGrowth_CopyCells(mid, &p1, src);
    WorldGrowth_CopyCells(fin, &p2, mid);
    for (int k = 0; k < 9; k++)
    {
        int idx = WorldGrowth_MapIndex(&p2, WorldGrowth_MapIndex(&p1, k));
        CHECK(fin[idx].flags == src[k].flags);
        CHECK(fin[idx].tile_type == src[k].tile_type);
        CHECK(fin[idx].warp_basis.u.x == src[k].warp_basis.u.x && fin[idx].warp_basis.v.y == src[k].warp_basis.v.y);
        CHECK(fin[idx].effect.type_flags == src[k].effect.type_flags && fin[idx].effect.magnitude == src[k].effect.magnitude);
        CHECK(fin[idx].value == src[k].value);
        CHECK(fin[idx].occupancy == 0 && fin[idx].object_ids[0] == 0);
        // Lattice of old cell k is (k%3, k/3); it must land at the same lattice in the final grid.
        CHECK(WorldGrowth_IndexFromLattice(4, 4, -1, -1, k % 3, k / 3) == idx);
    }
    int present_new = 0;
    for (int k = 0; k < 16; k++)
    {
        bool is_old = false;
        for (int o = 0; o < 9; o++) if (WorldGrowth_MapIndex(&p2, WorldGrowth_MapIndex(&p1, o)) == k) is_old = true;
        if (!is_old)
        {
            CHECK(fin[k].flags == CELL_FLAG_NONE);
            CHECK(fin[k].warp_basis.u.x == 1 && fin[k].warp_basis.v.y == 1 && fin[k].warp_basis.u.y == 0);
            present_new++;
        }
    }
    CHECK(present_new == 7);
    (void)dst;

    // 6. Coordinate -> index before/after growth; LatticeFromLocal agrees with the index function.
    {
        int ox = 0, oy = 0, cols = 7, rows = 5;
        CHECK(WorldGrowth_Plan(cols, rows, ox, oy, -1, 0, 512, &p) == GROWTH_OK);
        for (int ly = 0; ly < rows; ly++)
            for (int lx = 0; lx < cols; lx++)
            {
                int before = WorldGrowth_IndexFromLattice(cols, rows, ox, oy, lx, ly);
                int after = WorldGrowth_IndexFromLattice(p.new_columns, p.new_rows, p.new_origin_x, p.new_origin_y, lx, ly);
                CHECK(before >= 0 && after == WorldGrowth_MapIndex(&p, before));
            }
        // Spec example: cell at col 3,row 2 -> index 17 becomes 20 after one column of left growth.
        CHECK(WorldGrowth_IndexFromLattice(7, 5, 0, 0, 3, 2) == 17);
        CHECK(WorldGrowth_IndexFromLattice(8, 5, -1, 0, 3, 2) == 20);
        CHECK(WorldGrowth_MapIndex(&p, 17) == 20);

        float samples[] = {-3.0f, -2.5f, -1.000001f, -1.0f, -0.999999f, -1e-6f, 0.0f, 1e-6f, 0.5f, 0.999999f, 1.0f, 3.5f, 6.999999f, 7.0f, 9.25f};
        int origins[] = {0, -1, -4, 3};
        for (int a = 0; a < 4; a++)
            for (int s = 0; s < 15; s++)
                for (int t = 0; t < 15; t++)
                {
                    int lx, ly;
                    CHECK(WorldGrowth_LatticeFromLocal((float)origins[a], (float)origins[a], samples[s], samples[t], &lx, &ly));
                    int via_lattice = WorldGrowth_IndexFromLattice(7, 5, origins[a], origins[a], lx, ly);
                    int ref = RefIndex(7, 5, origins[a], origins[a], samples[s], samples[t]);
                    CHECK(via_lattice == ref);
                }
    }

    // 7. LatticeFromLocal rejects bad inputs.
    {
        int lx, ly;
        CHECK(!WorldGrowth_LatticeFromLocal(0, 0, NAN, 0, &lx, &ly));
        CHECK(!WorldGrowth_LatticeFromLocal(0, 0, 0, INFINITY, &lx, &ly));
        CHECK(!WorldGrowth_LatticeFromLocal(0, 0, 1e9f, 0, &lx, &ly));
        CHECK(!WorldGrowth_LatticeFromLocal(0, 0, 0, -1e9f, &lx, &ly));
        CHECK(WorldGrowth_IndexFromLattice(7, 5, 0, 0, 2000000000, 0) == -1); // no int overflow
        CHECK(WorldGrowth_IndexFromLattice(7, 5, 2000000000, 0, -2000000000, 0) == -1);
    }

    // 8. Added strip.
    {
        int x0, y0, x1, y1;
        CHECK(WorldGrowth_Plan(7, 5, 0, 0, -1, 2, 512, &p) == GROWTH_OK);
        WorldGrowth_AddedStrip(&p, &x0, &y0, &x1, &y1);
        CHECK(x0 == -1 && x1 == 0 && y0 == 0 && y1 == 5);
        CHECK(WorldGrowth_Plan(7, 5, 0, 0, 7, 2, 512, &p) == GROWTH_OK);
        WorldGrowth_AddedStrip(&p, &x0, &y0, &x1, &y1);
        CHECK(x0 == 7 && x1 == 8 && y0 == 0 && y1 == 5);
        CHECK(WorldGrowth_Plan(7, 5, 0, 0, 3, -1, 512, &p) == GROWTH_OK);
        WorldGrowth_AddedStrip(&p, &x0, &y0, &x1, &y1);
        CHECK(x0 == 0 && x1 == 7 && y0 == -1 && y1 == 0);
        CHECK(WorldGrowth_Plan(7, 5, 0, 0, 3, 5, 512, &p) == GROWTH_OK);
        WorldGrowth_AddedStrip(&p, &x0, &y0, &x1, &y1);
        CHECK(x0 == 0 && x1 == 7 && y0 == 5 && y1 == 6);
        // Both axes grew (arbitrary-target plan): whole new rectangle.
        CHECK(WorldGrowth_Plan(7, 5, 0, 0, -1, -1, 512, &p) == GROWTH_OK);
        WorldGrowth_AddedStrip(&p, &x0, &y0, &x1, &y1);
        CHECK(x0 == -1 && y0 == -1 && x1 == 7 && y1 == 5);
    }

    // 9 / A2. Strict quad overlap.
    {
        Vector2d a[4], b[4];
        Square(a, 0, 0, 1, 1);
        Square(b, 1, 0, 2, 1);
        CHECK(!WorldGrowth_QuadsOverlapStrict(a, b, WORLD_GROWTH_OVERLAP_EPS));      // exact touch
        Square(b, 1.0f - 0.0005f, 0, 2, 1);
        CHECK(!WorldGrowth_QuadsOverlapStrict(a, b, WORLD_GROWTH_OVERLAP_EPS));      // depth 0.0005
        Square(b, 1.0f - 0.002f, 0, 2, 1);
        CHECK(WorldGrowth_QuadsOverlapStrict(a, b, WORLD_GROWTH_OVERLAP_EPS));       // depth 0.002
        Square(b, 3, 0, 4, 1);
        CHECK(!WorldGrowth_QuadsOverlapStrict(a, b, WORLD_GROWTH_OVERLAP_EPS));      // clear separation
        Square(b, 0.5f, 0.5f, 2, 2);
        CHECK(WorldGrowth_QuadsOverlapStrict(a, b, WORLD_GROWTH_OVERLAP_EPS));       // deep overlap
        Square(b, 2, 2, 3, 3);
        CHECK(!WorldGrowth_QuadsOverlapStrict(a, b, WORLD_GROWTH_OVERLAP_EPS));      // diagonal apart
        // Rotated (45 degrees) diamond overlapping a corner of the unit square.
        Vector2d d[4] = {{1.0f, 0.5f}, {1.5f, 1.0f}, {1.0f, 1.5f}, {0.5f, 1.0f}};
        CHECK(WorldGrowth_QuadsOverlapStrict(a, d, WORLD_GROWTH_OVERLAP_EPS));
        // Thin diagonal parallelogram beyond the corner (1,1): its bounding box overlaps the square's, but it
        // is separated along its own edge normal (x+y axis) by 0.1/sqrt(2). Only the skew axis can tell.
        Vector2d skew[4] = {{0.8f, 1.3f}, {1.3f, 0.8f}, {1.4f, 0.9f}, {0.9f, 1.4f}};
        CHECK(!WorldGrowth_QuadsOverlapStrict(a, skew, WORLD_GROWTH_OVERLAP_EPS));
        // Nudge it across the line so it genuinely overlaps by 0.1/sqrt(2) on that axis.
        Vector2d skew_in[4] = {{0.6f, 1.3f}, {1.1f, 0.8f}, {1.2f, 0.9f}, {0.7f, 1.4f}};
        CHECK(WorldGrowth_QuadsOverlapStrict(a, skew_in, WORLD_GROWTH_OVERLAP_EPS));
    }
    // A7. Frame invariants under growth (origin_in_parent and basis are untouched by growth; only
    // grid_origin / local_min move). Identity and sheared bases.
    {
        Vector2d origin = {13.25f, -4.5f};
        Basis2d bases[2] = {IDENTITY_BASIS_2D, {{0.8f, 0.2f}, {0.3f, 0.9f}}};
        for (int bi = 0; bi < 2; bi++)
        {
            Basis2d b = bases[bi];
            Vector2d fixed_local = {3.5f, 2.5f};
            Vector2d before = ToParent(origin, b, fixed_local.x, fixed_local.y);
            // Left then top growth.
            CHECK(WorldGrowth_Plan(7, 5, 0, 0, -1, 2, 512, &p1) == GROWTH_OK);
            CHECK(WorldGrowth_Plan(p1.new_columns, p1.new_rows, p1.new_origin_x, p1.new_origin_y, 3, -1, 512, &p2) == GROWTH_OK);
            Vector2d after = ToParent(origin, b, fixed_local.x, fixed_local.y); // origin/basis not part of the plan
            CHECK(before.x == after.x && before.y == after.y);

            // Frame AABB min before / after left growth (corners of local_min..local_max through the frame).
            #define AABB_MIN(lmin_x, lmin_y, lmax_x, lmax_y, outx, outy) do { \
                Vector2d c0 = ToParent(origin, b, lmin_x, lmin_y), c1 = ToParent(origin, b, lmax_x, lmin_y); \
                Vector2d c2 = ToParent(origin, b, lmax_x, lmax_y), c3 = ToParent(origin, b, lmin_x, lmax_y); \
                outx = fminf(fminf(c0.x, c1.x), fminf(c2.x, c3.x)); outy = fminf(fminf(c0.y, c1.y), fminf(c2.y, c3.y)); } while (0)
            float bx0, by0, bx1, by1, tx1, ty1;
            AABB_MIN(0, 0, 7, 5, bx0, by0);
            AABB_MIN(p1.new_origin_x, p1.new_origin_y, p1.new_origin_x + p1.new_columns, p1.new_origin_y + p1.new_rows, bx1, by1);
            AABB_MIN(p2.new_origin_x, p2.new_origin_y, p2.new_origin_x + p2.new_columns, p2.new_origin_y + p2.new_rows, tx1, ty1);
            if (bi == 0)
            {
                CHECK(fabsf((bx1 - bx0) - (-b.u.x)) < 1e-6f && fabsf(by1 - by0) < 1e-6f);   // left growth: min moves by exactly -u
                CHECK(fabsf((ty1 - by1) - (-b.v.y)) < 1e-6f && fabsf(tx1 - bx1) < 1e-6f);   // top growth: min moves by exactly -v
            }
            else
            {
                // Sheared: the min corner is the grid_origin corner shifted by -u / -v respectively.
                Vector2d o0 = ToParent(origin, b, 0, 0), o1 = ToParent(origin, b, -1, 0), o2 = ToParent(origin, b, -1, -1);
                CHECK(fabsf((o1.x - o0.x) + b.u.x) < 1e-6f && fabsf((o1.y - o0.y) + b.u.y) < 1e-6f);
                CHECK(fabsf((o2.x - o1.x) + b.v.x) < 1e-6f && fabsf((o2.y - o1.y) + b.v.y) < 1e-6f);
            }
        }
    }

    if (failures == 0) printf("ALL PASSED\n");
    else printf("%d FAILURE(S)\n", failures);
    return failures != 0;
}
