// Stubs of the matter calls that world3d*.c makes, shared by the headless 3D physics tests (world3d_solver_test.c and
// world3d_raypick_test.c). Those tests use plain box, sphere and hull bodies, so no body has a matter component and
// none of these is reached with real data; the real matter store needs the whole engine.
#include "entities/entity_registry.h"
#include "physics/matter_grid.h"
#include "world/matter_body.h"
#include "world/matter_debris.h"

// No body in these tests has a matter component.
MatterComponent *EntityRegistry_GetMatter(EntityId id)
{
    (void)id;
    return NULL;
}

// No grids are stored.
MatterGrid *MatterGrid_Get(MatterGridId id)
{
    (void)id;
    return NULL;
}

// No collision boxes (never reached without a matter grid).
const MatterCellBox *MatterGrid_ChunkBoxes(MatterGrid *grid, int chunk, int *out_count)
{
    (void)grid;
    (void)chunk;
    if (out_count)
    {
        *out_count = 0;
    }
    return NULL;
}

// A ray never hits matter.
bool MatterGrid_RayCast(const MatterGrid *grid, Vector3d origin, Vector3d direction, float max_t, float *out_t)
{
    (void)grid;
    (void)origin;
    (void)direction;
    (void)max_t;
    (void)out_t;
    return false;
}

// Plain surface: full grip and bounce, as a body without matter has.
void MatterBody_SurfaceAt(const Body3d *body, Vector3d point, float *out_grip, float *out_bounce)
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
