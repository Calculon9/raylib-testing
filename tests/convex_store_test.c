// Shared convex store check: sizes, de-duplication, collection keeping marked solids and freeing the rest, slot reuse.
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_convex_store; see tools/run_tests.ps1).
#include <stdio.h>
#include <string.h>
#include "physics/body3d.h"

static int s_failures = 0;
#define CHECK(cond)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(cond))                                                                                                   \
        {                                                                                                              \
            printf("FAIL line %d: %s\n", __LINE__, #cond);                                                             \
            s_failures++;                                                                                              \
        }                                                                                                              \
    } while (0)

// A cube of half size h (8 corners).
static Body3dConvexId Cube(float h)
{
    Vector3d corners[8];
    for (int i = 0; i < 8; i++)
    {
        corners[i] = (Vector3d){(i & 1) ? h : -h, (i & 2) ? h : -h, (i & 4) ? h : -h};
    }
    return Body3dConvex_FromPoints(corners, 8);
}

int main(void)
{
    printf("sizeof Body3d %zu, Body3dPiece %zu, Body3dParams %zu, Body3dConvex %zu\n", sizeof(Body3d),
           sizeof(Body3dPiece), sizeof(Body3dParams), sizeof(Body3dConvex));

    // The same corners give the same solid; different ones another.
    Body3dConvexId a = Cube(0.5f);
    Body3dConvexId b = Cube(0.5f);
    Body3dConvexId c = Cube(1.0f);
    CHECK(a != BODY3D_NO_CONVEX && a == b && c != a);
    CHECK(Body3dConvex_Count() == 2);
    CHECK(Body3dConvex_Get(a)->point_count == 8 && Body3dConvex_Get(a)->face_count == 6);

    // Flat or too few corners make none.
    const Vector3d flat[4] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}};
    CHECK(Body3dConvex_FromPoints(flat, 4) == BODY3D_NO_CONVEX);
    CHECK(Body3dConvex_FromPoints(flat, 3) == BODY3D_NO_CONVEX);

    // A body made of a convex piece shares a centred solid.
    Body3dParams p = {.piece_count = 1, .orientation = IDENTITY_QUATERNION, .mass = 1.0f};
    p.pieces[0] = (Body3dPiece){.shape = BODY3D_SHAPE_CONVEX, .orientation = IDENTITY_QUATERNION, .convex = a};
    Body3d body;
    CHECK(Body3d_Make(&p, &body) && body.pieces[0].convex == a); // Already centred: the same solid

    // Many edits' solids, then a collection keeping only the cube in use: the others go, the kept one stays readable.
    for (int i = 0; i < 300; i++)
    {
        Cube(0.6f + (float)i * 0.01f);
    }
    CHECK(Body3dConvex_WantsCollect());
    Body3dConvex_BeginCollect();
    Body3dConvex_Mark(body.pieces[0].convex);
    Body3dConvex_EndCollect();
    CHECK(Body3dConvex_Count() == 1);
    CHECK(Body3dConvex_Get(a) && Body3dConvex_Get(a)->point_count == 8);
    CHECK(Body3dConvex_Get(c) == NULL);
    // Found again after the collection (the table was rebuilt), and freed slots are reused.
    CHECK(Cube(0.5f) == a);
    Body3dConvexId d = Cube(2.0f);
    CHECK(d != BODY3D_NO_CONVEX && d != a && Body3dConvex_Count() == 2 && (int)d <= 2);

    Body3dConvex_Shutdown();
    CHECK(Body3dConvex_Count() == 0 && Body3dConvex_Get(a) == NULL);
    printf(s_failures == 0 ? "store test: all passed\n" : "store test: %d failed\n", s_failures);
    return s_failures != 0;
}
