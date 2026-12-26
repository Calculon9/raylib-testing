// Unit test of the pure world-trim helpers (include/world/world_growth.h).
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_world_trim; see tools/run_tests.ps1).
// Uses stand-in Cell / Vector2d / Basis2d types (same pattern as world_growth_test.c).
#include <stdio.h>
#include <stdbool.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>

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
// Old dense index -> new dense index after the plan (re-based by the plan's shifts); see world_growth_test.c.
static int WorldGrowth_MapIndex(const GridGrowthPlan *plan, int old_index)
{
    int r = old_index / plan->old_columns;
    int c = old_index % plan->old_columns;
    return (r + plan->shift_rows) * plan->new_columns + (c + plan->shift_cols);
}

#define MAXC 16
typedef struct Grid { int cols, rows, ox, oy; Cell cells[MAXC * MAXC]; } Grid;

// Build a grid from row strings ('#' present, '.' absent); every cell gets a unique tile_type/value.
static void Make(Grid *g, int ox, int oy, int rows, const char *const *pic)
{
    memset(g, 0, sizeof(*g));
    g->rows = rows;
    g->cols = (int)strlen(pic[0]);
    g->ox = ox;
    g->oy = oy;
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < g->cols; c++)
        {
            Cell *cell = &g->cells[r * g->cols + c];
            cell->flags = pic[r][c] == '#' ? CELL_FLAG_PRESENT : CELL_FLAG_NONE;
            if (pic[r][c] == '#') cell->flags |= CELL_FLAG_SOLID;
            cell->tile_type = 100 + r * 20 + c;
            cell->value = 0.5f + (float)(r * 20 + c);
            cell->warp_basis = (Basis2d){(Vector2d){2, 0}, (Vector2d){0, 3}};
            cell->effect.magnitude = (float)(r * 7 + c);
        }
}

// Delete lattice cell then compute the tight rect; returns the helper's bool.
static bool Tight(Grid *g, int lx, int ly, int *x0, int *y0, int *x1, int *y1)
{
    return WorldGrowth_TightPresentRect(g->cells, g->cols, g->rows, g->ox, g->oy, lx, ly, x0, y0, x1, y1);
}

static void Clear(Grid *g, int lx, int ly)
{
    g->cells[(ly - g->oy) * g->cols + (lx - g->ox)].flags = CELL_FLAG_NONE;
}

// Brute-force tight box of present cells (after Clear) for cross-checking.
static bool Brute(const Grid *g, int *x0, int *y0, int *x1, int *y1)
{
    bool any = false;
    for (int r = 0; r < g->rows; r++)
        for (int c = 0; c < g->cols; c++)
            if (g->cells[r * g->cols + c].flags & CELL_FLAG_PRESENT)
            {
                int lx = g->ox + c, ly = g->oy + r;
                if (!any) { *x0 = lx; *x1 = lx + 1; *y0 = ly; *y1 = ly + 1; any = true; }
                else WorldGrowth_RectInclude(x0, y0, x1, y1, lx, ly);
            }
    return any;
}

// Apply a rect through PlanToRect + CopyCells; verifies every surviving cell lands correctly.
static void ApplyAndVerify(Grid *g, int x0, int y0, int x1, int y1, int line)
{
    GridGrowthPlan p;
    GrowthResult res = WorldGrowth_PlanToRect(g->cols, g->rows, g->ox, g->oy, x0, y0, x1, y1, 512, &p);
    if (res == GROWTH_NOT_NEEDED) return;
    if (res != GROWTH_OK) { printf("FAIL line %d: plan result %d\n", line, res); failures++; return; }
    static Cell dst[MAXC * MAXC];
    memset(dst, 0, sizeof(dst));
    WorldGrowth_CopyCells(dst, &p, g->cells);
    CHECK(p.shift_cols == g->ox - x0 && p.shift_rows == g->oy - y0);
    for (int ly = y0; ly < y1; ly++)
        for (int lx = x0; lx < x1; lx++)
        {
            int ni = WorldGrowth_IndexFromLattice(p.new_columns, p.new_rows, p.new_origin_x, p.new_origin_y, lx, ly);
            int oi = WorldGrowth_IndexFromLattice(g->cols, g->rows, g->ox, g->oy, lx, ly);
            CHECK(ni >= 0 && oi >= 0);
            if (ni < 0 || oi < 0) continue;
            CHECK(dst[ni].flags == g->cells[oi].flags);
            CHECK(dst[ni].tile_type == g->cells[oi].tile_type);
            CHECK(dst[ni].value == g->cells[oi].value);
            CHECK(dst[ni].effect.magnitude == g->cells[oi].effect.magnitude);
            CHECK(dst[ni].warp_basis.u.x == 2 && dst[ni].warp_basis.v.y == 3);
            CHECK(WorldGrowth_MapIndex(&p, oi) == ni); // Surviving cells: MapIndex agrees with the lattice mapping.
        }
}

