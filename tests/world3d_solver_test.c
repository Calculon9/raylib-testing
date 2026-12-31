// Headless check of the 3D solver (world3d.c): builds a World3d grid by hand, adds bodies, steps and reports.
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_world3d_solver; see tools/run_tests.ps1). It links
// only the 3D physics files (world3d.c, world3d_collide.c, world3d_solver.c, world3d_raycast.c, body3d.c, body3d_convex.c) and their
// small dependencies; the registry, universe and matter calls are stubbed (here and in world3d_matter_stubs.c).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "physics/body3d.h"
#include "world/world.h"
#include "world/world3d.h"
#include "world/fluid_spill.h" // Section 19
#include "world/universe.h" // Universe (G_Universe is stubbed here)

// World3d_Destroy frees the world's grid cells, but these tests point the grid at a static array: detach it first.
static void TestDestroyWorld(World3d *world)
{
    world->base.grid_space.space.cells.items = NULL;
    world->base.grid_space.space.cells.count = 0;
    World3d_Destroy(world);
}
#define World3d_Destroy TestDestroyWorld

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

static Cell s_cells[12 * 12];

// A 12 x 12 world, all cells present, with solid cells down column 8 (rows 2..9 except 6).
static void MakeWorld(World3d *world)
{
    memset(world, 0, sizeof *world);
    memset(s_cells, 0, sizeof s_cells);
    for (int i = 0; i < 144; i++)
    {
        s_cells[i].flags = CELL_FLAG_PRESENT;
    }
    for (int row = 2; row < 10; row++)
    {
        if (row != 6)
        {
            s_cells[(row * 12) + 8].flags |= CELL_FLAG_SOLID;
        }
    }
    Space2d *space = &world->base.grid_space.space;
    space->columns = 12;
    space->rows = 12;
    space->cells.items = s_cells;
    space->cells.elem_bytes = sizeof(Cell);
    space->cells.count = 144;
    world->base.grid_space.object.restitution = 0.4f;
    world->base.grid_space.object.friction = 0.5f;
    world->base.height_gravity = 9.8f;
    World3d_InitEngine(world);
}

// Add a body (a sphere when half.y is 0).
static int Add(World3d *world, Vector3d position, Vector3d half, Quaternion3d q, Vector3d velocity, Vector3d spin)
{
    Body3dParams p = {.shape = half.y > 0.0f ? BODY3D_SHAPE_BOX : BODY3D_SHAPE_SPHERE, .half_extents = half,
                      .position = position, .orientation = q, .linear_velocity = velocity, .angular_velocity = spin,
                      .mass = 1.0f, .restitution = 0.3f, .friction = 0.5f};
    Body3d body;
    if (!Body3d_Make(&p, &body))
    {
        printf("  Body3d_Make refused a body\n");
        return -1;
    }
    return World3d_AddBody(world, &body);
}

// Add a compound body of `count` box pieces (half extents and offsets) at `position` (Body3d_MakeInPlace: the pieces
// land where the offsets put them), of mass `mass` (0 = static).
static int AddBoxes(World3d *world, Vector3d position, const Vector3d *halves, const Vector3d *offsets, int count, float mass)
{
    Body3dParams p = {.piece_count = count, .position = position, .orientation = IDENTITY_QUATERNION, .mass = mass,
                      .restitution = 0.3f, .friction = 0.5f};
    for (int i = 0; i < count; i++)
    {
        p.pieces[i] = (Body3dPiece){.shape = BODY3D_SHAPE_BOX, .half_extents = halves[i], .offset = offsets[i],
                                    .orientation = IDENTITY_QUATERNION};
    }
    Body3d body;
    if (!Body3d_MakeInPlace(&p, &body))
    {
        printf("  Body3d_MakeInPlace refused a compound\n");
        return -1;
    }
    return World3d_AddBody(world, &body);
}

// The shared solid id with corner i moved to p (a new solid from the edited corners, as the editor makes one).
static Body3dConvexId WithCorner(Body3dConvexId id, int i, Vector3d p)
{
    const Body3dConvex *solid = Body3dConvex_Get(id);
    Vector3d corners[BODY3D_MAX_CONVEX_POINTS];
    for (int k = 0; k < solid->point_count; k++)
    {
        corners[k] = solid->points[k];
    }
    corners[i] = p;
    return Body3dConvex_FromPoints(corners, solid->point_count);
}

// A convex piece params of `count` corners at `position` (Body3d_MakeInPlace: the corners land where they are given,
// measured from `position`), of mass `mass` (0 = static).
static Body3dParams ConvexParams(Vector3d position, const Vector3d *corners, int count, float mass)
{
    Body3dParams p = {.piece_count = 1, .position = position, .orientation = IDENTITY_QUATERNION, .mass = mass,
                      .restitution = 0.3f, .friction = 0.5f};
    p.pieces[0] = (Body3dPiece){.shape = BODY3D_SHAPE_CONVEX, .orientation = IDENTITY_QUATERNION};
    p.pieces[0].convex = Body3dConvex_FromPoints(corners, count); // The shared solid (body3d.h)
    return p;
}

// Run `seconds` of simulation in 60 Hz frames.
static void Run(World3d *world, float seconds)
{
    for (int f = 0; f < (int)(seconds * 60.0f); f++)
    {
        World3d_Update(world, 1.0f / 60.0f + 1e-6f);
    }
}

// The angle (degrees) between a box's nearest own axis and straight up (0 = lying flat on a face).
static float TiltDegrees(const Body3d *b)
{
    Basis3d r = Quaternion_ToBasis(b->orientation);
    float best = fmaxf(fabsf(r.basis_u.z), fmaxf(fabsf(r.basis_v.z), fabsf(r.basis_w.z)));
    return acosf(fminf(best, 1.0f)) * 57.29578f;
}

static void Report(const char *label, const Body3d *b)
{
    printf("  %-14s pos (%6.3f %6.3f %6.3f) speed %.4f spin %.4f tilt %.2f deg\n", label, b->position.x, b->position.y,
           b->position.z, VectorMagnitude_3d(b->linear_velocity), VectorMagnitude_3d(b->angular_velocity),
           b->pieces[0].shape == BODY3D_SHAPE_BOX ? TiltDegrees(b) : 0.0f);
}

