// Headless check of the raised-world picking maths (world3d.c): World3d_RayCastGrid, World3d_HitBeats,
// World3d_GroundBlocksHit and the plane maths a raised world's floor point uses. No game, camera or window is involved.
// The ray functions live in world3d_raycast.c. Built and run by CMake/CTest (tests/CMakeLists.txt, target
// test_world3d_raypick; see tools/run_tests.ps1), linking the same 3D physics files as world3d_solver_test.c.
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "physics/body3d.h"
#include "world/world.h"
#include "world/world3d.h"
#include "world/universe.h" // Universe (G_Universe is stubbed here)

// The one grid function world3d.c uses (the real one lives in coordinate_space.c with its many dependencies).
bool Cell_IsPresent(const Space2d *space, int cell_index)
{
    const Cell *cell = (const Cell *)((const char *)space->cells.items + ((size_t)cell_index * space->cells.elem_bytes));
    return (cell->flags & CELL_FLAG_PRESENT) != 0;
}

// ---- Stubs of the registry and universe calls world3d.c makes (the real ones need the whole engine) --------------
// A fake registry: ids 1 .. 63, each with a body location and an "active" flag.
static struct
{
    bool active;
    bool located;
    EntityId world;
    int index;
} s_ids[64];
static int s_released = 0;
Universe G_Universe;
static World3d *s_world_for_lookup = NULL;

EntityId EntityRegistry_AllocateId(void)
{
    for (int i = 1; i < 64; i++)
    {
        if (!s_ids[i].active)
        {
            s_ids[i].active = true;
            s_ids[i].located = false;
            return (EntityId)i;
        }
    }
    return INVALID_ENTITY_ID;
}
void EntityRegistry_ReleaseId(EntityId id)
{
    if (id > 0 && id < 64)
    {
        s_ids[id].active = false;
        s_ids[id].located = false;
        s_released++;
    }
}
bool EntityRegistry_SetBody3dLocation(EntityId id, EntityId world, int index)
{
    if (id <= 0 || id >= 64 || !s_ids[id].active)
    {
        return false;
    }
    s_ids[id].located = true;
    s_ids[id].world = world;
    s_ids[id].index = index;
    return true;
}
PortalComponent *EntityRegistry_GetPortal(EntityId id)
{
    (void)id;
    return NULL; // No components in the headless test
}
void *EntityRegistry_GetComponent(EntityId id, EntityComponentType type)
{
    (void)id;
    (void)type;
    return NULL;
}
void EntityLifecycle_ApplyAttachedComponent(Body2d *entity, EntityComponentType type, const void *data)
{
    (void)entity;
    (void)type;
    (void)data;
}
void EntityLifecycle_ApplyDetachedComponent(Body2d *entity, EntityComponentType type)
{
    (void)entity;
    (void)type;
}
bool EntityRegistry_ClearLocation(EntityId id)
{
    if (id <= 0 || id >= 64 || !s_ids[id].active)
    {
        return false;
    }
    s_ids[id].located = false;
    return true;
}
bool EntityRegistry_GetBody3dLocation(EntityId id, EntityId *world, int *index)
{
    if (id <= 0 || id >= 64 || !s_ids[id].active || !s_ids[id].located)
    {
        return false;
    }
    if (world)
    {
        *world = s_ids[id].world;
    }
    if (index)
    {
        *index = s_ids[id].index;
    }
    return true;
}
World3d *Universe_GetWorld3dById(Universe *u, EntityId id)
{
    (void)u;
    return (s_world_for_lookup && s_world_for_lookup->base.grid_space.object.id == id) ? s_world_for_lookup : NULL;
}

