// Gear meshing check (GearSystem_Update / GearSystem_AreMeshed): which gears mesh, the pair rule the 2D physics reads
// to skip contact between meshed gears, and the drive at the tooth ratio. The entity registry is stubbed (the gear
// components live in a table here), so no world, window or registry is needed.
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_gear_mesh; see tools/run_tests.ps1).
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "entities/gear.h"
#include "system/entities/gear_system.h"
#include "world/world2d.h"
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
//----------------------------------------------------------------------------------
// Registry stub: entity id k (1-based) has gear component s_gears[k - 1] while s_has_gear[k - 1] is set.
//----------------------------------------------------------------------------------
#define TEST_BODIES 4
static GearComponent s_gears[TEST_BODIES];
static bool s_has_gear[TEST_BODIES];
// The stubbed registry lookup gear_system.c calls.
GearComponent *EntityRegistry_GetGear(EntityId entity_id)
{
    const int index = (int)entity_id - 1;
    return (index >= 0 && index < TEST_BODIES && s_has_gear[index]) ? &s_gears[index] : NULL;
}
// A gear body of `teeth` teeth and outer radius 0.5 at `position`, its component (module 0.1) in the table.
static Body2d MakeGear(EntityId id, int teeth, Vector2d position, bool is_driver, float spin)
{
    Body2d body = {0};
    body.id = id;
    body.anchor_position = position;
    body.angular_velocity = spin;
    body.surface.surface_vectors = CreateVertices_Gear(teeth, 0.5f, 0.5f);
    // The fields GearComponent_Initialise sets that the gear system reads (gear.c itself needs the whole body module).
    s_gears[id - 1] = (GearComponent){.tooth_count = teeth, .module = 0.1f, .is_driver = is_driver, .rotation_sign = 1};
    s_has_gear[id - 1] = true;
    return body;
}
int main(void)
{
    // Body 1 drives (12 teeth, 2 rad/s); body 2 (18 teeth) sits where the teeth reach into each other (tip radii sum to
    // 1.0, root radii to 0.78); body 3 (12 teeth) sits too far from both; body 4 is a plain body.
    Body2d bodies[TEST_BODIES];
    bodies[0] = MakeGear(1, 12, (Vector2d){0.0f, 0.0f}, true, 2.0f);
    bodies[1] = MakeGear(2, 18, (Vector2d){0.9f, 0.0f}, false, 0.0f);
    bodies[2] = MakeGear(3, 12, (Vector2d){0.0f, 3.0f}, false, 0.5f);
    bodies[3] = (Body2d){.id = 4, .anchor_position = {0.5f, 0.0f}};
    World2d world;
    memset(&world, 0, sizeof world);
    world.bodies.items = bodies;
    world.bodies.count = TEST_BODIES;
    GearSystem_Update(&world);
    // Engaged both ways; the far gear and the plain body are not.
    CHECK(GearSystem_AreMeshed(1, 2) && GearSystem_AreMeshed(2, 1));
    CHECK(!GearSystem_AreMeshed(1, 3) && !GearSystem_AreMeshed(3, 1) && !GearSystem_AreMeshed(2, 3));
    CHECK(!GearSystem_AreMeshed(1, 4) && !GearSystem_AreMeshed(4, 1));
    // The driven gear turns the other way at the tooth ratio (12 / 18); the unmeshed one keeps its own spin.
    CHECK(fabsf(bodies[1].angular_velocity - (-2.0f * 12.0f / 18.0f)) < 1e-5f);
    CHECK(s_gears[1].rotation_sign == -1);
    CHECK(fabsf(bodies[2].angular_velocity - 0.5f) < 1e-5f);
    // Hubs overlapping (centres closer than the summed root radii): jammed, not meshed, so they collide as bodies.
    bodies[1].anchor_position = (Vector2d){0.5f, 0.0f};
    GearSystem_Update(&world);
    CHECK(!GearSystem_AreMeshed(1, 2));
    // Moved apart past the teeth's reach: no longer meshed (partners are rebuilt every frame).
    bodies[1].anchor_position = (Vector2d){1.2f, 0.0f};
    GearSystem_Update(&world);
    CHECK(!GearSystem_AreMeshed(1, 2) && s_gears[0].mesh_partner_count == 0);
    // Different modules never mesh.
    bodies[1].anchor_position = (Vector2d){0.9f, 0.0f};
    s_gears[1].module = 0.2f;
    GearSystem_Update(&world);
    CHECK(!GearSystem_AreMeshed(1, 2));
    for (int i = 0; i < 3; i++)
    {
        ClearLArray(&bodies[i].surface.surface_vectors);
    }
    if (s_failures == 0)
    {
        printf("gear mesh: all checks passed\n");
        return 0;
    }
    printf("gear mesh: %d check(s) failed\n", s_failures);
    return 1;
}
