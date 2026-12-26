// Unit test for collision_pair_key.h and container_correction.h.
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_pair_key_container; see tools/run_tests.ps1).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "world/collision_pair_key.h"
#include "world/container_correction.h"

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static int cmp_int(const void *a, const void *b) { int x = *(const int *)a, y = *(const int *)b; return (x > y) - (x < y); }

static void TestPairKey(void)
{
    // Realistic ids: 2,000 slots, generations 1..3 (mixed), so the same slot appears at several generations.
    enum { SLOTS = 2000 };
    EntityId ids[SLOTS];
    for (int i = 0; i < SLOTS; i++)
        ids[i] = EntityId_Create((uint32_t)i, 1u + (uint32_t)(i % 3));

    size_t n = (size_t)SLOTS * (SLOTS - 1) / 2;
    int *keys = malloc(n * sizeof(int));
    size_t k = 0;
    for (int i = 0; i < SLOTS; i++)
        for (int j = i + 1; j < SLOTS; j++)
        {
            int a = CollisionPairKey(ids[i], ids[j]);
            CHECK(a == CollisionPairKey(ids[j], ids[i])); // symmetric
            CHECK(a > 0);
            keys[k++] = a;
        }
    qsort(keys, n, sizeof(int), cmp_int);
    size_t dups = 0;
    for (size_t i = 1; i < n; i++)
        if (keys[i] == keys[i - 1]) dups++;
    printf("pairs=%zu duplicate keys=%zu\n", n, dups);
    CHECK(dups == 0);
    free(keys);

    // Generations differ for the same slots: key depends on slot only (live entities never share a slot).
    CHECK(CollisionPairKey(EntityId_Create(5, 1), EntityId_Create(9, 1)) ==
          CollisionPairKey(EntityId_Create(9, 7), EntityId_Create(5, 2)));
    // Extremes fit a positive int; invalid ids give 0.
    int mx = CollisionPairKey(EntityId_Create(32765, 65535), EntityId_Create(32766, 65535));
    CHECK(mx > 0 && mx < (1 << 30));
    CHECK(CollisionPairKey(INVALID_ENTITY_ID, EntityId_Create(1, 1)) == 0);
    CHECK(CollisionPairKey(EntityId_Create(1, 1), INVALID_ENTITY_ID) == 0);
}

static Vector2d V(float x, float y) { return (Vector2d){x, y}; }
static int Near(float a, float b) { return fabsf(a - b) < 1e-5f; }

static void TestContainer(void)
{
    Vector2d gmin = V(0, 0), gmax = V(10, 8);
    ContainerCorrection c;

    // Inside: no change.
    c = ContainerCorrection_Compute(V(2, 2), V(1, 1), V(2.5f, 2.5f), gmin, gmax);
    CHECK(c.depth_x == 0 && c.depth_y == 0 && c.shift.x == 0 && c.shift.y == 0);

    // Floor only, full depth (0.3, not 20%).
    c = ContainerCorrection_Compute(V(2, 7.3f), V(1, 1), V(2.5f, 7.8f), gmin, gmax);
    CHECK(Near(c.depth_y, 0.3f) && c.depth_x == 0 && Near(c.shift.y, -0.3f) && c.shift.x == 0);
    CHECK(c.normal_y.y == -1.0f);

    // Corner (right + floor): both axes corrected.
    c = ContainerCorrection_Compute(V(9.5f, 7.5f), V(1, 1), V(10.0f, 8.0f), gmin, gmax);
    CHECK(Near(c.shift.x, -0.5f) && Near(c.shift.y, -0.5f) && c.normal_x.x == -1.0f);

    // Corner (left + top).
    c = ContainerCorrection_Compute(V(-0.4f, -0.2f), V(1, 1), V(0.1f, 0.3f), gmin, gmax);
    CHECK(Near(c.shift.x, 0.4f) && Near(c.shift.y, 0.2f));

    // Deep penetration: full depth, ends inside.
    c = ContainerCorrection_Compute(V(3, 9.0f), V(1, 1), V(3.5f, 9.5f), gmin, gmax);
    CHECK(Near(c.shift.y, -2.0f));

    // Centre outside the grid: clamped inside (AABB fully beyond the wall).
    c = ContainerCorrection_Compute(V(12, 3), V(1, 1), V(12.5f, 3.5f), gmin, gmax);
    CHECK(Near(c.shift.x, -3.0f)); // full depth puts the AABB flush; centre lands at 9.5 (inside)
    CHECK(Near(12.5f + c.shift.x, 9.5f));

    // Oversized entity (wider than the grid): centre clamped inside, no escape.
    c = ContainerCorrection_Compute(V(-5, 2), V(20, 1), V(5, 2.5f), gmin, gmax);
    CHECK(5.0f + c.shift.x >= 0.0f && 5.0f + c.shift.x <= 10.0f);

    // Non-zero grid origin.
    gmin = V(100, 50); gmax = V(110, 58);
    c = ContainerCorrection_Compute(V(99.6f, 57.5f), V(1, 1), V(100.1f, 58.0f), gmin, gmax);
    CHECK(Near(c.shift.x, 0.4f) && Near(c.shift.y, -0.5f));
    c = ContainerCorrection_Compute(V(102, 52), V(1, 1), V(102.5f, 52.5f), gmin, gmax);
    CHECK(c.shift.x == 0 && c.shift.y == 0);
    // Centre far outside with non-zero origin.
    c = ContainerCorrection_Compute(V(80, 52), V(1, 1), V(80.5f, 52.5f), gmin, gmax);
    CHECK(80.5f + c.shift.x >= 100.0f && 80.5f + c.shift.x <= 110.0f);
}

int main(void)
{
    TestPairKey();
    TestContainer();
    printf(fails ? "FAILED (%d)\n" : "ALL PASSED\n", fails);
    return fails != 0;
}
