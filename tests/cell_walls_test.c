// Unit test for include/world/cell_walls.h (pure grid logic).
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_cell_walls; see tools/run_tests.ps1).
#include <stdio.h>
#include <math.h>

// Minimal stand-ins for the engine types the header needs.
typedef enum CellFlags { CELL_FLAG_NONE = 0, CELL_FLAG_SOLID = 1, CELL_FLAG_PRESENT = 16 } CellFlags;
typedef struct Cell { CellFlags flags; } Cell;
typedef struct { float x, y; } Vector2d;
typedef struct { int columns, rows; Vector2d grid_origin; } Space2d;

#include "world/cell_walls.h"

// Mirror of GetIndexFromCoords (same convention) + Space_IsPointInPresentCell semantics.
static int IndexFromCoords(const Space2d *s, Vector2d p)
{
    int i = (int)floorf(p.y - s->grid_origin.y);
    int j = (int)floorf(p.x - s->grid_origin.x);
    if (i < 0 || j < 0 || i >= s->rows || j >= s->columns) return -1;
    return i * s->columns + j;
}
static int PointInPresent(const Space2d *s, const Cell *c, Vector2d p)
{
    int idx = IndexFromCoords(s, p);
    return idx >= 0 && (c[idx].flags & CELL_FLAG_PRESENT);
}

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

int main(void)
{
    // Blocked predicate: out-of-grid, absent, present, present+SOLID.
    Cell one[4] = {{CELL_FLAG_PRESENT}, {CELL_FLAG_NONE}, {CELL_FLAG_PRESENT | CELL_FLAG_SOLID}, {CELL_FLAG_SOLID}};
    CHECK(CellWalls_IsBlocked(one, 2, 2, -1, 0));
    CHECK(CellWalls_IsBlocked(one, 2, 2, 0, 2));
    CHECK(!CellWalls_IsBlocked(one, 2, 2, 0, 0));  // present
    CHECK(CellWalls_IsBlocked(one, 2, 2, 1, 0));   // absent
    CHECK(CellWalls_IsBlocked(one, 2, 2, 0, 1));   // present+solid
    CHECK(CellWalls_IsBlocked(one, 2, 2, 1, 1));   // absent with stale SOLID bit

    // 3x3 grid with centre hole.
    Cell g[9];
    for (int i = 0; i < 9; i++) g[i].flags = CELL_FLAG_PRESENT;
    g[4].flags = CELL_FLAG_NONE;
    Space2d s3 = {3, 3, {0, 0}};
    CHECK(CellWalls_IsBlocked(g, 3, 3, 1, 1));
    CHECK(!CellWalls_IsBlocked(g, 3, 3, 0, 0));
    CHECK(!PointInPresent(&s3, g, (Vector2d){1.5f, 1.5f}) );
    CHECK(PointInPresent(&s3, g, (Vector2d){0.5f, 0.5f}));
    CHECK(!PointInPresent(&s3, g, (Vector2d){3.5f, 0.5f})); // out of grid
    CHECK(!PointInPresent(&s3, g, (Vector2d){-0.1f, 0.5f}));
    // Non-zero grid origin follows the same convention.
    Space2d so = {3, 3, {10, 20}};
    CHECK(PointInPresent(&so, g, (Vector2d){10.5f, 20.5f}));
    CHECK(!PointInPresent(&so, g, (Vector2d){11.5f, 21.5f}));
    CHECK(!PointInPresent(&so, g, (Vector2d){0.5f, 0.5f}));

    // Ring search from the hole centre: nearest open cell, ties row-major -> (1,0) first.
    int c, r;
    CHECK(CellWalls_FindNearestOpen(g, 3, 3, 1, 1, &c, &r));
    CHECK(c == 1 && r == 0);

    // L-shape: remove the top-right 2x2 of a 4x4 grid.
    Cell l[16];
    for (int i = 0; i < 16; i++) l[i].flags = CELL_FLAG_PRESENT;
    l[0 * 4 + 2].flags = l[0 * 4 + 3].flags = l[1 * 4 + 2].flags = l[1 * 4 + 3].flags = CELL_FLAG_NONE;
    CHECK(!CellWalls_IsBlocked(l, 4, 4, 1, 1));
    CHECK(CellWalls_IsBlocked(l, 4, 4, 2, 1));
    CHECK(CellWalls_IsBlocked(l, 4, 4, 3, 0));
    CHECK(!CellWalls_IsBlocked(l, 4, 4, 3, 2));
    // From inside the 2x2 hole at (3,0): nearest open is (1,0)? ring1 covers (2..4,0..1) -> none;
    // ring2 holds (1,0),(1,1),(1,2),(2,2),(3,2) etc. Best squared distance: (3,2)=4,(2,2)=5,(1,0)=4.
    // Tie on 4 between (1,0) [row 0] and (3,2) [row 2] -> row-major first = (1,0).
    CHECK(CellWalls_FindNearestOpen(l, 4, 4, 3, 0, &c, &r));
    CHECK(c == 1 && r == 0);

    // Larger hole: 5x5 with a 3x3 hole; from the hole centre the ring-2 result is on the border.
    Cell b[25];
    for (int i = 0; i < 25; i++) b[i].flags = CELL_FLAG_PRESENT;
    for (int y = 1; y <= 3; y++) for (int x = 1; x <= 3; x++) b[y * 5 + x].flags = CELL_FLAG_NONE;
    CHECK(CellWalls_FindNearestOpen(b, 5, 5, 2, 2, &c, &r));
    CHECK(c == 2 && r == 0);

    // A SOLID present cell is not an open target.
    Cell sd[3] = {{CELL_FLAG_PRESENT | CELL_FLAG_SOLID}, {CELL_FLAG_NONE}, {CELL_FLAG_PRESENT}};
    CHECK(CellWalls_FindNearestOpen(sd, 3, 1, 1, 0, &c, &r));
    CHECK(c == 2 && r == 0);

    // No present cell at all.
    Cell none[4] = {{CELL_FLAG_NONE}, {CELL_FLAG_NONE}, {CELL_FLAG_NONE}, {CELL_FLAG_NONE}};
    CHECK(!CellWalls_FindNearestOpen(none, 2, 2, 0, 0, &c, &r));
    CHECK(!CellWalls_FindNearestOpen(NULL, 2, 2, 0, 0, &c, &r));

    if (failures == 0) printf("ALL PASS\n");
    return failures ? 1 : 0;
}