int main(void)
{
    Grid g;
    int x0, y0, x1, y1, bx0, by0, bx1, by1;

    // 1. Full shape: deleting interior cell, corner cell, edge cell.
    const char *full[] = {"####", "####", "####"};
    Make(&g, 0, 0, 3, full);
    CHECK(!WorldGrowth_DeleteMayShrink(4, 3, 0, 0, 1, 1)); // Interior: no scan.
    CHECK(WorldGrowth_DeleteMayShrink(4, 3, 0, 0, 0, 0));
    CHECK(WorldGrowth_DeleteMayShrink(4, 3, 0, 0, 3, 2));
    CHECK(WorldGrowth_DeleteMayShrink(4, 3, 0, 0, 2, 0));
    CHECK(!WorldGrowth_DeleteMayShrink(4, 3, 0, 0, 9, 9)); // Outside the grid.
    CHECK(Tight(&g, 1, 1, &x0, &y0, &x1, &y1) && x0 == 0 && y0 == 0 && x1 == 4 && y1 == 3);
    CHECK(Tight(&g, 0, 0, &x0, &y0, &x1, &y1) && x0 == 0 && y0 == 0 && x1 == 4 && y1 == 3); // Row/col still present.

    // 2. Ragged: right column has a single protruding cell; delete it -> shrink right by one.
    const char *ragged[] = {"###.", "###.", "###."};
    Make(&g, 0, 0, 3, ragged);
    // (3,*) are all absent already (stale margin) so deleting (2,1) on an interior-looking row: not an edge.
    const char *prot[] = {"###.#", "###..", "###.."}; // Lone protrusion at (4,0).
    Make(&g, 0, 0, 3, prot);
    CHECK(Tight(&g, 4, 0, &x0, &y0, &x1, &y1) && x0 == 0 && x1 == 3 && y0 == 0 && y1 == 3); // Column 3 and 4 both go.
    Clear(&g, 4, 0);
    ApplyAndVerify(&g, 0, 0, 3, 3, __LINE__);

    // 3. Trim from each side.
    const char *top[]    = {"#...", "####", "####"};
    const char *bottom[] = {"####", "####", "#..."};
    const char *left[]   = {"#...", "####"};
    Make(&g, 5, -3, 3, top);
    Clear(&g, 5, -3); // delete the lone top cell
    CHECK(Tight(&g, 5, -3, &x0, &y0, &x1, &y1) && y0 == -2 && y1 == 0 && x0 == 5 && x1 == 9);
    Make(&g, 5, -3, 3, top); Clear(&g, 5, -3); ApplyAndVerify(&g, 5, -2, 9, 0, __LINE__);
    Make(&g, -2, 4, 3, bottom);
    CHECK(Tight(&g, -2, 6, &x0, &y0, &x1, &y1) && y0 == 4 && y1 == 6 && x0 == -2 && x1 == 2);
    Make(&g, -2, 4, 3, bottom); Clear(&g, -2, 6); ApplyAndVerify(&g, -2, 4, 2, 6, __LINE__);
    const char *lcol[] = {"####", "#.##", "#.##"}; // Delete whole left column, one cell at a time (hollow edge).
    Make(&g, 0, 0, 3, lcol);
    CHECK(Tight(&g, 0, 0, &x0, &y0, &x1, &y1) && x0 == 0); // Column still has other present cells.
    Clear(&g, 0, 1); Clear(&g, 0, 2); // Simulate earlier deletes (they could not shrink: still a present in (0,0)).
    CHECK(Tight(&g, 0, 0, &x0, &y0, &x1, &y1) && x0 == 1 && x1 == 4 && y0 == 0 && y1 == 3);
    Clear(&g, 0, 0); ApplyAndVerify(&g, 1, 0, 4, 3, __LINE__);
    const char *rcol[] = {"##.#", "##.#", "####"};
    Make(&g, 0, 0, 3, rcol);
    Clear(&g, 3, 2); Clear(&g, 3, 0); // (3,1) then is the lone right-column cell
    CHECK(Tight(&g, 3, 1, &x0, &y0, &x1, &y1) && x1 == 3 && x0 == 0 && y0 == 0 && y1 == 3);
    Clear(&g, 3, 1); ApplyAndVerify(&g, 0, 0, 3, 3, __LINE__);
    Make(&g, 0, 0, 2, left); // "#..." over "####": delete (0,0) -> top row is absent, leaves bottom row.
    Clear(&g, 0, 0);
    CHECK(Tight(&g, 0, 0, &x0, &y0, &x1, &y1) && y0 == 1 && y1 == 2 && x0 == 0 && x1 == 4);

    // 4. Two sides at once: delete the only present cell of both the top row and the right column (corner).
    const char *corner[] = {"..#", "###", "###"}; // (2,0) is a corner AND alone in its row; column 2 has others.
    Make(&g, 0, 0, 3, corner);
    CHECK(Tight(&g, 2, 0, &x0, &y0, &x1, &y1) && y0 == 1 && y1 == 3 && x0 == 0 && x1 == 3);
    const char *corner2[] = {"#..#", "....", "...#"}; // Deleting (3,2) leaves (0,0),(3,0): bottom 2 rows go.
    Make(&g, 0, 0, 3, corner2);
    CHECK(Tight(&g, 3, 2, &x0, &y0, &x1, &y1) && x0 == 0 && x1 == 4 && y0 == 0 && y1 == 1);
    const char *corner3[] = {"#..", "...", "..#"}; // Delete corner (2,2): bottom row and right column both trim.
    Make(&g, 0, 0, 3, corner3);
    CHECK(Tight(&g, 2, 2, &x0, &y0, &x1, &y1) && x0 == 0 && x1 == 1 && y0 == 0 && y1 == 1);
    Clear(&g, 2, 2);
    CHECK(Brute(&g, &bx0, &by0, &bx1, &by1) && bx0 == 0 && bx1 == 1 && by0 == 0 && by1 == 1);
    ApplyAndVerify(&g, 0, 0, 1, 1, __LINE__);

    // 5. Hollow ring: deleting a ring corner does not trim (rows/cols remain present); interior hole stays.
    const char *ring[] = {"###", "#.#", "###"};
    Make(&g, 0, 0, 3, ring);
    CHECK(Tight(&g, 0, 0, &x0, &y0, &x1, &y1) && x0 == 0 && y0 == 0 && x1 == 3 && y1 == 3);
    CHECK(Tight(&g, 1, 0, &x0, &y0, &x1, &y1) && x0 == 0 && y0 == 0 && x1 == 3 && y1 == 3);

    // 6. Single cell: last-cell refusal predicate (helper returns false).
    const char *one[] = {"#"};
    Make(&g, 7, -9, 1, one);
    CHECK(!Tight(&g, 7, -9, &x0, &y0, &x1, &y1));
    const char *two[] = {"##"};
    Make(&g, 0, 0, 1, two);
    CHECK(Tight(&g, 0, 0, &x0, &y0, &x1, &y1) && x0 == 1 && x1 == 2 && y0 == 0 && y1 == 1);
    // Last cell of a world whose bounds are larger than 1x1 (single present cell on the edge).
    const char *lone[] = {"...", "..#"};
    Make(&g, 0, 0, 2, lone);
    CHECK(!Tight(&g, 2, 1, &x0, &y0, &x1, &y1));
    // A delete of an absent/outside cell never reports "empty" through the interior path.
    CHECK(Tight(&g, 9, 9, &x0, &y0, &x1, &y1) && x0 == 0 && x1 == 3);

    // 7. Entity-centre inclusion expands the box (B4).
    const char *ent[] = {"..#", "###", "###"};
    Make(&g, 0, 0, 3, ent);
    CHECK(Tight(&g, 2, 0, &x0, &y0, &x1, &y1) && y0 == 1);
    int ex, ey;
    CHECK(WorldGrowth_LatticeFromLocal(0, 0, 1.5f, 0.25f, &ex, &ey) && ex == 1 && ey == 0);
    WorldGrowth_RectInclude(&x0, &y0, &x1, &y1, ex, ey); // Entity centred in the absent top row.
    CHECK(x0 == 0 && y0 == 0 && x1 == 3 && y1 == 3);
    WorldGrowth_RectInclude(&x0, &y0, &x1, &y1, 1, 1);   // Already inside: unchanged.
    CHECK(x0 == 0 && y0 == 0 && x1 == 3 && y1 == 3);
    // Entity far from the new box on the opposite side with a negative-origin grid.
    Make(&g, -4, -4, 3, ent);
    CHECK(Tight(&g, -2, -4, &x0, &y0, &x1, &y1) && y0 == -3);
    CHECK(WorldGrowth_LatticeFromLocal(-4, -4, -2.5f, -3.9f, &ex, &ey) && ex == -3 && ey == -4);
    WorldGrowth_RectInclude(&x0, &y0, &x1, &y1, ex, ey);
    CHECK(y0 == -4 && x0 == -4 && x1 == -1);

    // 8. Shrink plan: negative shifts, NOT_NEEDED, invalid, cap.
    GridGrowthPlan p;
    CHECK(WorldGrowth_PlanToRect(7, 5, 0, 0, 2, 1, 6, 4, 512, &p) == GROWTH_OK);
    CHECK(p.new_columns == 4 && p.new_rows == 3 && p.new_origin_x == 2 && p.new_origin_y == 1);
    CHECK(p.shift_cols == -2 && p.shift_rows == -1);
    CHECK(WorldGrowth_PlanToRect(7, 5, 0, 0, 0, 0, 7, 5, 512, &p) == GROWTH_NOT_NEEDED);
    CHECK(WorldGrowth_PlanToRect(7, 5, 0, 0, 3, 3, 3, 4, 512, &p) == GROWTH_INVALID_RECT);
    CHECK(WorldGrowth_PlanToRect(7, 5, 0, 0, 3, 3, 2, 4, 512, &p) == GROWTH_INVALID_RECT);
    CHECK(WorldGrowth_PlanToRect(7, 5, 0, 0, 0, 0, 600, 5, 512, &p) == GROWTH_REFUSED_CAP);
    // Negative-origin shrink mapping: surviving cells land at the right index with all fields.
    const char *big[] = {"..#..", ".###.", "#####", ".###.", "..#.."};
    Make(&g, -2, -2, 5, big);
    ApplyAndVerify(&g, -2, -2, 3, 3, __LINE__);   // identity
    ApplyAndVerify(&g, -1, -1, 2, 2, __LINE__);   // trim every side (3x3 centre)
    ApplyAndVerify(&g, 0, -2, 3, 3, __LINE__);    // trim left only
    ApplyAndVerify(&g, -2, 0, 1, 2, __LINE__);    // trim top and right and bottom
    // Dropped cells are really dropped, copied count equals the window.
    {
        static Cell dst[MAXC * MAXC];
        memset(dst, 0, sizeof(dst));
        GridGrowthPlan q;
        CHECK(WorldGrowth_PlanToRect(5, 5, -2, -2, -1, -1, 2, 2, 512, &q) == GROWTH_OK);
        WorldGrowth_CopyCells(dst, &q, g.cells);
        int present = 0;
        for (int k = 0; k < q.new_columns * q.new_rows; k++) present += (dst[k].flags & CELL_FLAG_PRESENT) != 0;
        CHECK(present == 9 - 0); // The 3x3 centre of "big" is all present.
    }

    // 9. Cross-check Tight against brute force for every single-cell delete of several shapes.
    const char *shapes[][4] = {{"####", "####", "####", "####"}, {"#..#", ".##.", ".##.", "#..#"},
                               {"##..", "#...", "....", "...#"}, {"#.#.", ".#.#", "#.#.", ".#.#"}};
    for (int s = 0; s < 4; s++)
    {
        // The shape must be tight for the helper's contract: require the original box to be tight (all four are).
        for (int dl = 0; dl < 16; dl++)
        {
            Make(&g, 3, -5, 4, shapes[s]);
            int lx = 3 + dl % 4, ly = -5 + dl / 4;
            if (!(g.cells[(ly + 5) * 4 + (lx - 3)].flags & CELL_FLAG_PRESENT)) continue;
            bool t = Tight(&g, lx, ly, &x0, &y0, &x1, &y1);
            Clear(&g, lx, ly);
            bool b = Brute(&g, &bx0, &by0, &bx1, &by1);
            CHECK(t == b);
            if (t && b) CHECK(x0 == bx0 && y0 == by0 && x1 == bx1 && y1 == by1);
            if (t && b) ApplyAndVerify(&g, x0, y0, x1, y1, __LINE__);
        }
    }

    // 10. Growth still routes through the generalised planner identically (spot check vs known values).
    CHECK(WorldGrowth_Plan(7, 5, 0, 0, -1, 2, 512, &p) == GROWTH_OK);
    CHECK(p.new_columns == 8 && p.new_origin_x == -1 && p.shift_cols == 1 && p.shift_rows == 0);
    CHECK(WorldGrowth_Plan(512, 5, 0, 0, 512, 2, 512, &p) == GROWTH_REFUSED_CAP);

    printf(failures ? "FAILURES: %d\n" : "ALL PASSED\n", failures);
    return failures ? 1 : 0;
}
