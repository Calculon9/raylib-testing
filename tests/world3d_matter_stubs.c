// Stubs of the matter calls that world3d*.c makes, shared by the headless 3D physics tests (world3d_solver_test.c and
// world3d_raypick_test.c). Those tests use plain box, sphere and hull bodies, so no body has a matter component and
// none of these is reached with real data. The matter grid itself is real (matter_grid.c): the world's volume is one.
#include "entities/matter.h"
#include "physics/matter_grid.h"
#include "world/matter_body3d.h"
#include "world/matter_debris.h"
#include "system/frame_profiler.h"

// No body in these tests is matter (world3d_collide.c asks for a body's cells through this).
MatterGrid *Matter_GridOf(EntityId id)
{
    (void)id;
    return NULL;
}

// Plain surface: full grip and bounce, as a body without matter has.
void MatterBody3d_SurfaceAt(const Body3d *body, Vector3d point, float *out_grip, float *out_bounce)
{
    (void)body;
    (void)point;
    if (out_grip)
    {
        *out_grip = 1.0f;
    }
    if (out_bounce)
    {
        *out_bounce = 1.0f;
    }
}

// Nothing is pending.
void MatterDebris_ClearPending(MatterDebrisStore *matter)
{
    (void)matter;
}

// The kind-neutral world calls world3d*.c makes. The tests build a World3d by hand (World3d_InitEngine), so only the
// checked casts are real; creation through the universe is never reached.
#include "world/world3d.h"
World3d *World_As3d(World *world)
{
    return (world && world->kind == WORLD_KIND_3D) ? (World3d *)world : NULL;
}
const World3d *World_AsConst3d(const World *world)
{
    return (world && world->kind == WORLD_KIND_3D) ? (const World3d *)world : NULL;
}
bool World_InitCommon(World *out_world, WorldKind kind, GridSpace2d space_obj, float gravity, struct Universe *universe,
                      EntityId parent_world_id)
{
    (void)out_world; (void)kind; (void)space_obj; (void)gravity; (void)universe; (void)parent_world_id;
    return false;
}
void World_ReleaseCommon(World *world)
{
    (void)world;
}

// The step's profiler phases (world3d.c): the tests measure nothing.
void FrameProfiler_Begin(ProfilePhase phase)
{
    (void)phase;
}
void FrameProfiler_End(ProfilePhase phase)
{
    (void)phase;
}
void FrameProfiler_Add(ProfileCounter counter, long amount)
{
    (void)counter;
    (void)amount;
}
// No fluid catalogue in these tests (its files are not read): a spill's fluid reads as unknown, so it spreads as the
// runniest fluid does (world/fluid_spill.c).
#include "entities/fluid_catalogue.h"
const FluidType *FluidCatalogue_Get(int index)
{
    (void)index;
    return NULL;
}