bool Universe_IsWorldVisible(const Universe *u, const World *w)
{
    (void)u;
    (void)w;
    return true;
}
static Cell s_cells[4 * 3];
// A 4 x 3 grid at origin (0, 0): all present; (1, 1) solid (a drawn block); (3, 0) absent (a block to bodies only).
static void MakeGrid(Space2d *space)
{
    memset(s_cells, 0, sizeof s_cells);
    for (int i = 0; i < 12; i++)
    {
        s_cells[i].flags = CELL_FLAG_PRESENT;
    }
    s_cells[(1 * 4) + 1].flags |= CELL_FLAG_SOLID;
    s_cells[3].flags = 0;
    memset(space, 0, sizeof *space);
    space->columns = 4;
    space->rows = 3;
    space->cells.items = s_cells;
    space->cells.elem_bytes = sizeof(Cell);
    space->cells.count = 12;
}
static int s_failures = 0;
static void Check(bool ok, const char *what)
{
    printf("  %s: %s\n", ok ? "ok  " : "FAIL", what);
    s_failures += ok ? 0 : 1;
}
static bool Near(float a, float b)
{
    return fabsf(a - b) < 1e-4f;
}
int main(void)
{
    Space2d space;
    MakeGrid(&space);
    World3dGridHit hit;
    // Straight down onto a floor cell: floor at z = 0, cell (2, 2).
    Ray3d down = {{2.5f, 2.5f, 5.0f}, {0.0f, 0.0f, -1.0f}};
    Check(World3d_RayCastGrid(&space, down, INFINITY, &hit) && Near(hit.t, 5.0f) && hit.col == 2 && hit.row == 2,
          "straight down to the floor names its cell");
    // Straight down onto the block (1, 1): its top at z = 1, so t = 4.
    Ray3d top = {{1.5f, 1.5f, 5.0f}, {0.0f, 0.0f, -1.0f}};
    Check(World3d_RayCastGrid(&space, top, INFINITY, &hit) && Near(hit.t, 4.0f) && hit.col == 1 && hit.row == 1 &&
              Near(hit.point.z, 1.0f),
          "a block top is hit at the block height and names the block");
    // A slanted ray from outside the grid that enters the block (1, 1) through its west wall (x = 1) at z = 0.5.
    Ray3d side = {{-1.0f, 1.5f, 0.5f}, {1.0f, 0.0f, 0.0f}};
    Check(World3d_RayCastGrid(&space, side, INFINITY, &hit) && Near(hit.t, 2.0f) && hit.col == 1 && hit.row == 1,
          "a ray from outside meets the block's side wall and names the block (not the floor cell beside it)");
    // The same ray but above the block: passes over it and misses the floor (parallel to it).
    Ray3d over = {{-1.0f, 1.5f, 1.5f}, {1.0f, 0.0f, 0.0f}};
    Check(!World3d_RayCastGrid(&space, over, INFINITY, &hit), "a level ray above the blocks and parallel to the floor misses");
    // A descending ray that clears the block's wall then lands on the floor behind it: floor cell, not the block.
    Ray3d steep = {{0.0f, 1.5f, 3.5f}, {1.0f, 0.0f, -1.0f}}; // z = 3.5 - x: 1.5 at the block's far edge (above), floor at x = 3.5
    Check(World3d_RayCastGrid(&space, steep, INFINITY, &hit) && Near(hit.t, 3.5f) && hit.col == 3 && hit.row == 1,
          "a ray over the block comes down on the floor cell behind it");
    // Seen from below: the floor is hit from the other side.
    Ray3d below = {{2.5f, 0.5f, -3.0f}, {0.0f, 0.0f, 1.0f}};
    Check(World3d_RayCastGrid(&space, below, INFINITY, &hit) && Near(hit.t, 3.0f) && hit.col == 2 && hit.row == 0,
          "the floor is picked from below too");
    // An absent cell has a floor hit (selectable) but is not a drawn block.
    Ray3d absent = {{3.5f, 0.5f, 5.0f}, {0.0f, 0.0f, -1.0f}};
    Check(World3d_RayCastGrid(&space, absent, INFINITY, &hit) && Near(hit.t, 5.0f) && hit.col == 3 && hit.row == 0,
          "an absent cell is a floor hit, not a block");
    Check(!World3d_IsDrawnBlock(&space, 3, 0) && World3d_IsDrawnBlock(&space, 1, 1) && !World3d_IsDrawnBlock(&space, 0, 0) &&
              !World3d_IsDrawnBlock(&space, -1, 0),
          "World3d_IsDrawnBlock: present and solid only");
    // Misses: beside the grid, behind (pointing away), max_t short of the floor, bad input.
    Ray3d beside = {{9.5f, 1.5f, 5.0f}, {0.0f, 0.0f, -1.0f}};
    Check(!World3d_RayCastGrid(&space, beside, INFINITY, &hit), "straight down beside the grid misses");
    Ray3d away = {{2.5f, 1.5f, 5.0f}, {0.0f, 0.0f, 1.0f}};
    Check(!World3d_RayCastGrid(&space, away, INFINITY, &hit), "a ray pointing away from the floor misses");
    Check(!World3d_RayCastGrid(&space, down, 4.0f, &hit), "max_t short of the floor misses");
    Ray3d zero = {{2.5f, 1.5f, 5.0f}, {0.0f, 0.0f, 0.0f}};
    Check(!World3d_RayCastGrid(&space, zero, INFINITY, &hit) && !World3d_RayCastGrid(NULL, down, INFINITY, &hit),
          "a zero direction and a null space are refused");
    // A z scale arrives through the local ray: a world with scale_z 2 turns a source ray's block top (z = 2) into local 1.
    // Here: local ray = source ray with z halved (origin 5 -> 2.5, direction -1 -> -0.5), t is unchanged (affine).
    Ray3d scaled = {{1.5f, 1.5f, 2.5f}, {0.0f, 0.0f, -0.5f}};
    Check(World3d_RayCastGrid(&space, scaled, INFINITY, &hit) && Near(hit.t, 3.0f) && hit.col == 1 && hit.row == 1,
          "a scaled local ray keeps the source t and hits the block top");
    // Raised world: a world with origin z 3 seen along a slanted ray; the floor-plane point differs from the block-top
    // hit xy. Plane z = 3 for a ray from (0, 0, 10) towards (1, 0, -1): meets at t = 7, x = 7.
    Ray3d slanted = {{0.0f, 0.0f, 10.0f}, {1.0f, 0.0f, -1.0f}};
    float t = 0.0f;
    Check(Ray3d_IntersectPlane(slanted, (Plane3d){{0.0f, 0.0f, 1.0f}, 3.0f}, &t) && Near(t, 7.0f) &&
              Near(Ray3d_PointAt(slanted, t).x, 7.0f),
          "the plane z = origin z meets a slanted ray at the expected point");
    Check(!Ray3d_IntersectPlane((Ray3d){{0, 0, 10}, {1, 0, 0}}, (Plane3d){{0, 0, 1}, 3.0f}, &t),
          "a ray parallel to the floor plane never meets it");
    // Tie-break and ground occlusion.
    Check(World3d_HitBeats(2.0f, 1, 3.0f, 1) && !World3d_HitBeats(3.0f, 1, 2.0f, 1),
          "the smaller t wins");
    Check(World3d_HitBeats(5.0f, 2, 5.0f, 1) && !World3d_HitBeats(5.0f, 1, 5.0f, 2) && World3d_HitBeats(5.0f, 1, 5.0f, 1),
          "equal t: the deeper world wins, equal depth keeps the later");
    Check(World3d_GroundBlocksHit(true, 4.0f, 6.0f, false), "ground met first, outside the footprint: blocks");
    Check(!World3d_GroundBlocksHit(true, 4.0f, 6.0f, true), "ground met first, through the opening: does not block");
    Check(!World3d_GroundBlocksHit(false, 0.0f, 6.0f, false), "no ground hit never blocks");
    Check(!World3d_GroundBlocksHit(true, 6.0f, 6.0f, false), "a z = 0 floor (ground t equals hit t) is never blocked");
    Check(!World3d_GroundBlocksHit(true, 8.0f, 6.0f, false), "ground behind the hit does not block");
    // The piece under a ray (World3d_RayCastPieces, what Target_PickPieceAtPixel uses for a 3D body): of two overlapping
    // pieces the NEAREST wins, whatever the index. Piece 0 is a big box (half 1, top at z = 3 with the body at z = 2); piece
    // 1 a small box standing out of its top (top at z = 3.5).
    {
        Body3dParams compound = {.piece_count = 2, .position = {0.0f, 0.0f, 2.0f}, .orientation = IDENTITY_QUATERNION,
                                 .mass = 1.0f, .restitution = 0.3f, .friction = 0.5f};
        compound.pieces[0] = (Body3dPiece){.shape = BODY3D_SHAPE_BOX, .half_extents = {1.0f, 1.0f, 1.0f},
                                           .offset = {0.0f, 0.0f, 0.0f}, .orientation = IDENTITY_QUATERNION};
        compound.pieces[1] = (Body3dPiece){.shape = BODY3D_SHAPE_BOX, .half_extents = {0.3f, 0.3f, 0.3f},
                                           .offset = {0.0f, 0.0f, 1.2f}, .orientation = IDENTITY_QUATERNION};
        Body3d body;
        float hit_t = 0.0f;
        Check(Body3d_MakeInPlace(&compound, &body), "a two-piece compound body is made");
        Ray3d over_small = {{0.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f}};
        Check(World3d_RayCastPieces(&body, over_small, &hit_t) == 1 && Near(hit_t, 6.5f),
              "a ray over the small piece hits it first (the nearer piece, though piece 0 is under it)");
        Ray3d over_big = {{0.8f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f}};
        Check(World3d_RayCastPieces(&body, over_big, &hit_t) == 0 && Near(hit_t, 7.0f),
              "a ray beside the small piece hits the big one");
        Ray3d beside_both = {{3.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f}};
        Check(World3d_RayCastPieces(&body, beside_both, &hit_t) == -1, "a ray beside every piece misses");

        // The bounds box as the body stands (Body3d_BoundsCorners, projected by the marquee): all 8 corners, moved to
        // the position, then turned a quarter about z so the x and y extents swap.
        Vector3d corners[8];
        Body3d_BoundsCorners(&body, corners);
        Vector3d low = corners[0], high = corners[0];
        for (int i = 1; i < 8; i++)
        {
            low = (Vector3d){fminf(low.x, corners[i].x), fminf(low.y, corners[i].y), fminf(low.z, corners[i].z)};
            high = (Vector3d){fmaxf(high.x, corners[i].x), fmaxf(high.y, corners[i].y), fmaxf(high.z, corners[i].z)};
        }
        Check(Near(low.x, -1.0f) && Near(high.x, 1.0f) && Near(low.y, -1.0f) && Near(high.y, 1.0f) &&
                  Near(high.z, 3.5f),
              "the posed bounds corners span both pieces (z up to the small piece's top)");
        Body3dParams single = {.shape = BODY3D_SHAPE_BOX, .half_extents = {1.0f, 2.0f, 3.0f}, .position = {5.0f, 0.0f, 0.0f},
                               .orientation = Quaternion_FromAxisAngle((Vector3d){0.0f, 0.0f, 1.0f}, PI * 0.5f),
                               .mass = 1.0f, .restitution = 0.3f, .friction = 0.5f};
        Check(Body3d_Make(&single, &body), "a single box body is made");
        Body3d_BoundsCorners(&body, corners);
        low = corners[0];
        high = corners[0];
        for (int i = 1; i < 8; i++)
        {
            low = (Vector3d){fminf(low.x, corners[i].x), fminf(low.y, corners[i].y), fminf(low.z, corners[i].z)};
            high = (Vector3d){fmaxf(high.x, corners[i].x), fmaxf(high.y, corners[i].y), fmaxf(high.z, corners[i].z)};
        }
        Check(Near(low.x, 3.0f) && Near(high.x, 7.0f) && Near(low.y, -1.0f) && Near(high.y, 1.0f) &&
                  Near(low.z, -3.0f) && Near(high.z, 3.0f),
              "a box half (1, 2, 3) turned a quarter about z at x = 5: x 3 .. 7, y -1 .. 1, z -3 .. 3");
    }
    printf("%s (%d failures)\n", s_failures == 0 ? "ALL PASSED" : "FAILED", s_failures);
    return s_failures == 0 ? 0 : 1;
}
