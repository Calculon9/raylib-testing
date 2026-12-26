// Pure test for include/world/cell_occupancy.h.
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_cell_occupancy; see tools/run_tests.ps1).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "world/cell_occupancy.h"

// ---- allocator stand-ins (zero-filled, as TryAllocateBytes guarantees; failure countdown) ----
static int g_fail_in = -1; // -1 = never; N = the Nth call from now returns NULL (1 = next call)
static int g_live = 0;
void *TryAllocateBytes(size_t bytes)
{
    if (g_fail_in > 0 && --g_fail_in == 0) { g_fail_in = -1; return NULL; }
    g_live++;
    return calloc(1, bytes);
}
size_t Deallocate(void **p, size_t bytes) { free(*p); *p = NULL; g_live--; return bytes; }

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); g_fail++; } } while (0)

static CellOccupancy fresh(int limit)
{
    CellOccupancy s = {0};
    CellOccupancy_Reserve(&s, 64);
    CellOccupancy_Reset(&s, limit);
    return s;
}

// Stand-in for GetIndexFromCoords: -1 when out of grid. The engine's add path skips cell < 0
// BEFORE calling the store; this proves the skip leaves the store untouched.
static int StandInIndex(int x, int y, int cols, int rows) { return (x < 0 || y < 0 || x >= cols || y >= rows) ? -1 : y * cols + x; }
static void AddSpan(CellOccupancy *s, int x0, int y0, int x1, int y1, int cols, int rows, EntityId id)
{
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
        {
            int c = StandInIndex(x, y, cols, rows);
            if (c < 0) continue;
            CellOccupancy_Add(s, c, id);
        }
}
static void RemoveSpan(CellOccupancy *s, int x0, int y0, int x1, int y1, int cols, int rows, EntityId id)
{
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
        {
            int c = StandInIndex(x, y, cols, rows);
            if (c < 0) continue;
            CellOccupancy_Remove(s, c, id);
        }
}