int main(void)
{
    World3d world;
    const Vector3d still = {0, 0, 0};
    const Vector3d cube = {0.4f, 0.4f, 0.4f};

    printf("1. Sphere r 0.3 dropped from z 2 (expect rest at z ~0.3 - slop):\n");
    MakeWorld(&world);
    Add(&world, (Vector3d){2, 2, 2}, (Vector3d){0.3f, 0, 0}, IDENTITY_QUATERNION, still, still);
    Run(&world, 4.0f);
    Report("sphere", &World3d_Bodies(&world)[0]);
    World3d_Destroy(&world);

    printf("2. Stack of 4 cubes (half 0.4), 6 s (expect z ~0.4, 1.2, 2.0, 2.8, x y ~3):\n");
    MakeWorld(&world);
    if (getenv("K"))
    {
        world.config.velocity_iterations = atoi(getenv("K"));
    }
    for (int k = 0; k < 4; k++)
    {
        Add(&world, (Vector3d){3, 3, 0.45f + 0.85f * k}, cube, IDENTITY_QUATERNION, still, still);
    }
    for (int f = 0; f < 360; f++)
    {
        World3d_Update(&world, 1.0f / 60.0f + 1e-6f);
        if (f % 60 == 59)
        {
            printf("  t %.0f s: contacts %d, warm hits %d, top speed %.4f\n", (f + 1) / 60.0f, world.contacts.count,
                   world.warm_hits, VectorMagnitude_3d(World3d_Bodies(&world)[3].linear_velocity));
        }
    }
    for (int k = 0; k < 4; k++)
    {
        Report("cube", &World3d_Bodies(&world)[k]);
    }
    World3d_Destroy(&world);

    printf("2b. Two cubes, frame by frame:\n");
    MakeWorld(&world);
    Add(&world, (Vector3d){3, 3, 0.4f}, cube, IDENTITY_QUATERNION, still, still);
    Add(&world, (Vector3d){3, 3, 1.2f}, cube, IDENTITY_QUATERNION, still, still);
    for (int f = 0; f < 40; f++)
    {
        World3d_Update(&world, 1.0f / 60.0f + 1e-6f);
        const World3d *w3 = &world;
        printf("  f %2d: contacts %2d warm %2d | low z %.4f vz %+.4f w %.4f | top z %.4f vz %+.4f w %.4f\n", f,
               w3->contacts.count, w3->warm_hits, World3d_Bodies(w3)[0].position.z, World3d_Bodies(w3)[0].linear_velocity.z,
               VectorMagnitude_3d(World3d_Bodies(w3)[0].angular_velocity), World3d_Bodies(w3)[1].position.z,
               World3d_Bodies(w3)[1].linear_velocity.z, VectorMagnitude_3d(World3d_Bodies(w3)[1].angular_velocity));
    }
    World3d_Destroy(&world);

    printf("2c. Pyramid of 10 cubes (4-3-2-1, half 0.4, 0.82 apart), 8 s (expect every speed ~0):\n");
    MakeWorld(&world);
    for (int level = 0, n = 4; level < 4; level++, n--)
    {
        for (int i = 0; i < n; i++)
        {
            Add(&world, (Vector3d){2.0f + 0.41f * level + 0.82f * i, 4.0f, 0.42f + 0.82f * level}, cube,
                IDENTITY_QUATERNION, still, still);
        }
    }
    Run(&world, 8.0f);
    float worst = 0.0f;
    for (int i = 0; i < World3d_BodyCount(&world); i++)
    {
        worst = fmaxf(worst, VectorMagnitude_3d(World3d_Bodies(&world)[i].linear_velocity));
    }
    printf("  contacts %d, fastest body %.4f\n", world.contacts.count, worst);
    Report("top cube", &World3d_Bodies(&world)[9]);
    World3d_Destroy(&world);

    printf("2d. The demo world's bodies (world_system.c CreateDemoWorld3d), 8 s, timed:\n");
    MakeWorld(&world);
    for (int level = 0; level < 4; level++)
    {
        Add(&world, (Vector3d){3, 3, 0.45f + 0.85f * level}, cube, IDENTITY_QUATERNION, still, still);
    }
    Add(&world, (Vector3d){5, 7, 4}, (Vector3d){0.6f, 0.3f, 0.2f},
        Quaternion_FromAxisAngle(VectorNormalize_3d((Vector3d){1, 1, 0}), 0.7f), (Vector3d){1, 0, 0}, (Vector3d){2, 1, 3});
    for (int i = 0; i < 6; i++)
    {
        Add(&world, (Vector3d){1.5f + 1.5f * i, 10, 2.0f + 0.5f * i}, (Vector3d){0.3f, 0, 0}, IDENTITY_QUATERNION,
            (Vector3d){1.5f, -3.0f, 0}, still);
    }
    clock_t start = clock();
    Run(&world, 8.0f);
    double ms = 1000.0 * (double)(clock() - start) / CLOCKS_PER_SEC;
    worst = 0.0f;
    for (int i = 0; i < World3d_BodyCount(&world); i++)
    {
        worst = fmaxf(worst, VectorMagnitude_3d(World3d_Bodies(&world)[i].linear_velocity));
        if (World3d_Bodies(&world)[i].position.z < 0.0f || World3d_Bodies(&world)[i].position.x < 0.0f ||
            World3d_Bodies(&world)[i].position.x > 12.0f || World3d_Bodies(&world)[i].position.y < 0.0f ||
            World3d_Bodies(&world)[i].position.y > 12.0f)
        {
            Report("ESCAPED", &World3d_Bodies(&world)[i]);
        }
    }
    printf("  480 steps in %.1f ms; fastest body at the end %.4f\n", ms, worst);
    for (int k = 0; k < 4; k++)
    {
        Report("stack cube", &World3d_Bodies(&world)[k]);
    }
    World3d_Destroy(&world);

    printf("3. Tumbling plank (half 0.6 0.3 0.2) dropped spinning from z 4, 6 s (expect flat, z 0.2/0.3/0.6):\n");
    MakeWorld(&world);
    Add(&world, (Vector3d){5, 7, 4}, (Vector3d){0.6f, 0.3f, 0.2f},
        Quaternion_FromAxisAngle(VectorNormalize_3d((Vector3d){1, 1, 0}), 0.7f), (Vector3d){1, 0, 0}, (Vector3d){2, 1, 3});
    Run(&world, 6.0f);
    Report("plank", &World3d_Bodies(&world)[0]);
    World3d_Destroy(&world);

    printf("4. Sphere rolled fast at the block wall (x 8..9) along +x, 4 s (expect x < 8 - 0.3):\n");
    MakeWorld(&world);
    Add(&world, (Vector3d){4, 3.5f, 0.3f}, (Vector3d){0.3f, 0, 0}, IDENTITY_QUATERNION, (Vector3d){8, 0, 0}, still);
    Run(&world, 4.0f);
    Report("sphere", &World3d_Bodies(&world)[0]);
    World3d_Destroy(&world);

    printf("5. Cube dropped onto the block wall top (x 8.5, z 2), 4 s (expect z ~1.4 on top):\n");
    MakeWorld(&world);
    Add(&world, (Vector3d){8.5f, 4.0f, 2.0f}, cube, IDENTITY_QUATERNION, still, still);
    Run(&world, 4.0f);
    Report("cube", &World3d_Bodies(&world)[0]);
    World3d_Destroy(&world);

    printf("7. Hull mass properties: a square hull (half 0.4 0.3, h 0.2) against the box of the same size:\n");
    {
        Body3dParams hp = {.shape = BODY3D_SHAPE_HULL, .half_extents = {0, 0, 0.2f}, .hull_count = 4,
                           .hull_points = {{0.4f, 0.3f}, {-0.4f, 0.3f}, {0.4f, -0.3f}, {-0.4f, -0.3f}}, // Any order
                           .orientation = IDENTITY_QUATERNION, .mass = 2.0f, .restitution = 0.3f, .friction = 0.5f};
        Body3dParams bp = hp;
        bp.shape = BODY3D_SHAPE_BOX;
        bp.half_extents = (Vector3d){0.4f, 0.3f, 0.2f};
        Body3d hull, box;
        bool ok = Body3d_Make(&hp, &hull) && Body3d_Make(&bp, &box);
        const Basis3d *hi = &hull.inv_inertia_local, *bi = &box.inv_inertia_local;
        printf("  made %d, hull corners %d; inverse inertia diagonal hull (%.4f %.4f %.4f) box (%.4f %.4f %.4f), "
               "off-diagonal hull xy %.6f\n", ok, hull.pieces[0].hull_count, hi->basis_u.x, hi->basis_v.y, hi->basis_w.z,
               bi->basis_u.x, bi->basis_v.y, bi->basis_w.z, hi->basis_v.x);
    }

    printf("8. 16-sided cylinder hulls (r 0.4, h 0.25): one dropped tilted, then a stack of three, 6 s (expect flat, rest):\n");
    MakeWorld(&world);
    {
        Vector2d circle[16];
        for (int i = 0; i < 16; i++)
        {
            circle[i] = (Vector2d){0.4f * cosf(i * 0.3926991f), 0.4f * sinf(i * 0.3926991f)};
        }
        Body3dParams p = {.shape = BODY3D_SHAPE_HULL, .half_extents = {0, 0, 0.25f}, .hull_count = 16, .mass = 1.0f,
                          .restitution = 0.3f, .friction = 0.5f};
        memcpy(p.hull_points, circle, sizeof circle);
        Body3d body;
        p.position = (Vector3d){2, 8, 3};
        p.orientation = Quaternion_FromAxisAngle((Vector3d){1, 0, 0}, 0.9f);
        p.angular_velocity = (Vector3d){0, 2, 1};
        Body3d_Make(&p, &body);
        World3d_AddBody(&world, &body);
        p.orientation = IDENTITY_QUATERNION;
        p.angular_velocity = still;
        for (int k = 0; k < 3; k++)
        {
            p.position = (Vector3d){5, 5, 0.27f + 0.52f * k};
            Body3d_Make(&p, &body);
            World3d_AddBody(&world, &body);
        }
    }
    clock_t hull_start = clock();
    Run(&world, 6.0f);
    printf("  360 steps in %.1f ms\n", 1000.0 * (double)(clock() - hull_start) / CLOCKS_PER_SEC);
    Report("dropped", &World3d_Bodies(&world)[0]);
    for (int k = 1; k < 4; k++)
    {
        Report("stacked", &World3d_Bodies(&world)[k]);
    }
    World3d_Destroy(&world);

    printf("9. Sleeping: the 4-cube stack, then a sphere dropped on it at 4 s (expect all asleep, woken, asleep again):\n");
    MakeWorld(&world);
    for (int k = 0; k < 4; k++)
    {
        Add(&world, (Vector3d){3, 3, 0.45f + 0.85f * k}, cube, IDENTITY_QUATERNION, still, still);
    }
    for (int f = 0; f < 4 * 60; f++)
    {
        World3d_Update(&world, 1.0f / 60.0f + 1e-6f);
    }
    int asleep = 0;
    for (int k = 0; k < 4; k++)
    {
        asleep += World3d_Bodies(&world)[k].asleep;
    }
    printf("  at 4 s: %d of 4 asleep, contacts %d solved %d\n", asleep, world.contacts.count,
           world.active_count);
    Add(&world, (Vector3d){3.1f, 3.0f, 5.0f}, (Vector3d){0.3f, 0, 0}, IDENTITY_QUATERNION, still, still);
    int woken_max = 0;
    for (int f = 0; f < 20 * 60; f++)
    {
        World3d_Update(&world, 1.0f / 60.0f + 1e-6f);
        int awake = 0;
        for (int k = 0; k < 4; k++)
        {
            awake += !World3d_Bodies(&world)[k].asleep;
        }
        woken_max = awake > woken_max ? awake : woken_max;
        if (getenv("TRACE") && f % 10 == 0)
        {
            const Body3d *s = &World3d_Bodies(&world)[4];
            printf("    f %3d sphere (%.3f %.3f %.3f) v (%.3f %.3f %.3f) contacts %d\n", f, s->position.x, s->position.y,
                   s->position.z, s->linear_velocity.x, s->linear_velocity.y, s->linear_velocity.z,
                   world.contacts.count);
        }
    }
    asleep = 0;
    for (int k = 0; k < 5; k++)
    {
        asleep += World3d_Bodies(&world)[k].asleep;
    }
    printf("  most cubes awake after the hit: %d; at 24 s: %d of 5 asleep\n", woken_max, asleep);
    Report("top cube", &World3d_Bodies(&world)[3]);
    Report("sphere", &World3d_Bodies(&world)[4]);
    World3d_Destroy(&world);

    printf("10. Events: a sphere dropped from z 2.3 (expect a floor begin at ~6.3 u/s), a sensor box it rolls through:\n");
    MakeWorld(&world);
    Add(&world, (Vector3d){2, 2, 2.3f}, (Vector3d){0.3f, 0, 0}, IDENTITY_QUATERNION, still, still);
    for (int f = 0; f < 60; f++)
    {
        World3d_Update(&world, 1.0f / 60.0f + 1e-6f);
        int n = 0;
        const World3dEvent *e = World3d_Events(&world, &n);
        for (int i = 0; i < n; i++)
        {
            printf("  f %2d: %s body %d kind %d other %d speed %.2f\n", f, e[i].begin ? "begin" : "end  ", e[i].body,
                   e[i].kind, e[i].other, e[i].impact_speed);
        }
    }
    World3d_Destroy(&world);
    MakeWorld(&world);
    Add(&world, (Vector3d){1, 1, 0.3f}, (Vector3d){0.3f, 0, 0}, IDENTITY_QUATERNION, (Vector3d){3, 0, 0}, still);
    {
        Body3dParams p = {.shape = BODY3D_SHAPE_BOX, .half_extents = {0.5f, 0.5f, 0.5f}, .position = {4, 1, 0.5f},
                          .orientation = IDENTITY_QUATERNION, .mass = 0.0f, .sensor = true};
        Body3d sensor;
        Body3d_Make(&p, &sensor);
        World3d_AddBody(&world, &sensor);
    }
    for (int f = 0; f < 120; f++)
    {
        World3d_Update(&world, 1.0f / 60.0f + 1e-6f);
        int n = 0;
        const World3dEvent *e = World3d_Events(&world, &n);
        for (int i = 0; i < n; i++)
        {
            if (e[i].kind == WORLD3D_TOUCH_BODY)
            {
                printf("  f %3d: %s body %d with body %d, sensor %d\n", f, e[i].begin ? "begin" : "end  ", e[i].body,
                       e[i].other, e[i].sensor);
            }
        }
    }
    Report("sphere", &World3d_Bodies(&world)[0]);
    World3d_Destroy(&world);

    printf("11. Support lost: a cube asleep on a block, then the block's cell made plain (expect it wakes and falls):\n");
    MakeWorld(&world);
    Add(&world, (Vector3d){8.5f, 3.5f, 1.45f}, cube, IDENTITY_QUATERNION, still, still);
    Run(&world, 2.0f);
    printf("  asleep %d at z %.3f\n", World3d_Bodies(&world)[0].asleep, World3d_Bodies(&world)[0].position.z);
    s_cells[(3 * 12) + 8].flags &= ~CELL_FLAG_SOLID;
    Space_NoteCellsChanged(&world.base.grid_space.space); // As every cell edit does, so the volume follows
    Run(&world, 2.0f);
    Report("cube", &World3d_Bodies(&world)[0]);
    World3d_Destroy(&world);

    printf("12. Body ids: spawn three, remove the first (expect the last moved into its slot and relocated):\n");
    MakeWorld(&world);
    world.base.grid_space.object.id = 50; // The world's own id, for the location records
    s_world_for_lookup = &world;
    {
        Body3dParams p = {.shape = BODY3D_SHAPE_SPHERE, .half_extents = {0.3f, 0, 0}, .orientation = IDENTITY_QUATERNION,
                          .mass = 1.0f, .restitution = 0.3f, .friction = 0.5f};
        EntityId ids[3];
        for (int i = 0; i < 3; i++)
        {
            Body3d body;
            p.position = (Vector3d){2.0f + i, 2.0f, 0.3f};
            Body3d_Make(&p, &body);
            ids[i] = World3d_SpawnBody(&world, &body);
        }
        printf("  spawned ids %d %d %d; body of id %d is at x %.1f\n", ids[0], ids[1], ids[2], ids[2],
               World3d_GetBody(ids[2], NULL) ? World3d_GetBody(ids[2], NULL)->position.x : -1.0f);
        int released_before = s_released;
        bool removed = World3d_RemoveBody(ids[0]);
        Body3d *moved = World3d_GetBody(ids[2], NULL);
        printf("  removed %d, %d left, id %d released %d, still found %d; id %d now at index %d (x %.1f)\n", removed,
               World3d_BodyCount(&world), ids[0], s_released - released_before, World3d_GetBody(ids[0], NULL) != NULL,
               ids[2], moved ? (int)(moved - World3d_Bodies(&world)) : -1, moved ? moved->position.x : -1.0f);
        Run(&world, 1.0f);
        printf("  after a second: %d bodies, ids %d and %d found %d %d\n", World3d_BodyCount(&world), ids[1], ids[2],
               World3d_GetBody(ids[1], NULL) != NULL, World3d_GetBody(ids[2], NULL) != NULL);
        int released_before_destroy = s_released;
        World3d_Destroy(&world);
        printf("  destroy released %d ids\n", s_released - released_before_destroy);
    }
    s_world_for_lookup = NULL;
    printf("12b. Removal keeps the others' touches: a 4-cube stack, 3 spheres, a far sphere, a sensor on sphere 6, asleep;\n"
           "    (a) remove sphere 5 (the sensor moves into its slot, so its pair with sphere 6 changes order; expect no\n"
           "    events, the sleepers asleep, the stack still); (b) remove cube 1 (expect the cubes above fall, the rest\n"
           "    asleep with no events):\n");
    int removal_failures = 0;
    {
        MakeWorld(&world);
        world.base.grid_space.object.id = 50;
        s_world_for_lookup = &world;
        EntityId ids[9];
        for (int k = 0; k < 9; k++)
        {
            Body3dParams p = {.shape = BODY3D_SHAPE_SPHERE, .half_extents = {0.3f, 0, 0},
                              .orientation = IDENTITY_QUATERNION, .mass = 1.0f, .restitution = 0.3f, .friction = 0.5f};
            if (k < 4)
            {
                p.shape = BODY3D_SHAPE_BOX; // The stack, bottom first
                p.half_extents = cube;
                p.position = (Vector3d){2, 2, 0.4f + (0.8f * (float)k)};
            }
            else if (k < 7)
            {
                p.position = (Vector3d){4.0f + (2.0f * (float)(k - 4)), 4, 0.3f}; // Spheres 4, 5, 6 apart
            }
            else if (k == 7)
            {
                p.position = (Vector3d){10, 10, 0.3f}; // The far sphere
            }
            else
            {
                p.shape = BODY3D_SHAPE_BOX; // A static sensor box resting on sphere 6
                p.half_extents = (Vector3d){0.2f, 0.2f, 0.2f};
                p.position = (Vector3d){8, 4, 0.75f};
                p.mass = 0.0f;
                p.sensor = true;
            }
            Body3d b;
            Body3d_Make(&p, &b);
            ids[k] = World3d_SpawnBody(&world, &b);
        }
        Run(&world, 6.0f);
        const EntityId sleepers_a[] = {ids[0], ids[1], ids[2], ids[3], ids[4], ids[6], ids[7]};
        const EntityId sleepers_b[] = {ids[4], ids[6], ids[7]};
        for (int round = 0; round < 2; round++)
        {
            const EntityId *sleepers = round == 0 ? sleepers_a : sleepers_b;
            const int sleeper_count = round == 0 ? 7 : 3;
            const Vector3d top_before = World3d_GetBody(ids[3], NULL)->position;
            int asleep_before = 0;
            for (int k = 0; k < sleeper_count; k++)
            {
                asleep_before += World3d_GetBody(sleepers[k], NULL)->asleep;
            }
            World3d_RemoveBody(round == 0 ? ids[5] : ids[1]);
            // Events that name a body outside the stack (in round (a), any event at all).
            int stray_events = 0;
            int woken = 0;
            for (int f = 0; f < 120; f++)
            {
                World3d_Update(&world, 1.0f / 60.0f + 1e-6f);
                int n = 0;
                const World3dEvent *e = World3d_Events(&world, &n);
                for (int i = 0; i < n; i++)
                {
                    const EntityId body = World3d_Bodies(&world)[e[i].body].id;
                    const bool in_stack = body == ids[0] || body == ids[2] || body == ids[3];
                    stray_events += (round == 0 || !in_stack) ? 1 : 0;
                }
                for (int k = 0; k < sleeper_count; k++)
                {
                    woken += World3d_GetBody(sleepers[k], NULL)->asleep ? 0 : 1;
                }
            }
            const Vector3d top_after = World3d_GetBody(ids[3], NULL)->position;
            const float top_moved = VectorMagnitude_3d(VectorDiff_3d(top_after, top_before));
            const bool ok = round == 0 ? (stray_events == 0 && asleep_before == sleeper_count && woken == 0 &&
                                          top_moved < 1e-4f)
                                       : (stray_events == 0 && asleep_before == sleeper_count && woken == 0 &&
                                          top_after.z < top_before.z - 0.7f);
            printf("  (%c) %d asleep before of %d, wakes after %d, stray events %d, stack top moved %.4f (z %.3f): %s\n",
                   round == 0 ? 'a' : 'b', asleep_before, sleeper_count, woken, stray_events, top_moved, top_after.z,
                   ok ? "ok" : "FAILED");
            removal_failures += ok ? 0 : 1;
        }
        World3d_Destroy(&world);
        s_world_for_lookup = NULL;
    }
    printf(removal_failures ? "REMOVAL FAILED\n" : "removal ok\n");

    printf("6. Two spheres head on (equal mass), 3 s (expect them apart, both in the world):\n");
    MakeWorld(&world);
    Add(&world, (Vector3d){2, 11, 0.3f}, (Vector3d){0.3f, 0, 0}, IDENTITY_QUATERNION, (Vector3d){4, 0, 0}, still);
    Add(&world, (Vector3d){6, 11, 0.3f}, (Vector3d){0.3f, 0, 0}, IDENTITY_QUATERNION, (Vector3d){-4, 0, 0}, still);
    Run(&world, 3.0f);
    Report("sphere a", &World3d_Bodies(&world)[0]);
    Report("sphere b", &World3d_Bodies(&world)[1]);
    World3d_Destroy(&world);

    printf("13. Flags: masks, PINNED, SENSOR (body3d.h Body3dFlags):\n");
    // (a) Two spheres head on, but b's mask leaves out BODY: they pass through (expect a at x > 6, b at x < 2).
    MakeWorld(&world);
    Add(&world, (Vector3d){2, 11, 0.3f}, (Vector3d){0.3f, 0, 0}, IDENTITY_QUATERNION, (Vector3d){4, 0, 0}, still);
    Add(&world, (Vector3d){6, 11, 0.3f}, (Vector3d){0.3f, 0, 0}, IDENTITY_QUATERNION, (Vector3d){-4, 0, 0}, still);
    World3d_Bodies(&world)[1].flags.collision_role_mask = ENTITY_ROLE_WALL | ENTITY_ROLE_PROJECTILE;
    Run(&world, 1.5f);
    printf("  masked pair: a x %.2f, b x %.2f (passed through %d)\n", World3d_Bodies(&world)[0].position.x,
           World3d_Bodies(&world)[1].position.x,
           World3d_Bodies(&world)[0].position.x > World3d_Bodies(&world)[1].position.x);
    World3d_Destroy(&world);
    // (b) A cube PINNED at z 3 stays there; let go, it falls to the floor (expect z 3.000, then ~0.4).
    MakeWorld(&world);
    Add(&world, (Vector3d){3, 3, 3.0f}, cube, IDENTITY_QUATERNION, still, still);
    Body3d *pinned = &World3d_Bodies(&world)[0];
    pinned->flags.constraints |= ENTITY_CONSTRAINT_PINNED;
    Body3d_ApplyFlags(pinned);
    Run(&world, 2.0f);
    const float held_z = pinned->position.z;
    const float held_mass = pinned->mass;
    pinned->flags.constraints &= ~ENTITY_CONSTRAINT_PINNED;
    Body3d_ApplyFlags(pinned);
    Body3d_Wake(pinned);
    Run(&world, 3.0f);
    printf("  pinned: held z %.3f (mass kept %.1f), after let go z %.3f inv_mass %.2f\n", held_z, held_mass,
           pinned->position.z, pinned->inv_mass);
    // (c) SENSOR is derived from the flag, and through a remake (Body3d_ParamsOf keeps the flags).
    pinned->flags.capabilities |= ENTITY_CAPABILITY_SENSOR;
    Body3d_ApplyFlags(pinned);
    Body3dParams again = Body3d_ParamsOf(pinned);
    Body3d remade;
    Body3d_Make(&again, &remade);
    printf("  sensor: flag gives %d, remade %d, default body %d\n", pinned->sensor, remade.sensor,
           World3d_BodyCount(&world) > 0 && Body3d_DefaultFlags().capabilities == 0);
    World3d_Destroy(&world);

    printf("14. Compound bodies (pieces):\n");
    {
        // (a) Two cubes side by side against one box of the combined size: the same mass properties.
        Body3dParams one = {.shape = BODY3D_SHAPE_BOX, .half_extents = {1.0f, 0.5f, 0.5f}, .orientation = IDENTITY_QUATERNION,
                            .mass = 2.0f, .restitution = 0.3f, .friction = 0.5f};
        Body3dParams two = {.piece_count = 2, .orientation = IDENTITY_QUATERNION, .mass = 2.0f, .restitution = 0.3f,
                            .friction = 0.5f};
        two.pieces[0] = (Body3dPiece){.shape = BODY3D_SHAPE_BOX, .half_extents = {0.5f, 0.5f, 0.5f},
                                      .offset = {0.0f, 0, 0}, .orientation = IDENTITY_QUATERNION};
        two.pieces[1] = (Body3dPiece){.shape = BODY3D_SHAPE_BOX, .half_extents = {0.5f, 0.5f, 0.5f},
                                      .offset = {1.0f, 0, 0}, .orientation = IDENTITY_QUATERNION};
        Body3d box, pair;
        bool ok = Body3d_Make(&one, &box) && Body3d_MakeInPlace(&two, &pair);
        printf("  (a) made %d; inv inertia box (%.4f %.4f %.4f) pair (%.4f %.4f %.4f); pair centre x %.3f, offsets %.2f %.2f\n",
               ok, box.inv_inertia_local.basis_u.x, box.inv_inertia_local.basis_v.y, box.inv_inertia_local.basis_w.z,
               pair.inv_inertia_local.basis_u.x, pair.inv_inertia_local.basis_v.y, pair.inv_inertia_local.basis_w.z,
               pair.position.x, pair.pieces[0].offset.x, pair.pieces[1].offset.x);
    }
    // (b) An L (a slab and an upright at one end) dropped from z 2: it settles on the floor and sleeps.
    MakeWorld(&world);
    {
        const Vector3d halves[2] = {{0.6f, 0.3f, 0.15f}, {0.15f, 0.3f, 0.45f}};
        const Vector3d offsets[2] = {{0.0f, 0.0f, 0.0f}, {0.45f, 0.0f, 0.6f}};
        AddBoxes(&world, (Vector3d){3, 3, 2.0f}, halves, offsets, 2, 1.0f);
    }
    Run(&world, 5.0f);
    {
        const Body3d *l = &World3d_Bodies(&world)[0];
        Vector3d low, high;
        Body3d_LocalBounds(l, &low, &high);
        printf("  (b) L: z %.3f, lowest point %.3f, speed %.4f, asleep %d, tilt %.2f\n", l->position.z,
               l->position.z + low.z, VectorMagnitude_3d(l->linear_velocity), l->asleep, TiltDegrees(l));
    }
    World3d_Destroy(&world);
    // (c) A cube dropped on the L's slab end: it rests on the slab (top at z 0.3), the L stays down.
    MakeWorld(&world);
    {
        const Vector3d halves[2] = {{0.6f, 0.3f, 0.15f}, {0.15f, 0.3f, 0.45f}};
        const Vector3d offsets[2] = {{0.0f, 0.0f, 0.0f}, {0.45f, 0.0f, 0.6f}};
        AddBoxes(&world, (Vector3d){3, 3, 0.16f}, halves, offsets, 2, 1.0f);
    }
    Add(&world, (Vector3d){2.7f, 3, 1.5f}, (Vector3d){0.2f, 0.2f, 0.2f}, IDENTITY_QUATERNION, still, still);
    Run(&world, 5.0f);
    printf("  (c) cube on the slab: cube z %.3f (expect ~0.5), L z %.3f, both asleep %d\n",
           World3d_Bodies(&world)[1].position.z, World3d_Bodies(&world)[0].position.z,
           World3d_Bodies(&world)[0].asleep && World3d_Bodies(&world)[1].asleep);
    World3d_Destroy(&world);
    // (d) A static U (a base and two walls) with a ball rolled at its inner wall: the ball stays inside the U.
    MakeWorld(&world);
    {
        const Vector3d halves[3] = {{0.9f, 0.6f, 0.05f}, {0.1f, 0.6f, 0.4f}, {0.1f, 0.6f, 0.4f}};
        const Vector3d offsets[3] = {{0.0f, 0.0f, 0.0f}, {-0.8f, 0.0f, 0.35f}, {0.8f, 0.0f, 0.35f}};
        AddBoxes(&world, (Vector3d){4, 10, 0.05f}, halves, offsets, 3, 0.0f);
    }
    Add(&world, (Vector3d){4.0f, 10, 0.5f}, (Vector3d){0.25f, 0, 0}, IDENTITY_QUATERNION, (Vector3d){3, 0, 0}, still);
    Run(&world, 4.0f);
    {
        const Body3d *ball = &World3d_Bodies(&world)[1];
        printf("  (d) ball in the U: x %.3f (inside %d: 3.30 .. 4.70), z %.3f (expect ~0.35 on the base)\n", ball->position.x,
               ball->position.x > 3.3f && ball->position.x < 4.7f, ball->position.z);
    }
    World3d_Destroy(&world);

    printf("15. Convex pieces:\n");
    {
        // (a) A convex box (its 8 corners, given off centre) against a box of the same size: the same inertia, and its
        // centre of mass where the corners' middle is.
        Vector3d corners[8];
        for (int i = 0; i < 8; i++)
        {
            corners[i] = (Vector3d){(i & 1) ? 1.6f : 0.4f, (i & 2) ? 0.8f : 0.2f, (i & 4) ? 0.9f : 0.5f};
        }
        Body3dParams cp = ConvexParams((Vector3d){0, 0, 0}, corners, 8, 2.0f);
        Body3dParams bp = {.shape = BODY3D_SHAPE_BOX, .half_extents = {0.6f, 0.3f, 0.2f}, .orientation = IDENTITY_QUATERNION,
                           .mass = 2.0f, .restitution = 0.3f, .friction = 0.5f};
        Body3d cb, bb;
        bool ok = Body3d_MakeInPlace(&cp, &cb) && Body3d_Make(&bp, &bb);
        printf("  (a) made %d: faces %d edges %d groups %d; inv inertia convex (%.4f %.4f %.4f) box (%.4f %.4f %.4f); "
               "centre (%.3f %.3f %.3f)\n",
               ok, Body3dConvex_Get(cb.pieces[0].convex)->face_count, Body3dConvex_Get(cb.pieces[0].convex)->edge_count, Body3dConvex_Get(cb.pieces[0].convex)->group_count,
               cb.inv_inertia_local.basis_u.x, cb.inv_inertia_local.basis_v.y, cb.inv_inertia_local.basis_w.z,
               bb.inv_inertia_local.basis_u.x, bb.inv_inertia_local.basis_v.y, bb.inv_inertia_local.basis_w.z,
               cb.position.x, cb.position.y, cb.position.z);
    }
    // (b) A square pyramid (base 1 x 1 on the floor, apex 0.6 up) resting on its base: centre of mass at 0.6 / 4 = 0.15.
    const Vector3d pyramid[5] = {{-0.5f, -0.5f, 0}, {0.5f, -0.5f, 0}, {0.5f, 0.5f, 0}, {-0.5f, 0.5f, 0}, {0, 0, 0.6f}};
    MakeWorld(&world);
    {
        Body3dParams pp = ConvexParams((Vector3d){3, 3, 0.02f}, pyramid, 5, 1.0f);
        Body3d body;
        const bool made = Body3d_MakeInPlace(&pp, &body);
        printf("  (b) pyramid made %d, faces %d (expect 5), start z %.3f (expect 0.170)\n", made,
               Body3dConvex_Get(body.pieces[0].convex)->face_count, body.position.z);
        World3d_AddBody(&world, &body);
    }
    Run(&world, 3.0f);
    printf("      resting: z %.3f (expect ~0.15), asleep %d, tilt %.2f\n", World3d_Bodies(&world)[0].position.z,
           World3d_Bodies(&world)[0].asleep, TiltDegrees(&World3d_Bodies(&world)[0]));
    World3d_Destroy(&world);
    // (c) A ball dropped on a static pyramid's sloped face: it slides off onto the floor beside it.
    MakeWorld(&world);
    {
        Body3dParams pp = ConvexParams((Vector3d){5, 5, 0.0f}, pyramid, 5, 0.0f);
        Body3d body;
        Body3d_MakeInPlace(&pp, &body);
        World3d_AddBody(&world, &body);
    }
    Add(&world, (Vector3d){5.25f, 5.0f, 1.2f}, (Vector3d){0.15f, 0, 0}, IDENTITY_QUATERNION, still, still);
    Run(&world, 4.0f);
    {
        const Body3d *ball = &World3d_Bodies(&world)[1];
        printf("  (c) ball off the pyramid: x %.3f (expect > 5.5), z %.3f (expect ~0.15)\n", ball->position.x,
               ball->position.z);
    }
    // (d) The ray straight down onto the pyramid's apex hits at z 0.6.
    {
        Ray3d ray = {{5.0f, 5.0f, 3.0f}, {0.0f, 0.0f, -1.0f}};
        float t = 0.0f;
        int hit = World3d_RayCast(&world, ray, 0, &t);
        printf("  (d) ray hit body %d at z %.3f (expect 0, 0.600)\n", hit, 3.0f - t);
    }
    World3d_Destroy(&world);
    // (e) A convex cube dropped tilted onto the floor: it settles on a face and sleeps (as a box does).
    MakeWorld(&world);
    {
        Vector3d cube_corners[8];
        for (int i = 0; i < 8; i++)
        {
            cube_corners[i] = (Vector3d){(i & 1) ? 0.4f : -0.4f, (i & 2) ? 0.4f : -0.4f, (i & 4) ? 0.4f : -0.4f};
        }
        Body3dParams cp = ConvexParams((Vector3d){4, 4, 2.0f}, cube_corners, 8, 1.0f);
        cp.orientation = Quaternion_FromAxisAngle(VectorNormalize_3d((Vector3d){1, 1, 0}), 0.6f);
        Body3d body;
        Body3d_MakeInPlace(&cp, &body);
        World3d_AddBody(&world, &body);
        // And a convex cube stacked on a box: it rests on top.
        Add(&world, (Vector3d){7, 4, 0.4f}, cube, IDENTITY_QUATERNION, still, still);
        Body3dParams top = ConvexParams((Vector3d){7, 4, 1.25f}, cube_corners, 8, 1.0f);
        Body3d_MakeInPlace(&top, &body);
        World3d_AddBody(&world, &body);
    }
    Run(&world, 6.0f);
    printf("  (e) tilted convex cube: z %.3f (expect ~0.4), tilt %.2f, asleep %d; stacked on a box: z %.3f (expect ~1.2), "
           "asleep %d\n",
           World3d_Bodies(&world)[0].position.z, TiltDegrees(&World3d_Bodies(&world)[0]),
           World3d_Bodies(&world)[0].asleep, World3d_Bodies(&world)[2].position.z,
           World3d_Bodies(&world)[2].asleep);
    World3d_Destroy(&world);

    printf("16. Convex corner edits (the rules Body3dFields_SetCorner relies on):\n");
    {
        // A cube's corners in order: moving one outward keeps 8 corners and every index; moving one inside drops it.
        Vector3d cube_corners[8];
        for (int i = 0; i < 8; i++)
        {
            cube_corners[i] = (Vector3d){(i & 1) ? 0.5f : -0.5f, (i & 2) ? 0.5f : -0.5f, (i & 4) ? 0.5f : -0.5f};
        }
        Body3dParams cp = ConvexParams((Vector3d){0, 0, 0}, cube_corners, 8, 1.0f);
        Body3d made;
        Body3d_MakeInPlace(&cp, &made);
        Body3dParams edit = Body3d_ParamsOf(&made);
        edit.pieces[0].convex = WithCorner(edit.pieces[0].convex, 7, (Vector3d){0.9f, 0.9f, 0.9f});
        Body3d out;
        bool ok = Body3d_MakeInPlace(&edit, &out);
        // Corner 7 in the world: the body's position plus the piece's offset and corner (no turns here).
        Vector3d c7 = VectorSum_3d(out.position, VectorSum_3d(out.pieces[0].offset, Body3dConvex_Get(out.pieces[0].convex)->points[7]));
        Vector3d c0 = VectorSum_3d(out.position, VectorSum_3d(out.pieces[0].offset, Body3dConvex_Get(out.pieces[0].convex)->points[0]));
        printf("  outward: made %d, corners %d (expect 8), corner 7 at (%.3f %.3f %.3f) (expect 0.9s), corner 0 at "
               "(%.3f %.3f %.3f) (expect -0.5s)\n",
               ok, Body3dConvex_Get(out.pieces[0].convex)->point_count, c7.x, c7.y, c7.z, c0.x, c0.y, c0.z);
        edit = Body3d_ParamsOf(&made);
        edit.pieces[0].convex = WithCorner(edit.pieces[0].convex, 7, (Vector3d){0.1f, 0.1f, 0.1f});
        ok = Body3d_MakeInPlace(&edit, &out);
        printf("  inward: made %d, corners %d (expect 7: refused by the editor)\n", ok, Body3dConvex_Get(out.pieces[0].convex)->point_count);
        // A pyramid's apex pulled down into its base: flat, so it is refused outright.
        const Vector3d flat[5] = {{-0.5f, -0.5f, 0}, {0.5f, -0.5f, 0}, {0.5f, 0.5f, 0}, {-0.5f, 0.5f, 0}, {0, 0, 0.0f}};
        Body3dParams fp = ConvexParams((Vector3d){0, 0, 0}, flat, 5, 1.0f);
        printf("  flat: made %d (expect 0)\n", Body3d_MakeInPlace(&fp, &out));
    }

    // 15. The sleep round trip (a hard check: the test fails when it does not hold). The scene codec
    // (scene_body3d_codec.c) saves a body's params, exact orientation, velocities, "sleeping" and "sleep_timer", and
    // rebuilds it with Body3d_Make plus those fields; the rest (contacts, warm starts, touches) is rebuilt by the first
    // step. A world rebuilt that way from a settled stack must keep it asleep and wake it on the same frames as the
    // world it was copied from when a sphere lands on it; a world rebuilt without the sleep fields (an old scene) has
    // every body awake.
    int sleep_failures = 0;
    printf("15. Sleep round trip: a settled 4-cube stack copied as the scene codec saves it, then hit by a sphere:\n");
    {
        static World3d original, restored, old_scene;
        MakeWorld(&original);
        for (int k = 0; k < 4; k++)
        {
            Add(&original, (Vector3d){3, 3, 0.45f + 0.85f * k}, cube, IDENTITY_QUATERNION, still, still);
        }
        Run(&original, 4.0f);
        // The copies: what BuildBody does with a saved record, with and without the sleep fields.
        // Same grid (the shared cells) and gravity as the original, set before the 3D state is attached, as MakeWorld does.
        restored.base.grid_space = original.base.grid_space;
        restored.base.height_gravity = original.base.height_gravity;
        old_scene.base.grid_space = original.base.grid_space;
        old_scene.base.height_gravity = original.base.height_gravity;
        World3d_InitEngine(&restored);
        World3d_InitEngine(&old_scene);
        int asleep_before = 0;
        for (int k = 0; k < 4; k++)
        {
            const Body3d *saved = &World3d_Bodies(&original)[k];
            Body3dParams params = Body3d_ParamsOf(saved);
            Body3d body;
            if (!Body3d_Make(&params, &body))
            {
                sleep_failures++;
                continue;
            }
            body.orientation = saved->orientation;
            body.asleep = saved->asleep;
            body.sleep_timer = saved->sleep_timer;
            World3d_AddBody(&restored, &body);
            body.asleep = false; // An old scene: no "sleeping" key, so the loader's default
            body.sleep_timer = 0.0f;
            World3d_AddBody(&old_scene, &body);
            asleep_before += saved->asleep;
        }
        int old_awake = 0;
        for (int k = 0; k < 4; k++)
        {
            old_awake += !World3d_Bodies(&old_scene)[k].asleep;
        }
        // A second of quiet: the restored sleepers must stay asleep and exactly where they were.
        Run(&original, 1.0f);
        Run(&restored, 1.0f);
        int still_asleep = 0;
        float drift = 0.0f;
        for (int k = 0; k < 4; k++)
        {
            const Body3d *a = &World3d_Bodies(&original)[k];
            const Body3d *b = &World3d_Bodies(&restored)[k];
            still_asleep += b->asleep;
            drift = fmaxf(drift, VectorMagnitude_3d(VectorDiff_3d(a->position, b->position)));
        }
        // The same sphere dropped on both: each cube must first wake on the same frame in both worlds.
        Add(&original, (Vector3d){3.1f, 3.0f, 5.0f}, (Vector3d){0.3f, 0, 0}, IDENTITY_QUATERNION, still, still);
        Add(&restored, (Vector3d){3.1f, 3.0f, 5.0f}, (Vector3d){0.3f, 0, 0}, IDENTITY_QUATERNION, still, still);
        int woke_original[4] = {-1, -1, -1, -1}, woke_restored[4] = {-1, -1, -1, -1};
        for (int f = 0; f < 3 * 60; f++)
        {
            World3d_Update(&original, 1.0f / 60.0f + 1e-6f);
            World3d_Update(&restored, 1.0f / 60.0f + 1e-6f);
            for (int k = 0; k < 4; k++)
            {
                if (woke_original[k] < 0 && !World3d_Bodies(&original)[k].asleep)
                {
                    woke_original[k] = f;
                }
                if (woke_restored[k] < 0 && !World3d_Bodies(&restored)[k].asleep)
                {
                    woke_restored[k] = f;
                }
            }
        }
        bool same_wake = true;
        for (int k = 0; k < 4; k++)
        {
            same_wake = same_wake && woke_original[k] >= 0 && woke_original[k] == woke_restored[k];
        }
        printf("  saved asleep %d of 4; restored still asleep after 1 s %d of 4, drift %.6f; woke on frames "
               "(%d %d %d %d) vs restored (%d %d %d %d); old scene awake on load %d of 4\n",
               asleep_before, still_asleep, drift, woke_original[0], woke_original[1], woke_original[2],
               woke_original[3], woke_restored[0], woke_restored[1], woke_restored[2], woke_restored[3], old_awake);
        sleep_failures += (asleep_before != 4) + (still_asleep != 4) + (drift > 0.0f) + !same_wake + (old_awake != 4);
        World3d_Destroy(&original);
        World3d_Destroy(&restored);
        World3d_Destroy(&old_scene);
    }
    printf(sleep_failures ? "SLEEP ROUND TRIP FAILED\n" : "sleep round trip ok\n");

    // 17. Seams (a hard check). Four static floor tiles laid edge to edge along x, every other one raised a hair (0.4 mm,
    // as placing by hand leaves them; world3d_seams.c closes the faces they share): a box slid across them without friction keeps its speed and stays on top, and a ball rolled across them
    // is not thrown up at the joins. Without the seams the box catches on a tile's side face and the ball hops.
    int seam_failures = 0;
    printf("17. Seams: a box slid and a ball rolled slowly across four static tiles laid edge to edge:\n");
    for (int kind = 0; kind < 2; kind++)
    {
        MakeWorld(&world);
        for (int t = 0; t < 4; t++)
        {
            Body3dParams tile = {.shape = BODY3D_SHAPE_BOX, .half_extents = {0.5f, 0.5f, 0.1f},
                                 .position = {1.5f + (float)t, 10.5f, 0.2f + ((t & 1) ? 4e-4f : 0.0f)}, .orientation = IDENTITY_QUATERNION,
                                 .mass = 0.0f, .restitution = 0.0f, .friction = 0.0f};
            Body3d body;
            Body3d_Make(&tile, &body);
            World3d_AddBody(&world, &body);
        }
        const bool ball = kind == 1;
        const Vector3d half = ball ? (Vector3d){0.2f, 0.0f, 0.0f} : (Vector3d){0.3f, 0.3f, 0.2f};
        Body3dParams mover = {.shape = ball ? BODY3D_SHAPE_SPHERE : BODY3D_SHAPE_BOX, .half_extents = half,
                              .position = {1.3f, 10.5f, 0.3f + (ball ? half.x : half.z)},
                              .orientation = IDENTITY_QUATERNION, .mass = 1.0f, .restitution = 0.0f, .friction = 0.0f};
        Body3d body;
        Body3d_Make(&mover, &body);
        const int index = World3d_AddBody(&world, &body);
        // Settled first, so it rests a hair into the tile (the solver's slop), as a body on a floor does; then pushed.
        Run(&world, 0.25f);
        World3d_Bodies(&world)[index].linear_velocity = (Vector3d){0.6f, 0.0f, 0.0f};
        World3d_Bodies(&world)[index].asleep = false;
        float slowest = INFINITY, fastest_up = 0.0f;
        for (int f = 0; f < 180; f++) // 3 s: across the joins at x 2 and 3
        {
            World3d_Update(&world, 1.0f / 60.0f + 1e-6f);
            const Body3d *moving = &World3d_Bodies(&world)[index];
            slowest = fminf(slowest, moving->linear_velocity.x);
            fastest_up = fmaxf(fastest_up, moving->linear_velocity.z);
        }
        const Body3d *moving = &World3d_Bodies(&world)[index];
        const bool ok = moving->position.x > 2.9f && slowest > 0.55f && fastest_up < 0.1f;
        printf("  (%c) %s: x %.3f (expect > 2.9), slowest x speed %.3f (expect > 0.55), fastest up %.3f (expect < 0.1): %s\n",
               'a' + kind, ball ? "ball" : "box", moving->position.x, slowest, fastest_up, ok ? "ok" : "FAILED");
        seam_failures += ok ? 0 : 1;
        World3d_Destroy(&world);
    }
    printf(seam_failures ? "SEAMS FAILED\n" : "seams ok\n");

    // 18. The world volume (a hard check, world3d_volume.c). Cells above the floor layer are the volume's own: a cube
    // dropped on a cell at layer 1 rests on its top (z 2), and a ray straight down meets that top. The volume follows the
    // 2D grid: a cell made solid becomes a block on layer 0, and raising the layers keeps the cells above it. An absent
    // cell is a footprint wall of unlimited height: a ball rolled at it from the side stays out of it and on the floor.
    int volume_failures = 0;
    printf("18. World volume: a stacked cell, the grid followed, an absent cell as a wall:\n");
    {
        MakeWorld(&world);
        World3d_SyncVolume(&world);
        MatterGrid *volume = World3d_Volume(&world);
        const bool made = volume && volume->dim_x == 12 && volume->dim_y == 12 && volume->dim_z == WORLD3D_LAYERS_DEFAULT;
        // A cell at layer 1 over the plain floor cell (3, 10), then a cube dropped onto it.
        const bool set = made && MatterGrid_SetMaterial(volume, 3, 10, 1, World3d_MaterialOfTile(1));
        Add(&world, (Vector3d){3.5f, 10.5f, 3.0f}, cube, IDENTITY_QUATERNION, still, still);
        Run(&world, 2.0f);
        const float rest_z = World3d_Bodies(&world)[0].position.z;
        float down_t = 0.0f;
        const bool ray = World3d_RayCastStatic(&world, (Ray3d){{3.5f, 10.5f, 5.0f}, {0.0f, 0.0f, -1.0f}}, 10.0f, &down_t);
        // The grid followed: (5, 10) made solid becomes a layer 0 cell; the layers raised keep the stacked cell.
        s_cells[(10 * 12) + 5].flags |= CELL_FLAG_SOLID;
        Space_NoteCellsChanged(&world.base.grid_space.space);
        World3d_SetLayers(&world, 8);
        World3d_SyncVolume(&world);
        volume = World3d_Volume(&world);
        const bool followed = volume && volume->dim_z == 8 && MatterGrid_CellAt(volume, 5, 10, 0) &&
                              MatterGrid_CellAt(volume, 3, 10, 1) && !MatterGrid_CellAt(volume, 3, 10, 0);
        const bool ok = made && set && fabsf(rest_z - 2.4f) < 0.05f && ray && fabsf(down_t - 3.0f) < 1e-3f && followed;
        printf("  (a) stacked cell: cube z %.3f (expect ~2.4), ray down t %.3f (expect 3.000), grid followed %d: %s\n",
               rest_z, down_t, followed, ok ? "ok" : "FAILED");
        volume_failures += ok ? 0 : 1;
        World3d_Destroy(&world);
    }
    {
        MakeWorld(&world);
        s_cells[(11 * 12) + 5].flags = 0; // (5, 11) absent: outside the world
        Add(&world, (Vector3d){2.5f, 11.5f, 0.25f}, (Vector3d){0.25f, 0, 0}, IDENTITY_QUATERNION, (Vector3d){4, 0, 0}, still);
        float highest = 0.0f;
        for (int f = 0; f < 120; f++)
        {
            World3d_Update(&world, 1.0f / 60.0f + 1e-6f);
            highest = fmaxf(highest, World3d_Bodies(&world)[0].position.z);
        }
        const Body3d *ball = &World3d_Bodies(&world)[0];
        const bool ok = ball->position.x < 5.0f - 0.24f && highest < 0.5f;
        printf("  (b) absent cell: ball x %.3f (expect < 4.76), highest z %.3f (expect < 0.5): %s\n", ball->position.x,
               highest, ok ? "ok" : "FAILED");
        volume_failures += ok ? 0 : 1;
        World3d_Destroy(&world);
    }
    printf(volume_failures ? "WORLD VOLUME FAILED\n" : "world volume ok\n");

    // 19. Spills (a hard check, world/fluid_spill.c). 2 m^3 poured in the air over (4, 4) falls to the floor layer and
    // spreads, round the wall down column 8 through its gap at row 6, keeping every drop; none goes into the wall, none
    // stays up, and after 30 s it has settled (a further second moves nothing).
    int spill_failures = 0;
    printf("19. Spills: falling, spreading round a wall, kept, settled:\n");
    {
        MakeWorld(&world);
        World3d_SyncVolume(&world);
        FluidSpill_Add(&world, (Vector3d){4.5f, 4.5f, 2.5f}, 0, 2.0f);
        const float at_start = FluidSpill_Total(&world);
        for (int f = 0; f < 30 * 60; f++) // A frame at a time (a call runs at most a few ticks)
        {
            FluidSpill_Update(&world, 1.0f / 60.0f);
        }
        const float beyond = FluidSpill_Fill(&world, 10, 4, 0, NULL);
        for (int f = 0; f < 60; f++)
        {
            FluidSpill_Update(&world, 1.0f / 60.0f);
        }
        const float later = FluidSpill_Fill(&world, 10, 4, 0, NULL);
        float raised = 0.0f;
        for (int y = 0; y < 12; y++)
        {
            for (int x = 0; x < 12; x++)
            {
                raised += FluidSpill_Fill(&world, x, y, 1, NULL) + FluidSpill_Fill(&world, x, y, 2, NULL);
            }
        }
        const float total = FluidSpill_Total(&world);
        const bool ok = fabsf(at_start - 2.0f) < 1e-4f && fabsf(total - 2.0f) < 1e-3f && beyond > 0.005f &&
                        FluidSpill_Fill(&world, 8, 4, 0, NULL) == 0.0f && raised == 0.0f && fabsf(later - beyond) < 1e-4f;
        printf("  (a) kept %.4f of 2 m3, beyond the wall %.4f (then %.4f), in the wall %.4f, above the floor layer %.4f: %s\n",
               total, beyond, later, FluidSpill_Fill(&world, 8, 4, 0, NULL), raised, ok ? "ok" : "FAILED");
        spill_failures += ok ? 0 : 1;
        World3d_Destroy(&world);
    }
    printf(spill_failures ? "SPILLS FAILED\n" : "spills ok\n");
    return (sleep_failures || seam_failures || volume_failures || spill_failures || removal_failures) ? 1 : 0;
}