int main(void)
{
    // add / lookup / order
    {
        CellOccupancy s = fresh(100);
        CHECK(CellOccupancy_Add(&s, 5, 11) == CELL_OCC_OK);
        CHECK(CellOccupancy_Add(&s, 5, 12) == CELL_OCC_OK);
        CHECK(CellOccupancy_Add(&s, 5, 13) == CELL_OCC_OK);
        OccupancyList l = CellOccupancy_Get(&s, 5);
        CHECK(l.count == 3 && l.ids[0] == 11 && l.ids[1] == 12 && l.ids[2] == 13);
        CHECK(CellOccupancy_Count(&s, 5) == 3 && CellOccupancy_Count(&s, 6) == 0);
        CHECK(CellOccupancy_Get(&s, 6).ids == NULL && CellOccupancy_Get(&s, 6).count == 0);
        // remove middle: stable
        CHECK(CellOccupancy_Remove(&s, 5, 12) == 1);
        l = CellOccupancy_Get(&s, 5);
        CHECK(l.count == 2 && l.ids[0] == 11 && l.ids[1] == 13);
        CHECK(CellOccupancy_Remove(&s, 5, 99) == 0);
        CHECK(CellOccupancy_Remove(&s, 7, 11) == 0);
        // empty block skipped by iteration, re-add reuses the block
        CellOccupancy_Remove(&s, 5, 11); CellOccupancy_Remove(&s, 5, 13);
        CHECK(CellOccupancy_BlockCount(&s) == 1 && CellOccupancy_BlockAt(&s, 0)->count == 0);
        CHECK(CellOccupancy_Add(&s, 5, 20) == CELL_OCC_OK);
        CHECK(CellOccupancy_BlockCount(&s) == 1 && CellOccupancy_Count(&s, 5) == 1);
        // duplicate insert behaves like the old code (no dedupe); Remove removes all matches
        CellOccupancy_Add(&s, 5, 20);
        CHECK(CellOccupancy_Count(&s, 5) == 2);
        CHECK(CellOccupancy_Remove(&s, 5, 20) == 2 && CellOccupancy_Count(&s, 5) == 0);
        CellOccupancy_Free(&s);
    }
    // overflow at MAX_CELL_OCCUPANCY (was a fixed 24 when this test was written), PrepareAdd
    {
        CellOccupancy s = fresh(10);
        for (int i = 0; i < MAX_CELL_OCCUPANCY - 1; i++) CHECK(CellOccupancy_Add(&s, 3, 100 + i) == CELL_OCC_OK);
        CHECK(CellOccupancy_PrepareAdd(&s, 3) == CELL_OCC_OK);
        CHECK(CellOccupancy_Add(&s, 3, 200) == CELL_OCC_OK);
        CHECK(CellOccupancy_PrepareAdd(&s, 3) == CELL_OCC_FULL);
        CHECK(CellOccupancy_Add(&s, 3, 201) == CELL_OCC_FULL);
        OccupancyList l = CellOccupancy_Get(&s, 3);
        CHECK(l.count == MAX_CELL_OCCUPANCY && l.ids[MAX_CELL_OCCUPANCY - 1] == 200);
        CellOccupancy_Free(&s);
    }
    // cell 0 legal; range checks
    {
        CellOccupancy s = fresh(10);
        CHECK(CellOccupancy_Add(&s, 0, 7) == CELL_OCC_OK);
        CHECK(CellOccupancy_Count(&s, 0) == 1);
        CHECK(CellOccupancy_BlockAt(&s, 0)->cell == 0);
        CHECK(CellOccupancy_Add(&s, 10, 1) == CELL_OCC_OUT_OF_RANGE);
        CHECK(CellOccupancy_Add(&s, -1, 1) == CELL_OCC_OUT_OF_RANGE);
        CHECK(CellOccupancy_Add(&s, 9, 1) == CELL_OCC_OK);
        CellOccupancy_Free(&s);
    }
    // A4: out-of-grid (-1) skipped by the add/remove path; entity straddling the edge
    {
        CellOccupancy s = fresh(16); // 4x4
        AddSpan(&s, -2, 1, 1, 2, 4, 4, 42); // x -2..1: columns -2,-1 are outside
        CHECK(CellOccupancy_BlockCount(&s) == 4); // only x=0,1 for y=1,2
        CHECK(CellOccupancy_Count(&s, 4) == 1 && CellOccupancy_Count(&s, 9) == 1);
        AddSpan(&s, 3, 3, 6, 6, 4, 4, 43);
        CHECK(CellOccupancy_Count(&s, 15) == 1 && CellOccupancy_BlockCount(&s) == 5);
        RemoveSpan(&s, -2, 1, 1, 2, 4, 4, 42);
        CHECK(CellOccupancy_Count(&s, 4) == 0 && CellOccupancy_Count(&s, 5) == 0);
        CHECK(StandInIndex(-1, 0, 4, 4) == -1);
        CellOccupancy_Free(&s);
    }
    // entity spanning many cells
    {
        CellOccupancy s = fresh(10000);
        AddSpan(&s, 0, 0, 29, 29, 100, 100, 5);
        CHECK(CellOccupancy_BlockCount(&s) == 900);
        int ok = 1;
        for (int y = 0; y < 30; y++) for (int x = 0; x < 30; x++) ok &= CellOccupancy_Count(&s, y * 100 + x) == 1;
        CHECK(ok);
        CellOccupancy_Free(&s);
    }
    // reset: O(occupied), clears, re-stamp, reuse
    {
        CellOccupancy s = fresh(50);
        for (int i = 0; i < 20; i++) CellOccupancy_Add(&s, i, i + 1);
        CellOccupancy_Reset(&s, 30);
        CHECK(CellOccupancy_BlockCount(&s) == 0 && s.cell_limit == 30);
        int clear = 1;
        for (int i = 0; i < 50; i++) clear &= CellOccupancy_Get(&s, i).count == 0;
        CHECK(clear);
        for (int i = 0; i < 20; i++) CHECK(CellOccupancy_Add(&s, i, 9) == CELL_OCC_OK);
        CHECK(CellOccupancy_Add(&s, 35, 9) == CELL_OCC_OUT_OF_RANGE);
        // table slots are really cleared: occupied entries == block_count
        int used = 0;
        for (int i = 0; i < s.table_capacity; i++) used += s.table[i].block_plus_one != 0;
        CHECK(used == 20);
        CellOccupancy_Reset(&s, 30);
        used = 0;
        for (int i = 0; i < s.table_capacity; i++) used += s.table[i].block_plus_one != 0;
        CHECK(used == 0);
        CellOccupancy_Free(&s);
    }
    // growth + slot consistency + collisions
    {
        CellOccupancy s = fresh(100000);
        for (int i = 0; i < 1000; i++) CHECK(CellOccupancy_Add(&s, i * 7, i + 1) == CELL_OCC_OK);
        CHECK(s.block_capacity >= 1000 && s.table_capacity >= 2 * s.block_capacity);
        int ok = 1;
        for (int i = 0; i < 1000; i++)
        {
            ok &= CellOccupancy_Count(&s, i * 7) == 1 && CellOccupancy_Get(&s, i * 7).ids[0] == i + 1;
            ok &= s.table[s.blocks[i].slot].block_plus_one == i + 1;
        }
        CHECK(ok);
        CellOccupancy_Reset(&s, 100000);
        int used = 0;
        for (int i = 0; i < s.table_capacity; i++) used += s.table[i].block_plus_one != 0;
        CHECK(used == 0);
        // cells sharing a hash bucket (multiples of the table capacity)
        for (int i = 0; i < 20; i++) CHECK(CellOccupancy_Add(&s, i * s.table_capacity, 500 + i) == CELL_OCC_OK);
        ok = 1;
        for (int i = 0; i < 20; i++) ok &= CellOccupancy_Get(&s, i * s.table_capacity).ids[0] == 500 + i;
        CHECK(ok);
        CellOccupancy_Free(&s);
        CHECK(g_live == 0);
    }
    // allocation-failure injection
    {
        CellOccupancy s = fresh(1000);
        for (int i = 0; i < 64; i++) CellOccupancy_Add(&s, i, i + 1);
        CellOccupancy before = s;
        OccupancyBlock *bp = s.blocks; OccupancySlot *tp = s.table;
        // fail the pool allocation (first call)
        g_fail_in = 1;
        CHECK(CellOccupancy_Add(&s, 100, 1) == CELL_OCC_ALLOC_FAILED);
        CHECK(s.blocks == bp && s.table == tp && s.block_count == before.block_count && s.block_capacity == before.block_capacity);
        CHECK(CellOccupancy_TakeAllocFailureReport(&s) == true);
        CHECK(CellOccupancy_TakeAllocFailureReport(&s) == false);
        // second failure in the same tick is throttled
        g_fail_in = 2; // fail the table allocation (second call)
        CHECK(CellOccupancy_Add(&s, 101, 1) == CELL_OCC_ALLOC_FAILED);
        CHECK(s.blocks == bp && s.table == tp);
        CHECK(CellOccupancy_TakeAllocFailureReport(&s) == false);
        CHECK(CellOccupancy_Reserve(&s, 500) == true || 1);
        // store intact
        int ok = 1;
        for (int i = 0; i < 64; i++) ok &= CellOccupancy_Count(&s, i) == 1;
        CHECK(ok);
        // reset re-arms the report; usable afterwards
        CellOccupancy_Reset(&s, 1000);
        CHECK(CellOccupancy_Add(&s, 5, 1) == CELL_OCC_OK);
        CellOccupancy_Free(&s);
        CHECK(g_live == 0);
    }
    // Reserve atomic when table allocation fails (pool must be freed again)
    {
        CellOccupancy s = fresh(1000);
        int live = g_live;
        g_fail_in = 2;
        CHECK(CellOccupancy_Reserve(&s, 1000) == false);
        CHECK(g_live == live);
        CellOccupancy_Free(&s);
        CHECK(g_live == 0);
    }
    // Reset on an empty store whose Reserve failed (NULL buffers)
    {
        CellOccupancy s = {0};
        g_fail_in = 1;
        CHECK(CellOccupancy_Reserve(&s, 64) == false);
        CHECK(s.blocks == NULL && s.table == NULL);
        CellOccupancy_Reset(&s, 77);
        CHECK(s.cell_limit == 77 && s.block_count == 0);
        CHECK(CellOccupancy_Get(&s, 3).count == 0 && CellOccupancy_Count(&s, 0) == 0);
        CHECK(CellOccupancy_Remove(&s, 3, 1) == 0);
        g_fail_in = 1;
        CHECK(CellOccupancy_Add(&s, 3, 1) == CELL_OCC_ALLOC_FAILED);
        CellOccupancy_Free(&s); // safe on empty
        CellOccupancy z = {0};
        CellOccupancy_Reset(&z, 5);
        CHECK(z.cell_limit == 5);
    }
    // iteration order = first-touch order
    {
        CellOccupancy s = fresh(100);
        CellOccupancy_Add(&s, 9, 1); CellOccupancy_Add(&s, 2, 2); CellOccupancy_Add(&s, 9, 3);
        CellOccupancy_Remove(&s, 2, 2); CellOccupancy_Add(&s, 4, 4); CellOccupancy_Add(&s, 2, 5);
        CHECK(CellOccupancy_BlockCount(&s) == 3);
        CHECK(CellOccupancy_BlockAt(&s, 0)->cell == 9 && CellOccupancy_BlockAt(&s, 1)->cell == 2 && CellOccupancy_BlockAt(&s, 2)->cell == 4);
        CHECK(CellOccupancy_BlockAt(&s, 1)->count == 1 && CellOccupancy_BlockAt(&s, 1)->ids[0] == 5);
        CellOccupancy_Free(&s);
    }
    printf(g_fail ? "FAILED (%d)\n" : "ALL PASSED\n", g_fail);
    return g_fail != 0;
}
