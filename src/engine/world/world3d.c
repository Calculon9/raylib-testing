/**********************************************************************************************
*
WORLD 3D MODULE (implementation)
*
The fixed-step rigid-body solver of 3D worlds (see world3d.h for the step, the static surroundings, sleeping and
events).
*
**********************************************************************************************/
#include "world/world3d.h"

#include <math.h>
#include <stdlib.h> // qsort (the broad phase)
#include "common/log.h"
#include "math/coordinate_space.h" // Space2d, Cell, Cell_IsPresent, CELL_FLAG_SOLID
#include "memory/cmemory.h"
#include "physics/newtonoid.h"     // NEWTONOID_TIME_TO_SLEEP (the sleep rule shared with the 2D engine)
#include "world/world.h"
#include "world/world_kind.h"
#include "world/universe.h"           // G_Universe (World3d_BodyOfId resolves a body's world)
#include "entities/entity_registry.h" // Body ids: allocation, location, release
#include "world/matter_body.h"        // MatterBody_SurfaceAt (a matter body's grip and bounce per contact)
#include "entities/matter.h"          // MatterComponent (a matter body's cells, which it collides by)
#include "physics/matter_grid.h"      // MatterGrid_ChunkBoxes (the cells' collision boxes)

// Typed views of the World3d arrays (LArray items).
#define BODIES(w) ((Body3d *)(w)->bodies.items)
#define CONTACTS(w) ((Contact3d *)(w)->contacts.items)
#define TOUCHES(list) ((uint64_t *)(list).items)

// Contact key kinds (the top four bits of a key, so a key is never 0). They match World3dTouchKind.
enum
{
    KEY_KIND_PAIR = WORLD3D_TOUCH_BODY,
    KEY_KIND_FLOOR = WORLD3D_TOUCH_FLOOR,
    KEY_KIND_WALL = WORLD3D_TOUCH_WALL,
    KEY_KIND_BLOCK = WORLD3D_TOUCH_BLOCK
};

#define FEATURE_SPHERE 0xFFFFF     // A sphere's single contact (corners of a box or hull against a plane are 0 .. 31)
#define FEATURE_MASK 0x3FFFFFFFull // The feature bits of a key (the low 30: the pieces and the shape feature)

// The key's fields must hold every body index and piece index (see ContactKey3d).
_Static_assert(WORLD3D_MAX_BODIES <= (1 << 12), "contact keys hold body A in 12 bits");
_Static_assert(BODY3D_MAX_PIECES <= (1 << 5), "contact keys hold a piece index in 5 bits");

// A contact key: its kind (4 bits), body A (12, as WORLD3D_MAX_BODIES allows), the other side (18: body B, the wall or
// the cell) and the feature (30: the two pieces, 5 bits each, then 20 for which corner, face point or edge pair). Keys
// depend only on indices, so a contact is matched from step to step while the same feature of the same piece touches
// the same thing; without its feature, a key names the touch of the two bodies (for events), whichever of their pieces
// touch.
static uint64_t ContactKey3d(int kind, int body_a, int other, int feature)
{
    return ((uint64_t)kind << 60) | ((uint64_t)(body_a & 0xFFF) << 48) | ((uint64_t)(other & 0x3FFFF) << 30) |
           (uint64_t)(feature & 0x3FFFFFFF);
}

// The feature bits naming piece `piece_a` of body A and `piece_b` of the other side (0 for the static world), to be
// or-ed into a key (they sit above the 20 bits of the shape feature).
static uint64_t PieceBits(int piece_a, int piece_b)
{
    return ((uint64_t)(piece_a & 31) << 25) | ((uint64_t)(piece_b & 31) << 20);
}

// The smallest power of two >= value (at least `minimum`), and its log2.
static int NextPow2(int value, int minimum, int *out_log2)
{
    int log2 = 0;
    while ((1 << log2) < minimum)
    {
        log2++;
    }
    while ((1 << log2) < value && log2 < 30)
    {
        log2++;
    }
    *out_log2 = log2;
    return 1 << log2;
}

// Release a plain heap array of `capacity` elements (safe when NULL): the warm table and the per-body scratch arrays,
// which are a hash table and three arrays sized together rather than lists (the lists are LArrays).
static void FreeArray(void **items, int capacity, size_t element_bytes)
{
    if (*items)
    {
        Deallocate(items, (size_t)capacity * element_bytes);
    }
}

//----------------------------------------------------------------------------------
// Life cycle
//----------------------------------------------------------------------------------

bool World3d_AttachToWorld(World2d *world)
{
    if (!world || world->kind == WORLD_KIND_3D || (world->universe && world == &world->universe->root_world))
    {
        return false;
    }
    World3d *world3d = (World3d *)TryAllocateBytes(sizeof(World3d));
    if (!world3d)
    {
        LOG_ERROR("World3d_AttachToWorld: out of memory.\n");
        return false;
    }
    // The 2D solver's settings (Kp, beta, slop, restitution threshold, wake depth ...), with twice its velocity
    // iterations: a face resting on a face has four contacts here where the 2D engine has one, and a stack of four
    // cubes settles to rest at K = 8 but still rocks at K = 4 (measured, .agents/tasks/3d-engine-phase3/world3d_test.c).
    world3d->config = ContactSolverConfig_Default();
    world3d->config.velocity_iterations = 8;
    // The static world's material is the world's container material (its walls and solid cells in 2D).
    world3d->restitution = world->grid_space.object.restitution;
    world3d->friction = world->grid_space.object.friction;
    // The lists, as the 2D world's (LArray: they grow on push).
    world3d->bodies = MakeLArray(16, sizeof(Body3d));
    world3d->contacts = MakeLArray(64, sizeof(Contact3d));
    world3d->touches = MakeLArray(64, sizeof(uint64_t));
    world3d->touches_previous = MakeLArray(64, sizeof(uint64_t));
    world3d->events = MakeLArray(16, sizeof(World3dEvent));
    world3d->pairs = MakeLArray(64, sizeof(uint64_t));
    world3d->resting = MakeLArray(16, sizeof(World3dRestingPair));
    world3d->resting_contacts = MakeLArray(64, sizeof(Contact3d));
    world3d->resting_next = MakeLArray(16, sizeof(World3dRestingPair));
    world3d->resting_contacts_next = MakeLArray(64, sizeof(Contact3d));
    // Vertical placement: on the root floor, heights scaled as the x axis is (today's placement).
    world3d->origin_z = WORLD3D_ORIGIN_Z_DEFAULT;
    world3d->scale_z = WORLD3D_SCALE_Z_DEFAULT;
    world3d->gravity_x = WORLD3D_GRAVITY_X_DEFAULT; // No sideways pull until the world is given one
    world->world3d = world3d;
    world->kind = WORLD_KIND_3D;
    return true;
}

void World3d_Destroy(World3d **world3d)
{
    if (!world3d || !*world3d)
    {
        return;
    }
    World3d *w = *world3d;
    MatterDebris_ClearPending(&w->matter); // Breaks still waiting to be cut into debris
    // The bodies' ids go with them (and so their components), as a 2D world's entities' do.
    for (int i = 0; i < w->bodies.count; i++)
    {
        if (BODIES(w)[i].id != INVALID_ENTITY_ID)
        {
            EntityRegistry_ReleaseId(BODIES(w)[i].id);
        }
    }
    ClearLArray(&w->bodies);
    ClearLArray(&w->contacts);
    ClearLArray(&w->touches);
    ClearLArray(&w->touches_previous);
    ClearLArray(&w->events);
    ClearLArray(&w->pairs);
    ClearLArray(&w->resting);
    ClearLArray(&w->resting_contacts);
    ClearLArray(&w->resting_next);
    ClearLArray(&w->resting_contacts_next);
    FreeArray((void **)&w->sweep, w->sweep_capacity, sizeof(World3dSweepEntry));
    FreeArray((void **)&w->warm, w->warm_capacity, sizeof(World3dWarm));
    FreeArray((void **)&w->inv_inertia, w->scratch_capacity, sizeof(Basis3d));
    FreeArray((void **)&w->position_delta, w->scratch_capacity, sizeof(Vector3d));
    FreeArray((void **)&w->island, w->scratch_capacity, sizeof(int));
    Deallocate((void **)world3d, sizeof(World3d));
}

int World3d_AddBody(World3d *world3d, const Body3d *body)
{
    if (!world3d || !body || world3d->bodies.count >= WORLD3D_MAX_BODIES || !LArray_Push(&world3d->bodies, (void *)body))
    {
        return -1;
    }
    return world3d->bodies.count - 1;
}

EntityId World3d_AddBodyWithId(World2d *world, const Body3d *body, EntityId id)
{
    if (!world || world->kind != WORLD_KIND_3D || !world->world3d || !body || id == INVALID_ENTITY_ID)
    {
        return INVALID_ENTITY_ID;
    }
    Body3d named = *body;
    named.id = id;
    // The id's components shape the body as they did whatever it was before (a loaded body, an entity moved in, a body
    // from another world): a portal makes it a sensor and may hold it.
    World3d_ApplyAttachedComponents(&named);
    int index = World3d_AddBody(world->world3d, &named);
    if (index < 0)
    {
        return INVALID_ENTITY_ID;
    }
    if (!EntityRegistry_SetBody3dLocation(id, world->grid_space.object.id, index))
    {
        world->world3d->bodies.count--; // Undo the add: an unlocated body could never be found or removed
        return INVALID_ENTITY_ID;
    }
    return id;
}

EntityId World3d_SpawnBody(World2d *world, const Body3d *body)
{
    if (!world || world->kind != WORLD_KIND_3D)
    {
        return INVALID_ENTITY_ID;
    }
    EntityId id = EntityRegistry_AllocateId();
    if (id == INVALID_ENTITY_ID)
    {
        return INVALID_ENTITY_ID;
    }
    if (World3d_AddBodyWithId(world, body, id) == INVALID_ENTITY_ID)
    {
        EntityRegistry_ReleaseId(id);
        return INVALID_ENTITY_ID;
    }
    return id;
}

Body3d *World3d_BodyOfId(EntityId id, World2d **out_world)
{
    EntityId world_id = INVALID_ENTITY_ID;
    int index = -1;
    if (!EntityRegistry_GetBody3dLocation(id, &world_id, &index))
    {
        return NULL;
    }
    World2d *world = Universe_GetWorldById(&G_Universe, world_id);
    if (!world || !world->world3d || index < 0 || index >= world->world3d->bodies.count ||
        BODIES(world->world3d)[index].id != id)
    {
        return NULL;
    }
    if (out_world)
    {
        *out_world = world;
    }
    return &BODIES(world->world3d)[index];
}

// A stand-in 2D entity carrying the body's flags (and id), for the 2D component lifecycle to act on: the lifecycle only
// reads and writes an entity's flags, its id and its spin, so running it on this and copying the flags back gives a
// body exactly the flags a 2D entity would get.
static Newtonoid2d LifecycleStandIn(const Body3d *body)
{
    Newtonoid2d stand_in = {0};
    stand_in.id = body->id;
    stand_in.roles = body->flags.roles;
    stand_in.collision_role_mask = body->flags.collision_role_mask;
    stand_in.capabilities = body->flags.capabilities;
    stand_in.constraints = body->flags.constraints;
    stand_in.status_flags = body->flags.status_flags;
    return stand_in;
}

// Copy the stand-in's flags back to the body and bring its native state in line (Body3d_ApplyFlags).
static void TakeFlagsFromStandIn(Body3d *body, const Newtonoid2d *stand_in)
{
    body->flags = (Body3dFlags){.roles = stand_in->roles,
                                .collision_role_mask = stand_in->collision_role_mask,
                                .capabilities = stand_in->capabilities,
                                .constraints = stand_in->constraints,
                                .status_flags = stand_in->status_flags};
    Body3d_ApplyFlags(body);
}

void World3d_ApplyAttachedComponent(Body3d *body, EntityComponentType type, const void *component_data)
{
    if (!body)
    {
        return;
    }
    // The 2D rules (EntityLifecycle_ApplyAttachedComponent): a portal makes it a SENSOR with NO_CONTACT_RESPONSE and no
    // collision mask, PINNED when it is locked; health makes it DAMAGEABLE.
    Newtonoid2d stand_in = LifecycleStandIn(body);
    EntityLifecycle_ApplyAttachedComponent(&stand_in, type, component_data);
    TakeFlagsFromStandIn(body, &stand_in);
}

void World3d_ApplyDetachedComponent(Body3d *body, EntityComponentType type)
{
    if (!body)
    {
        return;
    }
    // The 2D rules undone (EntityLifecycle_ApplyDetachedComponent); a body no longer held has its mass back.
    Newtonoid2d stand_in = LifecycleStandIn(body);
    EntityLifecycle_ApplyDetachedComponent(&stand_in, type);
    TakeFlagsFromStandIn(body, &stand_in);
    Body3d_Wake(body);
}

void World3d_ApplyAttachedComponents(Body3d *body)
{
    if (!body || body->id == INVALID_ENTITY_ID)
    {
        return;
    }
    // Every component type the id has (the attach effects only add flags, so applying them again changes nothing).
    for (int type = ENTITY_COMPONENT_NONE + 1; type <= ENTITY_COMPONENT_MAX; type++)
    {
        const void *component = EntityRegistry_GetComponent(body->id, (EntityComponentType)type);
        if (component)
        {
            World3d_ApplyAttachedComponent(body, (EntityComponentType)type, component);
        }
    }
}

bool World3d_DetachBody(EntityId id, Body3d *out_body)
{
    World2d *world = NULL;
    Body3d *body = World3d_BodyOfId(id, &world);
    if (!body)
    {
        return false;
    }
    if (out_body)
    {
        *out_body = *body; // Copied before the swap-pop below overwrites its slot
    }
    World3d *w = world->world3d;
    int index = (int)(body - BODIES(w));
    // The last body fills the gap (LArray_SwapPopAt), and the registry learns its new index.
    LArray_SwapPopAt(&w->bodies, index);
    if (index < w->bodies.count && BODIES(w)[index].id != INVALID_ENTITY_ID)
    {
        EntityRegistry_SetBody3dLocation(BODIES(w)[index].id, world->grid_space.object.id, index);
    }
    // Keys name body indices, which have just changed: start the next step cold, with no remembered touches (so no
    // spurious begin or end events), and wake everything so nothing sleeps over the gap.
    w->contacts.count = 0;
    w->active_count = 0;
    w->touches_previous.count = 0;
    if (w->warm)
    {
        MemorySet(w->warm, 0, (size_t)w->warm_capacity * sizeof(World3dWarm));
    }
    for (int i = 0; i < w->bodies.count; i++)
    {
        Body3d_Wake(&BODIES(w)[i]);
    }
    // The id stays allocated (its components with it) but no longer names a body here.
    EntityRegistry_ClearLocation(id);
    return true;
}

bool World3d_RemoveBody(EntityId id)
{
    if (!World3d_DetachBody(id, NULL))
    {
        return false;
    }
    EntityRegistry_ReleaseId(id);
    return true;
}

const World3dEvent *World3d_Events(const World3d *world3d, int *out_count)
{
    if (out_count)
    {
        *out_count = world3d ? world3d->events.count : 0;
    }
    return world3d ? (const World3dEvent *)world3d->events.items : NULL;
}

//----------------------------------------------------------------------------------
// Detection: the static world, planes and spheres
//----------------------------------------------------------------------------------

// What a step's detection needs to know about the world around the bodies.
typedef struct StaticWorld
{
    const Space2d *space;
    float origin_x; // World-local corner of the grid
    float origin_y;
    float restitution;
    float friction;
} StaticWorld;

bool World3d_IsBlockCell(const Space2d *space, int col, int row)
{
    if (col < 0 || row < 0 || col >= space->columns || row >= space->rows)
    {
        return true;
    }
    int index = (row * space->columns) + col;
    if (!Cell_IsPresent(space, index))
    {
        return true;
    }
    const Cell *cell = (const Cell *)((const char *)space->cells.items + ((size_t)index * space->cells.elem_bytes));
    return (cell->flags & CELL_FLAG_SOLID) != 0;
}

// Add one contact (body_b < 0 for the static world); dropped when memory runs out.
static void EmitContact(World3d *w, int body_a, int body_b, Vector3d normal, Vector3d point, float depth, uint64_t key)
{
    if (depth <= 0.0f)
    {
        return;
    }
    Contact3d contact = {.body_a = body_a, .body_b = body_b, .normal = normal, .point = point, .depth0 = depth, .key = key};
    LArray_Push(&w->contacts, &contact);
}

// Body `index` against the plane dot(n, p) = d (n points out of the solid side), piece by piece: a sphere's lowest
// point, or each corner of a box or hull, below it is a contact.
static void CollidePlane(World3d *w, int index, Vector3d n, float d, int key_kind, int key_other)
{
    const Body3d *body = &BODIES(w)[index];
    if (VectorDot_3d(n, body->position) - d > Body3d_BoundingRadius(body))
    {
        return;
    }
    for (int p = 0; p < body->piece_count; p++)
    {
        const Body3dPiecePose pose = Body3d_PiecePose(body, p);
        const float centre_height = VectorDot_3d(n, pose.position) - d;
        if (centre_height > Body3d_PieceRadius(&body->pieces[p]))
        {
            continue;
        }
        const uint64_t key = ContactKey3d(key_kind, index, key_other, 0) | PieceBits(p, 0);
        if (pose.shape == BODY3D_SHAPE_SPHERE)
        {
            float radius = pose.half_extents.x;
            Vector3d point = VectorDiff_3d(pose.position, VectorScale_3d(n, radius));
            EmitContact(w, index, -1, n, point, radius - centre_height, key | FEATURE_SPHERE);
            continue;
        }
        Vector3d corners[2 * BODY3D_MAX_HULL_POINTS];
        int count = Body3d_PoseCorners(&pose, corners);
        for (int k = 0; k < count; k++)
        {
            float height = VectorDot_3d(n, corners[k]) - d;
            if (height < 0.0f)
            {
                EmitContact(w, index, -1, n, corners[k], -height, key | (uint64_t)k);
            }
        }
    }
}

// The nearest face of an axis-aligned block through which the point `p` (inside it) can leave: the open faces only
// (`open` bit 0..5: -x, +x, -y, +y, -z, +z). False when no face is open. Writes the face's outward normal and depth.
static bool NearestOpenFace(Vector3d p, Vector3d min, Vector3d max, unsigned open, Vector3d *out_normal, float *out_depth)
{
    const float depths[6] = {p.x - min.x, max.x - p.x, p.y - min.y, max.y - p.y, p.z - min.z, max.z - p.z};
    const Vector3d normals[6] = {{-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}};
    int best = -1;
    for (int f = 0; f < 6; f++)
    {
        if ((open & (1u << f)) && (best < 0 || depths[f] < depths[best]))
        {
            best = f;
        }
    }
    if (best < 0)
    {
        return false;
    }
    *out_normal = normals[best];
    *out_depth = depths[best];
    return true;
}

// The sign of x, with 0 counted as +.
static float SignOf(float x)
{
    return (x < 0.0f) ? -1.0f : 1.0f;
}

// A sphere piece `s` against a box or hull piece `x` (both placed, Body3d_PiecePose): the normal from `x` toward the
// sphere, the contact point and the depth. Worked out in x's own axes, where a box is (-h, h) on each axis and a hull
// is its footprint times (-h.z, h.z): the nearest point of the shape to the centre, or, with the centre inside, the
// nearest face to leave by. False when they do not touch.
static bool SphereSolidContact(const Body3dPiecePose *s, const Body3dPiecePose *x, Vector3d *out_normal,
                               Vector3d *out_point, float *out_depth)
{
    Basis3d r = Quaternion_ToBasis(x->orientation);
    Vector3d d = VectorDiff_3d(s->position, x->position);
    Vector3d local = {VectorDot_3d(d, r.basis_u), VectorDot_3d(d, r.basis_v), VectorDot_3d(d, r.basis_w)};
    const Vector3d h = x->half_extents;
    const float radius = s->half_extents.x;

    // The nearest point across (x, y): a box clamps; a hull keeps the point when it is inside the footprint, else
    // takes the nearest point of its outline. `inside_depth` / `inside_normal` are the nearest side to leave by.
    Vector2d across = {local.x, local.y};
    bool inside_across = true;
    float inside_depth = INFINITY;
    Vector2d inside_normal = {0.0f, 0.0f};
    if (x->shape == BODY3D_SHAPE_BOX)
    {
        inside_across = fabsf(local.x) < h.x && fabsf(local.y) < h.y;
        across = (Vector2d){fminf(fmaxf(local.x, -h.x), h.x), fminf(fmaxf(local.y, -h.y), h.y)};
        bool by_x = (h.x - fabsf(local.x)) < (h.y - fabsf(local.y));
        inside_depth = by_x ? h.x - fabsf(local.x) : h.y - fabsf(local.y);
        inside_normal = by_x ? (Vector2d){SignOf(local.x), 0.0f} : (Vector2d){0.0f, SignOf(local.y)};
    }
    else
    {
        float best_outside = INFINITY;
        for (int i = 0; i < x->hull_count; i++)
        {
            Vector2d a = x->hull_points[i];
            Vector2d b = x->hull_points[(i + 1) % x->hull_count];
            Vector2d edge = VectorDiff_2d(b, a);
            float length = VectorMagnitude_2d(edge);
            if (length < 1e-9f)
            {
                continue;
            }
            Vector2d outward = {edge.y / length, -edge.x / length}; // Right of a counter-clockwise edge
            float out_distance = ((across.x - a.x) * outward.x) + ((across.y - a.y) * outward.y);
            if (out_distance > 0.0f)
            {
                inside_across = false;
            }
            if (-out_distance < inside_depth)
            {
                inside_depth = -out_distance;
                inside_normal = outward;
            }
            // The nearest point of this edge to the centre (kept when it is the nearest of all edges).
            float t = fminf(fmaxf((((local.x - a.x) * edge.x) + ((local.y - a.y) * edge.y)) / (length * length), 0.0f), 1.0f);
            Vector2d on_edge = {a.x + (edge.x * t), a.y + (edge.y * t)};
            float gap_sq = ((local.x - on_edge.x) * (local.x - on_edge.x)) + ((local.y - on_edge.y) * (local.y - on_edge.y));
            if (gap_sq < best_outside)
            {
                best_outside = gap_sq;
                if (!inside_across || out_distance > 0.0f)
                {
                    across = on_edge;
                }
            }
        }
        if (inside_across)
        {
            across = (Vector2d){local.x, local.y};
        }
    }

    Vector3d nearest = {across.x, across.y, fminf(fmaxf(local.z, -h.z), h.z)};
    Vector3d gap = VectorDiff_3d(local, nearest);
    float distance = VectorMagnitude_3d(gap);
    Vector3d normal_local;
    if (distance > 1e-6f)
    {
        if (distance >= radius)
        {
            return false;
        }
        normal_local = VectorScale_3d(gap, 1.0f / distance);
        *out_depth = radius - distance;
    }
    else
    {
        // The centre is inside: out through the nearest side or cap.
        float cap_depth = h.z - fabsf(local.z);
        if (cap_depth < inside_depth)
        {
            normal_local = (Vector3d){0.0f, 0.0f, SignOf(local.z)};
            *out_depth = radius + cap_depth;
        }
        else
        {
            normal_local = (Vector3d){inside_normal.x, inside_normal.y, 0.0f};
            *out_depth = radius + inside_depth;
        }
    }
    *out_normal = Basis3d_MultiplyVector(r, normal_local);
    *out_point = VectorSum_3d(x->position, Basis3d_MultiplyVector(r, nearest));
    return true;
}

//----------------------------------------------------------------------------------
// Detection: convex polyhedra (boxes, hulls, blocks) by separating axes
//----------------------------------------------------------------------------------
// Two convex solids touch only if their shadows overlap on every axis that could separate them: each face normal of
// either, and the cross product of each edge direction of one with each of the other. The axis with the least overlap
// is the contact normal. On a face axis that face is the reference face: the other solid's face most against it (the
// incident face) is clipped to the reference face's sides, and each clipped point below the reference face is a
// contact (reduced to four). On an edge axis the closest points of the two edges give one contact. Faces are
// preferred over edges (and A's over B's) unless clearly worse, so a resting contact does not flicker between them.
// A solid is any convex polyhedron: its corners, its faces as corner loops, and its edges grouped by direction (parallel
// edges share a group, so each direction is crossed with the other solid's once; the edge that meets is then picked
// from the group, SupportEdge). Prisms (boxes, hulls, blocks) and convex pieces are built into the same form.

#define POLY_MAX_POINTS BODY3D_MAX_HULL_POINTS
#define POLY_MAX_VERTS (2 * POLY_MAX_POINTS) // A prism's 2n; a convex piece has at most BODY3D_MAX_CONVEX_POINTS (24)
#define POLY_MAX_FACES BODY3D_MAX_CONVEX_FACES // A convex piece's at most 44 (a prism's n + 2 is fewer)
#define POLY_MAX_EDGES BODY3D_MAX_CONVEX_EDGES // A convex piece's at most 66 (a prism's 3n is fewer)
#define POLY_MAX_FACE_VERTS BODY3D_MAX_CONVEX_POINTS // Corners of one face (a prism's cap has n <= 16)
#define POLY_MAX_FACE_INDICES (2 * BODY3D_MAX_CONVEX_EDGES) // All faces' corner loops (a prism's 6n is fewer)
#define CLIP_MAX_POINTS (2 * POLY_MAX_VERTS)
_Static_assert(BODY3D_MAX_CONVEX_POINTS <= POLY_MAX_VERTS, "a convex piece's corners must fit a polyhedron");
_Static_assert(POLY_MAX_EDGES < 128, "an edge contact's key holds each edge index in 7 bits");
_Static_assert(POLY_MAX_VERTS <= 32, "a clipped point's id holds an incident corner in 5 bits");

typedef struct Polyhedron
{
    Vector3d centre;
    int vertex_count;
    Vector3d vertex[POLY_MAX_VERTS];
    int face_count;
    Vector3d face_normal[POLY_MAX_FACES]; // Outward unit normals
    float face_offset[POLY_MAX_FACES];    // dot(normal, p) on the face
    bool face_open[POLY_MAX_FACES];       // May be the contact face (false: a block face against another block)
    int face_first[POLY_MAX_FACES + 1];   // Face f's corners are face_index[face_first[f] .. face_first[f + 1])
    int face_index[POLY_MAX_FACE_INDICES]; // Counter-clockwise seen from outside
    int edge_count;
    int edge_v0[POLY_MAX_EDGES];
    int edge_v1[POLY_MAX_EDGES];
    Vector3d edge_dir[POLY_MAX_EDGES];    // Unit
    int edge_group[POLY_MAX_EDGES];       // Its direction group
    int group_count;
    int group_rep[POLY_MAX_EDGES];        // A group's first edge (its direction is the group's)
} Polyhedron;

// The vertex indices of face `f`, in counter-clockwise order seen from outside; returns how many.
static int FaceVertices(const Polyhedron *p, int f, int *out)
{
    const int first = p->face_first[f];
    const int count = p->face_first[f + 1] - first;
    for (int k = 0; k < count; k++)
    {
        out[k] = p->face_index[first + k];
    }
    return count;
}

// A prism: the counter-clockwise footprint `points` (n of them, in the solid's own x, y) from -half_height to
// +half_height along its own z, placed at `centre` with axes `r`. Every face is open.
static void BuildPrism(Polyhedron *p, Vector3d centre, Basis3d r, const Vector2d *points, int n, float half_height)
{
    p->centre = centre;
    Vector3d up = VectorScale_3d(r.basis_w, half_height);
    for (int i = 0; i < n; i++)
    {
        Vector3d across = VectorSum_3d(VectorScale_3d(r.basis_u, points[i].x), VectorScale_3d(r.basis_v, points[i].y));
        p->vertex[i] = VectorSum_3d(centre, VectorDiff_3d(across, up));
        p->vertex[n + i] = VectorSum_3d(centre, VectorSum_3d(across, up));
    }
    // Faces: caps along -z and +z, sides to the right of each counter-clockwise footprint edge.
    p->face_count = n + 2;
    p->face_normal[0] = VectorScale_3d(r.basis_w, -1.0f);
    p->face_normal[1] = r.basis_w;
    for (int i = 0; i < n; i++)
    {
        Vector2d a = points[i];
        Vector2d b = points[(i + 1) % n];
        Vector2d e = VectorNormalize_2d(VectorDiff_2d(b, a));
        p->face_normal[2 + i] = VectorSum_3d(VectorScale_3d(r.basis_u, e.y), VectorScale_3d(r.basis_v, -e.x));
    }
    p->face_offset[0] = VectorDot_3d(p->face_normal[0], p->vertex[0]);
    p->face_offset[1] = VectorDot_3d(p->face_normal[1], p->vertex[n]);
    for (int i = 0; i < n; i++)
    {
        p->face_offset[2 + i] = VectorDot_3d(p->face_normal[2 + i], p->vertex[i]);
    }
    for (int f = 0; f < p->face_count; f++)
    {
        p->face_open[f] = true;
    }
    // Face loops: the bottom (seen from below it runs the other way), the top, then each side.
    p->vertex_count = 2 * n;
    int index = 0;
    p->face_first[0] = index;
    for (int i = 0; i < n; i++)
    {
        p->face_index[index++] = n - 1 - i;
    }
    p->face_first[1] = index;
    for (int i = 0; i < n; i++)
    {
        p->face_index[index++] = n + i;
    }
    for (int i = 0; i < n; i++)
    {
        const int j = (i + 1) % n;
        p->face_first[2 + i] = index;
        p->face_index[index++] = i;
        p->face_index[index++] = j;
        p->face_index[index++] = n + j;
        p->face_index[index++] = n + i;
    }
    p->face_first[n + 2] = index;
    // Edges: the bottom and top outlines, then the uprights. Groups: bottom edge i with top edge n + i (group i), and
    // every upright (group n), so each direction is crossed once.
    p->edge_count = 3 * n;
    p->group_count = n + 1;
    for (int i = 0; i < n; i++)
    {
        p->edge_group[i] = i;
        p->edge_group[n + i] = i;
        p->edge_group[(2 * n) + i] = n;
        p->group_rep[i] = i;
    }
    p->group_rep[n] = 2 * n;
    for (int i = 0; i < n; i++)
    {
        int j = (i + 1) % n;
        p->edge_v0[i] = i;
        p->edge_v1[i] = j;
        p->edge_v0[n + i] = n + i;
        p->edge_v1[n + i] = n + j;
        p->edge_v0[(2 * n) + i] = i;
        p->edge_v1[(2 * n) + i] = n + i;
    }
    for (int e = 0; e < p->edge_count; e++)
    {
        p->edge_dir[e] = VectorNormalize_3d(VectorDiff_3d(p->vertex[p->edge_v1[e]], p->vertex[p->edge_v0[e]]));
    }
}

// A placed convex piece: its corners turned and moved into the world, its faces' normals turned with them, its edges
// and direction groups as the piece has them. Every face is open.
static void BuildConvex(Polyhedron *p, Vector3d centre, Basis3d r, const Body3dConvex *convex)
{
    p->centre = centre;
    p->vertex_count = convex->point_count;
    for (int i = 0; i < convex->point_count; i++)
    {
        p->vertex[i] = VectorSum_3d(centre, Basis3d_MultiplyVector(r, convex->points[i]));
    }
    p->face_count = convex->face_count;
    for (int f = 0; f < convex->face_count; f++)
    {
        p->face_normal[f] = Basis3d_MultiplyVector(r, Body3d_ConvexFaceNormal(convex, f));
        p->face_offset[f] = VectorDot_3d(p->face_normal[f], p->vertex[convex->face_index[convex->face_first[f]]]);
        p->face_open[f] = true;
        p->face_first[f] = convex->face_first[f];
    }
    p->face_first[convex->face_count] = convex->face_first[convex->face_count];
    for (int k = 0; k < convex->face_first[convex->face_count]; k++)
    {
        p->face_index[k] = convex->face_index[k];
    }
    p->edge_count = convex->edge_count;
    p->group_count = convex->group_count;
    for (int g = 0; g < convex->group_count; g++)
    {
        p->group_rep[g] = -1;
    }
    for (int e = 0; e < convex->edge_count; e++)
    {
        p->edge_v0[e] = convex->edge_v0[e];
        p->edge_v1[e] = convex->edge_v1[e];
        p->edge_dir[e] = VectorNormalize_3d(VectorDiff_3d(p->vertex[p->edge_v1[e]], p->vertex[p->edge_v0[e]]));
        p->edge_group[e] = convex->edge_group[e];
        if (p->group_rep[p->edge_group[e]] < 0)
        {
            p->group_rep[p->edge_group[e]] = e;
        }
    }
}

// The polyhedron of a placed box, hull or convex piece.
static void PolyhedronOfPose(const Body3dPiecePose *pose, Polyhedron *out)
{
    Basis3d r = Quaternion_ToBasis(pose->orientation);
    if (pose->shape == BODY3D_SHAPE_CONVEX)
    {
        BuildConvex(out, pose->position, r, pose->convex);
        return;
    }
    if (pose->shape == BODY3D_SHAPE_BOX)
    {
        const Vector3d h = pose->half_extents;
        const Vector2d square[4] = {{-h.x, -h.y}, {h.x, -h.y}, {h.x, h.y}, {-h.x, h.y}};
        BuildPrism(out, pose->position, r, square, 4, h.z);
        return;
    }
    BuildPrism(out, pose->position, r, pose->hull_points, pose->hull_count, pose->half_extents.z);
}

// The smallest and largest of dot(axis, v) over the vertices.
static void ProjectPolyhedron(const Polyhedron *p, Vector3d axis, float *out_min, float *out_max)
{
    float lo = INFINITY, hi = -INFINITY;
    for (int i = 0; i < p->vertex_count; i++)
    {
        float d = VectorDot_3d(axis, p->vertex[i]);
        lo = fminf(lo, d);
        hi = fmaxf(hi, d);
    }
    *out_min = lo;
    *out_max = hi;
}

// A point of a clipped face with an id that names it the same way every step (for warm starting): below 32 an
// incident vertex, else 32 + 32 * (clip plane) + (the id of the edge's first point, low 5 bits).
typedef struct ClipPoint
{
    Vector3d p;
    int id;
} ClipPoint;

// Clip the polygon `in` to the half-space dot(p - origin, n) <= 0 (clip plane number `plane`); returns the points kept.
// A point on the plane is kept once, and an edge only makes a new point when it truly crosses (one end each side), so a
// face lying exactly along a side keeps the same points from step to step.
static int ClipPolygon(const ClipPoint *in, int count, Vector3d origin, Vector3d n, int plane, ClipPoint *out)
{
    int kept = 0;
    for (int i = 0; i < count && kept < CLIP_MAX_POINTS - 1; i++)
    {
        const ClipPoint *p = &in[i];
        const ClipPoint *q = &in[(i + 1) % count];
        float dp = VectorDot_3d(VectorDiff_3d(p->p, origin), n);
        float dq = VectorDot_3d(VectorDiff_3d(q->p, origin), n);
        if (dp <= 0.0f)
        {
            out[kept++] = *p;
        }
        if ((dp < 0.0f && dq > 0.0f) || (dp > 0.0f && dq < 0.0f))
        {
            out[kept++] = (ClipPoint){VectorSum_3d(p->p, VectorScale_3d(VectorDiff_3d(q->p, p->p), dp / (dp - dq))),
                                      32 + (32 * plane) + (p->id & 31)};
        }
    }
    return kept;
}

// Reduce `count` contact candidates (points with their depths) to at most four that hold the manifold: the deepest,
// the furthest from it, the one furthest from the line through those two, and the one furthest on the other side
// (areas measured about the normal `n`). Writes the kept indices; returns how many.
static int ReduceManifold(const ClipPoint *points, const float *depth, int count, Vector3d n, int *out)
{
    if (count <= 4)
    {
        for (int i = 0; i < count; i++)
        {
            out[i] = i;
        }
        return count;
    }
    int a = 0;
    for (int i = 1; i < count; i++)
    {
        a = (depth[i] > depth[a]) ? i : a;
    }
    int b = (a == 0) ? 1 : 0;
    for (int i = 0; i < count; i++)
    {
        Vector3d d = VectorDiff_3d(points[i].p, points[a].p);
        Vector3d db = VectorDiff_3d(points[b].p, points[a].p);
        b = (VectorDot_3d(d, d) > VectorDot_3d(db, db)) ? i : b;
    }
    // Signed area of (a, b, i) about n: one side positive, the other negative.
    int c = -1, e = -1;
    float best_c = 0.0f, best_e = 0.0f;
    Vector3d ab = VectorDiff_3d(points[b].p, points[a].p);
    for (int i = 0; i < count; i++)
    {
        float area = VectorDot_3d(VectorCross_3d(ab, VectorDiff_3d(points[i].p, points[a].p)), n);
        if (area > best_c)
        {
            best_c = area;
            c = i;
        }
        if (area < best_e)
        {
            best_e = area;
            e = i;
        }
    }
    int kept = 0;
    out[kept++] = a;
    out[kept++] = b;
    if (c >= 0)
    {
        out[kept++] = c;
    }
    if (e >= 0)
    {
        out[kept++] = e;
    }
    return kept;
}

// The closest points of segments p0-p1 and q0-q1 (each kept on its segment).
static void ClosestPointsOfSegments(Vector3d p0, Vector3d p1, Vector3d q0, Vector3d q1, Vector3d *out_p, Vector3d *out_q)
{
    Vector3d d1 = VectorDiff_3d(p1, p0);
    Vector3d d2 = VectorDiff_3d(q1, q0);
    Vector3d r = VectorDiff_3d(p0, q0);
    float a = VectorDot_3d(d1, d1);
    float e = VectorDot_3d(d2, d2);
    float f = VectorDot_3d(d2, r);
    float s = 0.0f, t = 0.0f;
    if (a > 1e-12f && e > 1e-12f)
    {
        float b = VectorDot_3d(d1, d2);
        float c = VectorDot_3d(d1, r);
        float denominator = (a * e) - (b * b);
        s = (denominator > 1e-12f) ? fminf(fmaxf(((b * f) - (c * e)) / denominator, 0.0f), 1.0f) : 0.0f;
        t = ((b * s) + f) / e;
        if (t < 0.0f)
        {
            t = 0.0f;
            s = fminf(fmaxf(-c / a, 0.0f), 1.0f);
        }
        else if (t > 1.0f)
        {
            t = 1.0f;
            s = fminf(fmaxf((b - c) / a, 0.0f), 1.0f);
        }
    }
    *out_p = VectorSum_3d(p0, VectorScale_3d(d1, s));
    *out_q = VectorSum_3d(q0, VectorScale_3d(d2, t));
}

// Of the edges in direction group `group`, the one furthest along `l` (`toward_max`) or against it (the first such in
// edge order on a tie).
static int SupportEdge(const Polyhedron *p, int group, Vector3d l, bool toward_max)
{
    int best = -1;
    float best_d = 0.0f;
    for (int e = 0; e < p->edge_count; e++)
    {
        if (p->edge_group[e] != group)
        {
            continue;
        }
        float d = VectorDot_3d(l, p->vertex[p->edge_v0[e]]);
        if (best < 0 || (toward_max ? (d > best_d) : (d < best_d)))
        {
            best_d = d;
            best = e;
        }
    }
    return best;
}

// Whether pushing A along `push` (from B toward A) comes out of an open face of B: it must not follow (within about
// 45 degrees) the outward normal of a closed face (a block's face against another block).
static bool PushLeavesOpenFace(const Polyhedron *b, Vector3d push)
{
    for (int f = 0; f < b->face_count; f++)
    {
        if (!b->face_open[f] && VectorDot_3d(push, b->face_normal[f]) > 0.7f)
        {
            return false;
        }
    }
    return true;
}

// Solid A (body_a) against solid B (body_b, or the static world when < 0), with contacts keyed from `key_base`. Edge
// contacts are used only when `edges` is set (a block's edges meet other blocks or the floor).
static void CollidePolyhedra(World3d *w, int body_a, int body_b, const Polyhedron *a, const Polyhedron *b, bool edges,
                             uint64_t key_base)
{
    const Vector3d between = VectorDiff_3d(b->centre, a->centre); // From A toward B
    float best_face_a = INFINITY, best_face_b = INFINITY, best_edge = INFINITY;
    int face_a = -1, face_b = -1, edge_a = -1, edge_b = -1;
    Vector3d edge_axis = {0};

    // A's faces: how far B reaches below each (its least projection against the face plane).
    for (int f = 0; f < a->face_count; f++)
    {
        float lo, hi;
        ProjectPolyhedron(b, a->face_normal[f], &lo, &hi);
        float overlap = a->face_offset[f] - lo;
        if (overlap < 0.0f)
        {
            return;
        }
        if (overlap < best_face_a && PushLeavesOpenFace(b, VectorScale_3d(a->face_normal[f], -1.0f)))
        {
            best_face_a = overlap;
            face_a = f;
        }
    }
    // B's faces, likewise (only open ones may be the contact face, but every one can separate).
    for (int f = 0; f < b->face_count; f++)
    {
        float lo, hi;
        ProjectPolyhedron(a, b->face_normal[f], &lo, &hi);
        float overlap = b->face_offset[f] - lo;
        if (overlap < 0.0f)
        {
            return;
        }
        if (b->face_open[f] && overlap < best_face_b)
        {
            best_face_b = overlap;
            face_b = f;
        }
    }
    // Edge pairs: each edge direction group of A with each of B (a prism's: its bottom outline's directions, the top
    // repeating them, and one upright); the edge used for a contact is then the one of that direction furthest toward
    // the other solid (SupportEdge).
    for (int ia = 0; ia < a->group_count; ia++)
    {
        for (int jb = 0; jb < b->group_count; jb++)
        {
            const int i_rep = a->group_rep[ia];
            const int j_rep = b->group_rep[jb];
            Vector3d l = VectorCross_3d(a->edge_dir[i_rep], b->edge_dir[j_rep]);
            float length = VectorMagnitude_3d(l);
            if (length < 0.05f)
            {
                // (Nearly) parallel edges, within about 3 degrees: the cross product's direction is mostly rounding
                // error, so it is left to the face normals, which cover it.
                continue;
            }
            l = VectorScale_3d(l, SignOf(VectorDot_3d(l, between)) / length); // From A toward B
            float a_lo, a_hi, b_lo, b_hi;
            ProjectPolyhedron(a, l, &a_lo, &a_hi);
            ProjectPolyhedron(b, l, &b_lo, &b_hi);
            float overlap = a_hi - b_lo;
            if (overlap < 0.0f)
            {
                return;
            }
            if (!edges || overlap >= best_edge)
            {
                continue;
            }
            // The pair only matters if these are the edges that meet: A's edge at its far side along l, B's at its
            // near side (each edge's ends at its solid's extreme, within a hair; l is at right angles to both edges,
            // so each edge's two ends project alike).
            const int i = SupportEdge(a, ia, l, true);
            const int j = SupportEdge(b, jb, l, false);
            float a_reach = VectorDot_3d(l, a->vertex[a->edge_v0[i]]);
            float b_reach = VectorDot_3d(l, b->vertex[b->edge_v0[j]]);
            if (a_reach >= a_hi - 1e-3f && b_reach <= b_lo + 1e-3f)
            {
                best_edge = overlap;
                edge_a = i;
                edge_b = j;
                edge_axis = l;
            }
        }
    }

    // Choose: A's face, else B's face when clearly less overlapped, else an edge pair when clearly less than both.
    const float face_tolerance = 0.98f;
    const float edge_tolerance = 0.95f;
    const float absolute_tolerance = 0.005f;
    bool use_b = face_b >= 0 && best_face_b < (face_tolerance * best_face_a) - absolute_tolerance;
    float best_face = use_b ? best_face_b : best_face_a;
    if (edge_a >= 0 && best_edge < (edge_tolerance * best_face) - absolute_tolerance)
    {
        Vector3d on_a, on_b;
        ClosestPointsOfSegments(a->vertex[a->edge_v0[edge_a]], a->vertex[a->edge_v1[edge_a]], b->vertex[b->edge_v0[edge_b]],
                                b->vertex[b->edge_v1[edge_b]], &on_a, &on_b);
        EmitContact(w, body_a, body_b, VectorScale_3d(edge_axis, -1.0f), VectorScale_3d(VectorSum_3d(on_a, on_b), 0.5f),
                    best_edge, key_base | (uint64_t)((1 << 19) | (edge_a << 7) | edge_b));
        return;
    }
    if ((use_b ? face_b : face_a) < 0)
    {
        return; // Every face that could push is closed (the solid is inside the blocks)
    }

    // Face contact: the reference face, and the incident solid's face most against it.
    const Polyhedron *ref = use_b ? b : a;
    const Polyhedron *inc = use_b ? a : b;
    const int ref_face = use_b ? face_b : face_a;
    const Vector3d n_ref = ref->face_normal[ref_face]; // Out of the reference face, toward the incident solid
    int inc_face = 0;
    for (int f = 1; f < inc->face_count; f++)
    {
        if (VectorDot_3d(inc->face_normal[f], n_ref) < VectorDot_3d(inc->face_normal[inc_face], n_ref))
        {
            inc_face = f;
        }
    }
    int inc_vertices[POLY_MAX_FACE_VERTS];
    int inc_count = FaceVertices(inc, inc_face, inc_vertices);
    ClipPoint polygon[CLIP_MAX_POINTS], clipped[CLIP_MAX_POINTS];
    for (int i = 0; i < inc_count; i++)
    {
        polygon[i] = (ClipPoint){inc->vertex[inc_vertices[i]], inc_vertices[i]};
    }
    // Clip it to each side of the reference face: the plane through each edge, facing outward (edge x normal for a
    // counter-clockwise face).
    int ref_vertices[POLY_MAX_FACE_VERTS];
    int ref_count = FaceVertices(ref, ref_face, ref_vertices);
    int count = inc_count;
    for (int e = 0; e < ref_count && count > 0; e++)
    {
        Vector3d r0 = ref->vertex[ref_vertices[e]];
        Vector3d r1 = ref->vertex[ref_vertices[(e + 1) % ref_count]];
        Vector3d side = VectorNormalize_3d(VectorCross_3d(VectorDiff_3d(r1, r0), n_ref));
        count = ClipPolygon(polygon, count, r0, side, e, clipped);
        for (int i = 0; i < count; i++)
        {
            polygon[i] = clipped[i];
        }
    }

    // The points below the reference face, at most four of them, each half way between the two surfaces. The normal
    // from B toward A is the reference normal when B is the reference solid, else its reverse.
    ClipPoint below[CLIP_MAX_POINTS];
    float depth[CLIP_MAX_POINTS];
    int below_count = 0;
    for (int i = 0; i < count; i++)
    {
        float separation = VectorDot_3d(n_ref, polygon[i].p) - ref->face_offset[ref_face];
        if (separation < 0.0f)
        {
            below[below_count] = (ClipPoint){VectorDiff_3d(polygon[i].p, VectorScale_3d(n_ref, 0.5f * separation)),
                                             polygon[i].id};
            depth[below_count++] = -separation;
        }
    }
    int kept[4];
    int kept_count = ReduceManifold(below, depth, below_count, n_ref, kept);
    Vector3d normal = use_b ? n_ref : VectorScale_3d(n_ref, -1.0f);
    for (int i = 0; i < kept_count; i++)
    {
        const ClipPoint *p = &below[kept[i]];
        EmitContact(w, body_a, body_b, normal, p->p, depth[kept[i]],
                    key_base | (uint64_t)(((use_b ? 1 : 0) << 18) | (ref_face << 10) | (p->id & 0x3FF)));
    }
}

// Body `index` against the block of cell (col, row). A sphere touches its nearest point (or, when its centre is inside,
// leaves by the nearest open face); a box or hull is collided as a solid against the block (CollidePolyhedra), with
// only the block's open faces as contact faces. Faces against other blocks are closed (see World3d_IsBlockCell).
static void CollideBlock(World3d *w, const StaticWorld *world, int index, int col, int row)
{
    const Body3d *body = &BODIES(w)[index];
    const Space2d *space = world->space;
    const int cell = (row * space->columns) + col;
    Vector3d min = {world->origin_x + (float)col, world->origin_y + (float)row, 0.0f};
    Vector3d max = {min.x + 1.0f, min.y + 1.0f, WORLD3D_BLOCK_HEIGHT};
    // Open faces: the four sides where the neighbour is not a block, and the top (the bottom stands on the floor).
    bool open_west = !World3d_IsBlockCell(space, col - 1, row);
    bool open_east = !World3d_IsBlockCell(space, col + 1, row);
    bool open_south = !World3d_IsBlockCell(space, col, row - 1);
    bool open_north = !World3d_IsBlockCell(space, col, row + 1);

    // The block as a four-sided prism: its footprint's edges run -y, +x, +y, -x sides in turn (BuildPrism's side
    // faces 2 .. 5), its bottom stands on the floor (closed) and its top is open. Built once for every piece.
    const Vector2d square[4] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}};
    Polyhedron block;
    bool block_built = false;

    for (int p = 0; p < body->piece_count; p++)
    {
        const Body3dPiecePose pose = Body3d_PiecePose(body, p);
        const uint64_t key = ContactKey3d(KEY_KIND_BLOCK, index, cell, 0) | PieceBits(p, 0);
        // The piece's nearest point of the block's box: none of it can touch when that is beyond its reach.
        const Vector3d c = pose.position;
        Vector3d nearest = {fminf(fmaxf(c.x, min.x), max.x), fminf(fmaxf(c.y, min.y), max.y), fminf(fmaxf(c.z, min.z), max.z)};
        Vector3d gap = VectorDiff_3d(c, nearest);
        float distance = VectorMagnitude_3d(gap);
        if (distance >= Body3d_PieceRadius(&body->pieces[p]))
        {
            continue;
        }
        if (pose.shape == BODY3D_SHAPE_SPHERE)
        {
            unsigned open = (1u << 5) | (open_west ? 1u : 0u) | (open_east ? 2u : 0u) | (open_south ? 4u : 0u) |
                            (open_north ? 8u : 0u);
            const float radius = pose.half_extents.x;
            Vector3d normal;
            float depth;
            if (distance > 1e-6f)
            {
                normal = VectorScale_3d(gap, 1.0f / distance);
                depth = radius - distance;
            }
            else if (NearestOpenFace(c, min, max, open, &normal, &depth))
            {
                depth += radius;
            }
            else
            {
                continue;
            }
            EmitContact(w, index, -1, normal, nearest, depth, key | FEATURE_SPHERE);
            continue;
        }
        if (!block_built)
        {
            BuildPrism(&block, (Vector3d){(min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f, WORLD3D_BLOCK_HEIGHT * 0.5f},
                       (Basis3d){{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}, square, 4,
                       WORLD3D_BLOCK_HEIGHT * 0.5f);
            block.face_open[0] = false;
            block.face_open[2] = open_south;
            block.face_open[3] = open_east;
            block.face_open[4] = open_north;
            block.face_open[5] = open_west;
            block_built = true;
        }
        Polyhedron solid;
        PolyhedronOfPose(&pose, &solid);
        CollidePolyhedra(w, index, -1, &solid, &block, false, key);
    }
}

//----------------------------------------------------------------------------------
// Matter bodies: collision by their cells
//----------------------------------------------------------------------------------
// A 3D matter body (world/matter_body.h) collides by its CELLS, not by its pieces: by the collision boxes of its grid's
// chunks (MatterGrid_ChunkBoxes), so its holes and dents collide as they are drawn. Only the boxes near the other side
// are tested. A box's faces inside the matter are closed (as a block's against its neighbours), so nothing is pushed out
// through them. Its pieces (the hull) still serve everything else a shape is used for (the static blocks, shadows,
// picking). The pair's body order is kept (body A the lower index), as the touch events read it.

// The cells `body` collides by, or NULL for a body that collides by its pieces.
static MatterGrid *CellsOf(const Body3d *body)
{
    if (body->id == INVALID_ENTITY_ID)
    {
        return NULL;
    }
    const MatterComponent *matter = EntityRegistry_GetMatter(body->id);
    return matter ? MatterGrid_Get(matter->grid) : NULL;
}

// How far the grid's box reaches from the body's centre of mass (the grid is placed in the body's axes from it): its
// furthest corner.
static float CellsReach(const MatterGrid *grid)
{
    const float s = grid->cell_size;
    const Vector3d lo = grid->origin;
    const Vector3d hi = {lo.x + (s * (float)grid->dim_x), lo.y + (s * (float)grid->dim_y), lo.z + (s * (float)grid->dim_z)};
    const float x = fmaxf(fabsf(lo.x), fabsf(hi.x));
    const float y = fmaxf(fabsf(lo.y), fabsf(hi.y));
    const float z = fmaxf(fabsf(lo.z), fabsf(hi.z));
    return sqrtf((x * x) + (y * y) + (z * z));
}

// The body's reach for the broad phase and the pair and plane tests: its bounding radius, widened for a matter body to
// its cells' box (the hull, taken in 14 directions, can sit a little inside the outermost cells).
static float BodyReach(const Body3d *body)
{
    const float radius = Body3d_BoundingRadius(body);
    const MatterGrid *cells = CellsOf(body);
    return cells ? fmaxf(radius, CellsReach(cells)) : radius;
}

// The name of chunk `chunk`'s box `box` (a chunk's boxes are fewer than its 4096 cells, so 12 bits hold the box).
static uint32_t CellBoxId(int chunk, int box)
{
    return ((uint32_t)chunk << 12) | (uint32_t)box;
}

// The piece bits of a contact between a piece named `piece_id` and the cell box `box_id`: both hashed into the 10 bits
// of PieceBits. A pair of contacts may rarely share a key; that only gives them one warm start between them.
static uint64_t CellPairBits(uint32_t piece_id, uint32_t box_id)
{
    uint32_t h = (piece_id * 0x9E3779B1u) ^ (box_id * 0x85EBCA77u);
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    return (uint64_t)(h & 0x3FFu) << 20;
}

// A collision box of `grid` (the cells of `body`, whose axes are `axes`) placed in the world as a box pose: chunk
// `chunk`'s box `box`.
static Body3dPiecePose CellBoxPose(const Body3d *body, Basis3d axes, const MatterGrid *grid, int chunk,
                                   const MatterCellBox *box)
{
    int first[3];
    MatterGrid_ChunkFirstCell(grid, chunk, first);
    const float s = grid->cell_size;
    // Its centre in the body's axes: the middle of cells first + lo .. first + hi.
    const Vector3d local = {grid->origin.x + (s * 0.5f * (float)((2 * first[0]) + box->lo[0] + box->hi[0] + 1)),
                            grid->origin.y + (s * 0.5f * (float)((2 * first[1]) + box->lo[1] + box->hi[1] + 1)),
                            grid->origin.z + (s * 0.5f * (float)((2 * first[2]) + box->lo[2] + box->hi[2] + 1))};
    const Vector3d offset = VectorSum_3d(VectorSum_3d(VectorScale_3d(axes.basis_u, local.x), VectorScale_3d(axes.basis_v, local.y)),
                                         VectorScale_3d(axes.basis_w, local.z));
    Body3dPiecePose pose = {0};
    pose.shape = BODY3D_SHAPE_BOX;
    pose.position = VectorSum_3d(body->position, offset);
    pose.orientation = body->orientation;
    pose.half_extents = (Vector3d){s * 0.5f * (float)(box->hi[0] - box->lo[0] + 1), s * 0.5f * (float)(box->hi[1] - box->lo[1] + 1),
                                   s * 0.5f * (float)(box->hi[2] - box->lo[2] + 1)};
    return pose;
}

// The solid of a placed cell box, its faces inside the matter (`closed`, MatterCellBox) closed.
static void CellBoxPolyhedron(const Body3dPiecePose *pose, uint8_t closed, Polyhedron *out)
{
    const Vector3d h = pose->half_extents;
    const Vector2d square[4] = {{-h.x, -h.y}, {h.x, -h.y}, {h.x, h.y}, {-h.x, h.y}};
    BuildPrism(out, pose->position, Quaternion_ToBasis(pose->orientation), square, 4, h.z);
    // The prism's faces are -z, +z, then the sides of the footprint's edges in turn (-y, +x, +y, -x); the closed bits
    // are in MatterFace order (+x, -x, +y, -y, +z, -z).
    static const int kPrismFace[MATTER_FACE_DIRECTIONS] = {3, 5, 4, 2, 1, 0};
    for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
    {
        if (closed & (1u << d))
        {
            out->face_open[kPrismFace[d]] = false;
        }
    }
}

// Piece `pose` of body `other` (bounding radius `reach`; `piece_id` names it in the contact keys) against the cells
// `grid` of the matter body `matter`: each collision box whose cells the piece's bounding box (in the grid's cells)
// overlaps, tested as a solid with its inner faces closed (a sphere by its nearest point). Contacts are keyed from
// `pair`, the pair's key, and keep its body order (body A the lower index).
static void CollidePieceWithCells(World3d *w, int other, const Body3dPiecePose *pose, float reach, uint32_t piece_id,
                                  int matter, MatterGrid *grid, uint64_t pair)
{
    const Body3d *body = &BODIES(w)[matter];
    const Basis3d axes = Quaternion_ToBasis(body->orientation);
    // The piece's centre in the body's axes, then the cells its bounding box covers.
    const Vector3d from_body = VectorDiff_3d(pose->position, body->position);
    const float local[3] = {VectorDot_3d(from_body, axes.basis_u), VectorDot_3d(from_body, axes.basis_v),
                            VectorDot_3d(from_body, axes.basis_w)};
    const float origin[3] = {grid->origin.x, grid->origin.y, grid->origin.z};
    const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
    const float s = grid->cell_size;
    int lo[3], hi[3];
    for (int a = 0; a < 3; a++)
    {
        lo[a] = (int)floorf((local[a] - reach - origin[a]) / s);
        hi[a] = (int)floorf((local[a] + reach - origin[a]) / s);
        lo[a] = (lo[a] < 0) ? 0 : lo[a];
        hi[a] = (hi[a] >= dims[a]) ? dims[a] - 1 : hi[a];
        if (lo[a] > hi[a])
        {
            return; // Beyond the grid's box
        }
    }
    const bool is_sphere = pose->shape == BODY3D_SHAPE_SPHERE;
    Polyhedron solid;
    if (!is_sphere)
    {
        PolyhedronOfPose(pose, &solid);
    }
    const int first_contact = w->contacts.count;
    for (int cz = lo[2] >> MATTER_CHUNK_SHIFT; cz <= hi[2] >> MATTER_CHUNK_SHIFT; cz++)
    {
        for (int cy = lo[1] >> MATTER_CHUNK_SHIFT; cy <= hi[1] >> MATTER_CHUNK_SHIFT; cy++)
        {
            for (int cx = lo[0] >> MATTER_CHUNK_SHIFT; cx <= hi[0] >> MATTER_CHUNK_SHIFT; cx++)
            {
                const int chunk = ((cz * grid->chunks_y) + cy) * grid->chunks_x + cx;
                int count = 0;
                const MatterCellBox *boxes = MatterGrid_ChunkBoxes(grid, chunk, &count);
                int first[3];
                MatterGrid_ChunkFirstCell(grid, chunk, first);
                for (int i = 0; i < count; i++)
                {
                    const MatterCellBox *box = &boxes[i];
                    // Only boxes whose cells meet the piece's.
                    bool meets = true;
                    for (int a = 0; a < 3 && meets; a++)
                    {
                        meets = (first[a] + box->hi[a] >= lo[a]) && (first[a] + box->lo[a] <= hi[a]);
                    }
                    if (!meets)
                    {
                        continue;
                    }
                    const Body3dPiecePose cell = CellBoxPose(body, axes, grid, chunk, box);
                    const uint64_t key = pair | CellPairBits(piece_id, CellBoxId(chunk, i));
                    if (is_sphere)
                    {
                        Vector3d normal, point;
                        float depth;
                        if (SphereSolidContact(pose, &cell, &normal, &point, &depth))
                        {
                            EmitContact(w, other, matter, normal, point, depth, key | FEATURE_SPHERE);
                        }
                        continue;
                    }
                    Polyhedron cell_solid;
                    CellBoxPolyhedron(&cell, box->closed, &cell_solid);
                    CollidePolyhedra(w, other, matter, &solid, &cell_solid, true, key);
                }
            }
        }
    }
    // The contacts came out with the other body as A (the normal from the matter toward it); when the matter body is
    // the lower index it is the pair's A, so they are turned round.
    if (matter < other)
    {
        for (int i = first_contact; i < w->contacts.count; i++)
        {
            Contact3d *k = &CONTACTS(w)[i];
            k->body_a = matter;
            k->body_b = other;
            k->normal = VectorScale_3d(k->normal, -1.0f);
        }
    }
}

// SAMPLED SURFACE CELLS (two matter bodies). The body with fewer cells, the SAMPLER, is tested cell by cell against the
// other's grid (the TARGET) with direct lookups instead of box-against-box tests: each cell on its surface (a cell of one
// of its collision boxes on a face the box leaves open) is a ball of half a cell at the cell's centre. Its centre is put
// in the target's cells: when that cell holds matter, the ball is in by the distance out through the cell's nearest
// open face plus its radius, along that face's direction; otherwise it is a ball against each cube of matter it can
// reach (across a face, an edge or a corner), in by its radius less the distance to the cube's nearest point, along the
// line from that point to its centre. The deepest such overlap is the sample's contact, keyed
// by the sampler's cell (so it keeps its warm start). A ragged pile so costs a few lookups per surface cell rather than
// thousands of solid tests; the pair's contacts are then cut to the contact limit like any matter pair's.

// The direction of face d (MatterFace order: +x, -x, +y, -y, +z, -z) as a unit vector of the grid's axes.
static Vector3d FaceDirection(int d)
{
    static const Vector3d directions[MATTER_FACE_DIRECTIONS] = {{1.0f, 0.0f, 0.0f},  {-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f},
                                                                {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},  {0.0f, 0.0f, -1.0f}};
    return directions[d];
}

// One sample of the sampler (a ball of `radius` at world-local `centre`) against the target's cells `grid` (body
// `target`, axes `axes`): its overlap depth (0: none) and the target's outward normal there (world-local, unit), into
// *out_normal. A ball whose centre is in an empty cell is tested against every cube of matter its bounding box
// reaches, by the cube's nearest point, so the cubes across an edge or a corner hold it as well as those across a face.
static float SampleAgainstCells(const Body3d *target, Basis3d axes, const MatterGrid *grid, Vector3d centre, float radius,
                                Vector3d *out_normal)
{
    // The centre in the target's cells, in cell units from cell (0, 0, 0)'s minimum corner.
    const Vector3d from = VectorDiff_3d(centre, target->position);
    const float s = grid->cell_size;
    const float q[3] = {(VectorDot_3d(from, axes.basis_u) - grid->origin.x) / s,
                        (VectorDot_3d(from, axes.basis_v) - grid->origin.y) / s,
                        (VectorDot_3d(from, axes.basis_w) - grid->origin.z) / s};
    const int c[3] = {(int)floorf(q[0]), (int)floorf(q[1]), (int)floorf(q[2])};
    const float r = radius / s; // The radius in the target's cells
    float best = 0.0f;
    Vector3d best_normal = {0.0f, 0.0f, 0.0f}; // In the target's axes, out of the matter toward the sample
    if (MatterGrid_IsSolid(grid, c[0], c[1], c[2]))
    {
        // Inside matter: out through the nearest face that leads to no matter.
        float nearest = INFINITY;
        for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
        {
            const int a = d / 2, sign = (d % 2 == 0) ? 1 : -1;
            int n[3] = {c[0], c[1], c[2]};
            n[a] += sign;
            if (MatterGrid_IsSolid(grid, n[0], n[1], n[2]))
            {
                continue;
            }
            const float distance = (sign > 0) ? ((float)(c[a] + 1) - q[a]) : (q[a] - (float)c[a]);
            if (distance < nearest)
            {
                nearest = distance;
                best_normal = FaceDirection(d);
            }
        }
        best = isfinite(nearest) ? nearest + r : 0.0f; // A cell buried on every side: other samples meet the surface
    }
    else
    {
        // In an empty cell (or outside the grid): the ball against every cube of matter its box reaches, by the
        // cube's nearest point to the centre. That takes in the cubes across an edge or a corner as well as those
        // across a face, so a ball over the very edge of a ledge still rests on it (its normal then turns round the
        // edge); over a flat surface the cube straight under it is the nearest, so the normal stays the face's.
        int lo[3], hi[3];
        for (int a = 0; a < 3; a++)
        {
            lo[a] = (int)floorf(q[a] - r);
            hi[a] = (int)floorf(q[a] + r);
        }
        for (int z = lo[2]; z <= hi[2]; z++)
        {
            for (int y = lo[1]; y <= hi[1]; y++)
            {
                for (int x = lo[0]; x <= hi[0]; x++)
                {
                    if (!MatterGrid_IsSolid(grid, x, y, z))
                    {
                        continue;
                    }
                    // The cube's nearest point: the centre clamped to it, axis by axis.
                    const int cell[3] = {x, y, z};
                    Vector3d away = {0.0f, 0.0f, 0.0f};
                    float *components[3] = {&away.x, &away.y, &away.z};
                    for (int a = 0; a < 3; a++)
                    {
                        const float nearest = fminf(fmaxf(q[a], (float)cell[a]), (float)(cell[a] + 1));
                        *components[a] = q[a] - nearest;
                    }
                    const float distance = sqrtf(VectorDot_3d(away, away));
                    const float depth = r - distance;
                    if (depth <= best)
                    {
                        continue;
                    }
                    best = depth;
                    // Out of the cube toward the centre (on the cube's surface exactly: from its middle).
                    best_normal = (distance > 1e-6f)
                                      ? VectorScale_3d(away, 1.0f / distance)
                                      : VectorNormalize_3d((Vector3d){q[0] - ((float)x + 0.5f), q[1] - ((float)y + 0.5f),
                                                                      q[2] - ((float)z + 0.5f)});
                }
            }
        }
    }
    if (best <= 0.0f)
    {
        return 0.0f;
    }
    *out_normal = VectorSum_3d(VectorSum_3d(VectorScale_3d(axes.basis_u, best_normal.x), VectorScale_3d(axes.basis_v, best_normal.y)),
                               VectorScale_3d(axes.basis_w, best_normal.z));
    return best * s;
}

// The pair a < b of matter bodies by sampled surface cells (see above): `sampler` (a or b, cells `samples`) against
// `target` (the other, cells `cells`). Contacts keep the pair's order (A the lower index, the normal from B toward A).
static void CollideSampledCells(World3d *w, int a, int sampler, MatterGrid *samples, int target, MatterGrid *cells,
                                uint64_t pair)
{
    const Body3d *body_s = &BODIES(w)[sampler];
    const Body3d *body_t = &BODIES(w)[target];
    const Basis3d axes_s = Quaternion_ToBasis(body_s->orientation);
    const Basis3d axes_t = Quaternion_ToBasis(body_t->orientation);
    const float reach_t = BodyReach(body_t);
    const float s = samples->cell_size;
    const float radius = s * 0.5f;
    const float chunk_reach = s * (float)MATTER_CHUNK_EDGE * 0.8661f; // Half the diagonal of 16 cells, a hair over
    const int chunk_count = MatterGrid_ChunkCount(samples);
    for (int c = 0; c < chunk_count; c++)
    {
        if (samples->chunks[c].count == 0)
        {
            continue;
        }
        // The whole chunk first, then each of its boxes, against the target's reach.
        const MatterCellBox whole = {.lo = {0, 0, 0}, .hi = {MATTER_CHUNK_MASK, MATTER_CHUNK_MASK, MATTER_CHUNK_MASK}};
        const Body3dPiecePose chunk_pose = CellBoxPose(body_s, axes_s, samples, c, &whole);
        const Vector3d chunk_gap = VectorDiff_3d(chunk_pose.position, body_t->position);
        if (VectorDot_3d(chunk_gap, chunk_gap) >= (chunk_reach + reach_t) * (chunk_reach + reach_t))
        {
            continue;
        }
        int count = 0;
        const MatterCellBox *boxes = MatterGrid_ChunkBoxes(samples, c, &count);
        int first[3];
        MatterGrid_ChunkFirstCell(samples, c, first);
        for (int i = 0; i < count; i++)
        {
            const MatterCellBox *box = &boxes[i];
            const Body3dPiecePose pose = CellBoxPose(body_s, axes_s, samples, c, box);
            const float box_reach = VectorMagnitude_3d(pose.half_extents) + radius;
            const Vector3d gap = VectorDiff_3d(pose.position, body_t->position);
            if (VectorDot_3d(gap, gap) >= (box_reach + reach_t) * (box_reach + reach_t))
            {
                continue;
            }
            // The box's cells on each open face (a cell on two open faces is taken by the first of them only).
            for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
            {
                if (box->closed & (1u << d))
                {
                    continue;
                }
                const int axis = d / 2;
                const int u = (axis + 1) % 3, v = (axis + 2) % 3;
                int cell[3];
                cell[axis] = (d % 2 == 0) ? box->hi[axis] : box->lo[axis];
                for (cell[v] = box->lo[v]; cell[v] <= box->hi[v]; cell[v]++)
                {
                    for (cell[u] = box->lo[u]; cell[u] <= box->hi[u]; cell[u]++)
                    {
                        bool earlier = false;
                        for (int e = 0; e < d && !earlier; e++)
                        {
                            const int ea = e / 2;
                            earlier = !(box->closed & (1u << e)) && ea != axis &&
                                      cell[ea] == ((e % 2 == 0) ? box->hi[ea] : box->lo[ea]);
                        }
                        if (earlier)
                        {
                            continue;
                        }
                        // The sample: the cell's centre in the world.
                        const int x = first[0] + cell[0], y = first[1] + cell[1], z = first[2] + cell[2];
                        const Vector3d local = {samples->origin.x + (s * ((float)x + 0.5f)),
                                                samples->origin.y + (s * ((float)y + 0.5f)),
                                                samples->origin.z + (s * ((float)z + 0.5f))};
                        const Vector3d centre =
                            VectorSum_3d(body_s->position,
                                         VectorSum_3d(VectorSum_3d(VectorScale_3d(axes_s.basis_u, local.x),
                                                                   VectorScale_3d(axes_s.basis_v, local.y)),
                                                      VectorScale_3d(axes_s.basis_w, local.z)));
                        Vector3d normal; // The target's outward normal: from the target toward the sampler
                        const float depth = SampleAgainstCells(body_t, axes_t, cells, centre, radius, &normal);
                        if (depth <= 0.0f)
                        {
                            continue;
                        }
                        // Halfway between the ball's deepest point and the target's surface.
                        const Vector3d point = VectorDiff_3d(centre, VectorScale_3d(normal, radius - (depth * 0.5f)));
                        const uint64_t key = pair | CellPairBits((uint32_t)MatterGrid_Index(samples, x, y, z), 0x5A3u);
                        // The pair's normal runs from B toward A: the target's outward normal when the sampler is A.
                        const Vector3d pair_normal = (sampler == a) ? normal : VectorScale_3d(normal, -1.0f);
                        EmitContact(w, a, (sampler == a) ? target : sampler, pair_normal, point, depth, key);
                    }
                }
            }
        }
    }
}

// Bodies a and b (a < b), at least one a matter body (`cells_a`, `cells_b`: their cells, or NULL), against each other.
// A body of pieces: each of its pieces near the matter body against the cells. Two matter bodies: the one with fewer
// cells samples its surface cells against the other's grid (CollideSampledCells).
static void CollideMatterPair(World3d *w, int a, int b, MatterGrid *cells_a, MatterGrid *cells_b)
{
    const uint64_t pair = ContactKey3d(KEY_KIND_PAIR, a, b, 0);
    if (cells_a && cells_b)
    {
        // Two matter bodies: the one with fewer cells samples its surface against the other's cells.
        if (cells_a->solid_count <= cells_b->solid_count)
        {
            CollideSampledCells(w, a, a, cells_a, b, cells_b, pair);
        }
        else
        {
            CollideSampledCells(w, a, b, cells_b, a, cells_a, pair);
        }
        return;
    }
    const int matter = cells_a ? a : b;
    const int other = cells_a ? b : a;
    MatterGrid *grid = cells_a ? cells_a : cells_b;
    const Body3d *body_m = &BODIES(w)[matter];
    const Body3d *body_o = &BODIES(w)[other];
    const float matter_reach = BodyReach(body_m);
    for (int p = 0; p < body_o->piece_count; p++)
    {
        const Body3dPiecePose pose = Body3d_PiecePose(body_o, p);
        const float reach = Body3d_PieceRadius(&body_o->pieces[p]);
        const Vector3d gap = VectorDiff_3d(pose.position, body_m->position);
        if (VectorDot_3d(gap, gap) < (reach + matter_reach) * (reach + matter_reach))
        {
            CollidePieceWithCells(w, other, &pose, reach, (uint32_t)p, matter, grid, pair);
        }
    }
}

// Matter body `index` (cells `grid`) against the plane dot(n, p) = d, as CollidePlane does for pieces: each corner of a
// collision box below the plane is a contact. Only chunks and boxes that reach the plane are looked at. The box and the
// corner are named in the key's feature (27 bits for the box, 3 for the corner).
static void CollidePlaneCells(World3d *w, int index, MatterGrid *grid, Vector3d n, float d, int key_kind, int key_other)
{
    const Body3d *body = &BODIES(w)[index];
    if (VectorDot_3d(n, body->position) - d > BodyReach(body))
    {
        return;
    }
    const Basis3d axes = Quaternion_ToBasis(body->orientation);
    const uint64_t base = ContactKey3d(key_kind, index, key_other, 0);
    const float chunk_reach = grid->cell_size * (float)MATTER_CHUNK_EDGE * 0.8661f; // Half a chunk's diagonal, a hair over
    const int chunk_count = MatterGrid_ChunkCount(grid);
    for (int c = 0; c < chunk_count; c++)
    {
        if (grid->chunks[c].count == 0)
        {
            continue;
        }
        const MatterCellBox whole = {.lo = {0, 0, 0}, .hi = {MATTER_CHUNK_MASK, MATTER_CHUNK_MASK, MATTER_CHUNK_MASK}};
        const Body3dPiecePose chunk_pose = CellBoxPose(body, axes, grid, c, &whole);
        if (VectorDot_3d(n, chunk_pose.position) - d > chunk_reach)
        {
            continue;
        }
        int count = 0;
        const MatterCellBox *boxes = MatterGrid_ChunkBoxes(grid, c, &count);
        for (int i = 0; i < count; i++)
        {
            const Body3dPiecePose pose = CellBoxPose(body, axes, grid, c, &boxes[i]);
            if (VectorDot_3d(n, pose.position) - d > VectorMagnitude_3d(pose.half_extents))
            {
                continue;
            }
            const uint64_t key = base | ((uint64_t)(CellBoxId(c, i) & 0x7FFFFFFu) << 3);
            Vector3d corners[2 * BODY3D_MAX_HULL_POINTS];
            const int corner_count = Body3d_PoseCorners(&pose, corners);
            for (int k = 0; k < corner_count; k++)
            {
                const float height = VectorDot_3d(n, corners[k]) - d;
                if (height < 0.0f)
                {
                    EmitContact(w, index, -1, n, corners[k], -height, key | (uint64_t)k);
                }
            }
        }
    }
}

// Body `index` against the plane dot(n, p) = d: by its cells when it is a matter body (`cells`), else by its pieces.
static void CollidePlaneOf(World3d *w, int index, MatterGrid *cells, Vector3d n, float d, int key_kind, int key_other)
{
    if (cells)
    {
        CollidePlaneCells(w, index, cells, n, d, key_kind, key_other);
    }
    else
    {
        CollidePlane(w, index, n, d, key_kind, key_other);
    }
}

// Body `index` against the static world: the floor, the four border walls, and the blocks its bounds overlap. A matter
// body meets the floor and walls by its cells, and the blocks by its pieces.
static void CollideStatic(World3d *w, const StaticWorld *world, int index)
{
    const Body3d *body = &BODIES(w)[index];
    const Space2d *space = world->space;
    const float x0 = world->origin_x;
    const float y0 = world->origin_y;
    const float x1 = x0 + (float)space->columns;
    const float y1 = y0 + (float)space->rows;
    MatterGrid *cells = CellsOf(body);

    CollidePlaneOf(w, index, cells, (Vector3d){0.0f, 0.0f, 1.0f}, 0.0f, KEY_KIND_FLOOR, 0);
    // The walls and blocks are the world's container, a WALL with the default mask, as in 2D (world_contacts.c): a body
    // meets them only when its mask holds WALL and its roles are in the container's mask. The floor is the ground, which
    // every body stands on.
    if (!(body->flags.collision_role_mask & ENTITY_ROLE_WALL) || !(ENTITY_DEFAULT_COLLISION_ROLE_MASK & body->flags.roles))
    {
        return;
    }
    CollidePlaneOf(w, index, cells, (Vector3d){1.0f, 0.0f, 0.0f}, x0, KEY_KIND_WALL, 0);
    CollidePlaneOf(w, index, cells, (Vector3d){-1.0f, 0.0f, 0.0f}, -x1, KEY_KIND_WALL, 1);
    CollidePlaneOf(w, index, cells, (Vector3d){0.0f, 1.0f, 0.0f}, y0, KEY_KIND_WALL, 2);
    CollidePlaneOf(w, index, cells, (Vector3d){0.0f, -1.0f, 0.0f}, -y1, KEY_KIND_WALL, 3);

    // Blocks: the cells under the body's bounding sphere, when it reaches down into the blocks' height.
    const float reach = BodyReach(body);
    if (body->position.z - reach >= WORLD3D_BLOCK_HEIGHT)
    {
        return;
    }
    int col_min = (int)floorf(body->position.x - reach - x0);
    int col_max = (int)floorf(body->position.x + reach - x0);
    int row_min = (int)floorf(body->position.y - reach - y0);
    int row_max = (int)floorf(body->position.y + reach - y0);
    col_min = col_min < 0 ? 0 : col_min;
    row_min = row_min < 0 ? 0 : row_min;
    col_max = col_max >= space->columns ? space->columns - 1 : col_max;
    row_max = row_max >= space->rows ? space->rows - 1 : row_max;
    for (int row = row_min; row <= row_max; row++)
    {
        for (int col = col_min; col <= col_max; col++)
        {
            if (World3d_IsBlockCell(space, col, row))
            {
                CollideBlock(w, world, index, col, row);
            }
        }
    }
}

// The point of segment a-b nearest to `p`.
static Vector3d NearestOnSegment(Vector3d p, Vector3d a, Vector3d b)
{
    Vector3d ab = VectorDiff_3d(b, a);
    float length_sq = VectorDot_3d(ab, ab);
    float t = (length_sq > 1e-12f) ? fminf(fmaxf(VectorDot_3d(VectorDiff_3d(p, a), ab) / length_sq, 0.0f), 1.0f) : 0.0f;
    return VectorSum_3d(a, VectorScale_3d(ab, t));
}

// A sphere piece `s` against a placed convex piece `x`: the normal from x toward the sphere, the contact point (on x's
// surface) and the depth. With the centre inside x (behind every face), it leaves by the face it is nearest to;
// otherwise the nearest point of x is the centre's drop onto a face it lies in front of and within, or else the nearest
// point of an edge (which covers the corners). False when they do not touch.
static bool SphereConvexContact(const Body3dPiecePose *s, const Body3dPiecePose *x, Vector3d *out_normal,
                                Vector3d *out_point, float *out_depth)
{
    Polyhedron solid;
    PolyhedronOfPose(x, &solid);
    const Vector3d c = s->position;
    const float radius = s->half_extents.x;
    int nearest_face = 0;
    float nearest_height = -INFINITY;
    for (int f = 0; f < solid.face_count; f++)
    {
        float height = VectorDot_3d(solid.face_normal[f], c) - solid.face_offset[f];
        if (height > radius)
        {
            return false; // Beyond a face by more than the radius: apart
        }
        if (height > nearest_height)
        {
            nearest_height = height;
            nearest_face = f;
        }
    }
    if (nearest_height <= 0.0f)
    {
        // Inside: out through the nearest face.
        *out_normal = solid.face_normal[nearest_face];
        *out_point = VectorDiff_3d(c, VectorScale_3d(*out_normal, nearest_height));
        *out_depth = radius - nearest_height;
        return true;
    }
    // Outside: the nearest point of the surface.
    Vector3d best = ZERO_VECTOR_3D;
    float best_sq = INFINITY;
    for (int f = 0; f < solid.face_count; f++)
    {
        const Vector3d n = solid.face_normal[f];
        const float height = VectorDot_3d(n, c) - solid.face_offset[f];
        if (height <= 0.0f)
        {
            continue;
        }
        // The drop onto the face's plane counts when it is inside the face (left of every edge of the loop).
        const Vector3d drop = VectorDiff_3d(c, VectorScale_3d(n, height));
        int ids[POLY_MAX_FACE_VERTS];
        const int count = FaceVertices(&solid, f, ids);
        bool inside = true;
        for (int k = 0; k < count && inside; k++)
        {
            const Vector3d a = solid.vertex[ids[k]];
            const Vector3d b = solid.vertex[ids[(k + 1) % count]];
            inside = VectorDot_3d(VectorCross_3d(VectorDiff_3d(b, a), VectorDiff_3d(drop, a)), n) >= 0.0f;
        }
        if (inside && height * height < best_sq)
        {
            best_sq = height * height;
            best = drop;
        }
    }
    for (int e = 0; e < solid.edge_count; e++)
    {
        const Vector3d q = NearestOnSegment(c, solid.vertex[solid.edge_v0[e]], solid.vertex[solid.edge_v1[e]]);
        const Vector3d gap = VectorDiff_3d(c, q);
        const float gap_sq = VectorDot_3d(gap, gap);
        if (gap_sq < best_sq)
        {
            best_sq = gap_sq;
            best = q;
        }
    }
    const float distance = sqrtf(best_sq);
    if (!(distance < radius) || !(distance > 1e-6f))
    {
        return false;
    }
    *out_normal = VectorScale_3d(VectorDiff_3d(c, best), 1.0f / distance);
    *out_point = best;
    *out_depth = radius - distance;
    return true;
}

// Piece `pa` (placed) of body a against piece `pb` of body b, with `pair` the key of the two bodies and pieces.
static void CollidePieces(World3d *w, int a, int b, const Body3dPiecePose *pa, const Body3dPiecePose *pb, uint64_t pair)
{
    if (pa->shape == BODY3D_SHAPE_SPHERE && pb->shape == BODY3D_SHAPE_SPHERE)
    {
        Vector3d between = VectorDiff_3d(pa->position, pb->position);
        float distance = VectorMagnitude_3d(between);
        float radii = pa->half_extents.x + pb->half_extents.x;
        if (distance < radii && distance > 1e-6f)
        {
            Vector3d normal = VectorScale_3d(between, 1.0f / distance); // From B toward A
            Vector3d point = VectorSum_3d(pb->position, VectorScale_3d(normal, pb->half_extents.x));
            EmitContact(w, a, b, normal, point, radii - distance, pair | FEATURE_SPHERE);
        }
        return;
    }
    if (pa->shape == BODY3D_SHAPE_SPHERE || pb->shape == BODY3D_SHAPE_SPHERE)
    {
        // Sphere against a box or hull; the normal is found from the solid toward the sphere, so it is flipped when A
        // is the solid.
        bool a_is_sphere = pa->shape == BODY3D_SHAPE_SPHERE;
        const Body3dPiecePose *sphere = a_is_sphere ? pa : pb;
        const Body3dPiecePose *solid = a_is_sphere ? pb : pa;
        Vector3d normal, point;
        float depth;
        bool touching = (solid->shape == BODY3D_SHAPE_CONVEX)
                            ? SphereConvexContact(sphere, solid, &normal, &point, &depth)
                            : SphereSolidContact(sphere, solid, &normal, &point, &depth);
        if (touching)
        {
            EmitContact(w, a, b, a_is_sphere ? normal : VectorScale_3d(normal, -1.0f), point, depth, pair | FEATURE_SPHERE);
        }
        return;
    }

    // Two solids, every face and edge allowed.
    Polyhedron solid_a, solid_b;
    PolyhedronOfPose(pa, &solid_a);
    PolyhedronOfPose(pb, &solid_b);
    CollidePolyhedra(w, a, b, &solid_a, &solid_b, true, pair);
}

// Bodies a and b (a < b) against each other, when their bounding spheres meet.
static void CollidePair(World3d *w, int a, int b)
{
    const Body3d *body_a = &BODIES(w)[a];
    const Body3d *body_b = &BODIES(w)[b];
    // The 2D rule: a pair takes part only when each one's collision mask holds the other's roles. A sensor is still
    // reported whatever the masks (a portal clears its mask, as in 2D, and must still see what enters it).
    if (!body_a->sensor && !body_b->sensor && !Body3d_FlagsCollide(&body_a->flags, &body_b->flags))
    {
        return;
    }
    Vector3d between = VectorDiff_3d(body_a->position, body_b->position);
    float reach = BodyReach(body_a) + BodyReach(body_b);
    if (VectorDot_3d(between, between) >= reach * reach)
    {
        return;
    }
    // A matter body collides by its cells.
    MatterGrid *cells_a = CellsOf(body_a);
    MatterGrid *cells_b = CellsOf(body_b);
    if (cells_a || cells_b)
    {
        CollideMatterPair(w, a, b, cells_a, cells_b);
        return;
    }
    // Every piece of A against every piece of B whose bounding spheres meet, each pair by its own test.
    for (int pa = 0; pa < body_a->piece_count; pa++)
    {
        const Body3dPiecePose pose_a = Body3d_PiecePose(body_a, pa);
        const float reach_a = Body3d_PieceRadius(&body_a->pieces[pa]);
        for (int pb = 0; pb < body_b->piece_count; pb++)
        {
            const Body3dPiecePose pose_b = Body3d_PiecePose(body_b, pb);
            const Vector3d gap = VectorDiff_3d(pose_a.position, pose_b.position);
            const float piece_reach = reach_a + Body3d_PieceRadius(&body_b->pieces[pb]);
            if (VectorDot_3d(gap, gap) >= piece_reach * piece_reach)
            {
                continue;
            }
            CollidePieces(w, a, b, &pose_a, &pose_b, ContactKey3d(KEY_KIND_PAIR, a, b, 0) | PieceBits(pa, pb));
        }
    }
}

//----------------------------------------------------------------------------------
// Wake, events, sensors
//----------------------------------------------------------------------------------

// Whether body `i` takes part in the solve this step: dynamic (has mass) and awake.
static bool IsAwakeDynamic(const World3d *w, int i)
{
    return i >= 0 && BODIES(w)[i].inv_mass > 0.0f && !BODIES(w)[i].asleep;
}

// Whether body `i` is asleep.
static bool IsAsleep(const World3d *w, int i)
{
    return i >= 0 && BODIES(w)[i].asleep;
}

// The wake rules (the 2D engine's events, applied until nothing changes, so a wake runs through a sleeping pile):
// a sleeper that touches nothing has lost its support; one embedded deeper than the wake depth had the world change
// under it; and one touched by an awake body is woken by it. Sensors wake nothing.
static void WakeSleepers(World3d *w)
{
    // Support lost and embedding: count each sleeper's (non-sensor) contacts in the island scratch.
    for (int i = 0; i < w->bodies.count; i++)
    {
        w->island[i] = 0;
    }
    for (int i = 0; i < w->contacts.count; i++)
    {
        const Contact3d *k = &CONTACTS(w)[i];
        if (BODIES(w)[k->body_a].sensor || (k->body_b >= 0 && BODIES(w)[k->body_b].sensor))
        {
            continue;
        }
        bool embedded = k->depth0 > w->config.wake_embed_depth;
        w->island[k->body_a]++;
        if (embedded && IsAsleep(w, k->body_a))
        {
            Body3d_Wake(&BODIES(w)[k->body_a]);
        }
        if (k->body_b >= 0)
        {
            w->island[k->body_b]++;
            if (embedded && IsAsleep(w, k->body_b))
            {
                Body3d_Wake(&BODIES(w)[k->body_b]);
            }
        }
    }
    for (int i = 0; i < w->bodies.count; i++)
    {
        if (BODIES(w)[i].asleep && w->island[i] == 0)
        {
            Body3d_Wake(&BODIES(w)[i]);
        }
    }

    // Awake bodies wake the sleepers they touch, until no more wake.
    bool changed = true;
    for (int pass = 0; changed && pass <= w->bodies.count; pass++)
    {
        changed = false;
        for (int i = 0; i < w->contacts.count; i++)
        {
            const Contact3d *k = &CONTACTS(w)[i];
            if (k->body_b < 0 || BODIES(w)[k->body_a].sensor || BODIES(w)[k->body_b].sensor)
            {
                continue;
            }
            if (IsAwakeDynamic(w, k->body_a) && IsAsleep(w, k->body_b))
            {
                Body3d_Wake(&BODIES(w)[k->body_b]);
                changed = true;
            }
            else if (IsAwakeDynamic(w, k->body_b) && IsAsleep(w, k->body_a))
            {
                Body3d_Wake(&BODIES(w)[k->body_a]);
                changed = true;
            }
        }
    }
}

// Append one event; dropped when memory runs out.
static void PushEvent(World3d *w, World3dEvent event)
{
    LArray_Push(&w->events, &event);
}

// A touch's key fields: what body A touches and which one.
static World3dEvent EventOfTouch(uint64_t touch, bool begin)
{
    return (World3dEvent){.begin = begin,
                          .body = (int)((touch >> 48) & 0xFFF),
                          .kind = (World3dTouchKind)(touch >> 60),
                          .other = (int)((touch >> 30) & 0x3FFFF)};
}

// Sort an array of keys in place (heap sort: no allocation, and no worst case).
static void SortKeys(uint64_t *keys, int count)
{
    // Build a max-heap, then move the largest to the end one at a time.
    for (int start = (count / 2) - 1; start >= 0; start--)
    {
        for (int root = start;;)
        {
            int child = (2 * root) + 1;
            if (child >= count)
            {
                break;
            }
            if (child + 1 < count && keys[child + 1] > keys[child])
            {
                child++;
            }
            if (keys[root] >= keys[child])
            {
                break;
            }
            uint64_t swap = keys[root];
            keys[root] = keys[child];
            keys[child] = swap;
            root = child;
        }
    }
    for (int end = count - 1; end > 0; end--)
    {
        uint64_t swap = keys[0];
        keys[0] = keys[end];
        keys[end] = swap;
        for (int root = 0;;)
        {
            int child = (2 * root) + 1;
            if (child >= end)
            {
                break;
            }
            if (child + 1 < end && keys[child + 1] > keys[child])
            {
                child++;
            }
            if (keys[root] >= keys[child])
            {
                break;
            }
            swap = keys[root];
            keys[root] = keys[child];
            keys[child] = swap;
            root = child;
        }
    }
}

// The touch events of this step: this step's touches (contact keys without the feature, sorted, unique) against last
// step's. A new touch is a begin, with the fastest closing speed of its contacts; a vanished one is an end.
static void UpdateTouches(World3d *w)
{
    // This step's touch keys, sorted, with repeats dropped.
    w->touches.count = 0;
    for (int i = 0; i < w->contacts.count; i++)
    {
        uint64_t touch = CONTACTS(w)[i].key & ~FEATURE_MASK;
        LArray_Push(&w->touches, &touch);
    }
    uint64_t *touches = TOUCHES(w->touches);
    const uint64_t *previous = TOUCHES(w->touches_previous);
    SortKeys(touches, w->touches.count);
    int unique = 0;
    for (int i = 0; i < w->touches.count; i++)
    {
        if (unique == 0 || touches[unique - 1] != touches[i])
        {
            touches[unique++] = touches[i];
        }
    }
    w->touches.count = unique;

    // Merge the two sorted lists: keys only in this step's began, keys only in last step's ended.
    int p = 0, c = 0;
    while (p < w->touches_previous.count || c < w->touches.count)
    {
        uint64_t prev = (p < w->touches_previous.count) ? previous[p] : UINT64_MAX;
        uint64_t cur = (c < w->touches.count) ? touches[c] : UINT64_MAX;
        if (prev == cur)
        {
            p++;
            c++;
            continue;
        }
        if (cur < prev)
        {
            // Began: its fastest-closing contact gives the impact speed, point and normal.
            World3dEvent event = EventOfTouch(cur, true);
            for (int i = 0; i < w->contacts.count; i++)
            {
                const Contact3d *k = &CONTACTS(w)[i];
                if ((k->key & ~FEATURE_MASK) != cur)
                {
                    continue;
                }
                Vector3d relative = Body3d_PointVelocity(&BODIES(w)[k->body_a], k->point);
                if (k->body_b >= 0)
                {
                    relative = VectorDiff_3d(relative, Body3d_PointVelocity(&BODIES(w)[k->body_b], k->point));
                }
                float closing = -VectorDot_3d(k->normal, relative);
                if (closing >= event.impact_speed || (event.normal.x == 0.0f && event.normal.y == 0.0f && event.normal.z == 0.0f))
                {
                    event.impact_speed = fmaxf(closing, 0.0f);
                    event.point = k->point;
                    event.normal = k->normal;
                }
                event.sensor = BODIES(w)[k->body_a].sensor || (k->body_b >= 0 && BODIES(w)[k->body_b].sensor);
            }
            PushEvent(w, event);
            c++;
        }
        else
        {
            World3dEvent event = EventOfTouch(prev, false);
            event.sensor = BODIES(w)[event.body].sensor ||
                           (event.kind == WORLD3D_TOUCH_BODY && BODIES(w)[event.other].sensor);
            PushEvent(w, event);
            p++;
        }
    }

    // This step's touches become last step's (swap the two lists, so neither is reallocated every step).
    LArray swap = w->touches_previous;
    w->touches_previous = w->touches;
    w->touches = swap;
    w->touches.count = 0;
}

// Put the contacts that are solved first: neither side a sensor, and at least one side awake and dynamic. The others
// (between sleepers, or with a static body) were only needed for waking and events. Sets active_count.
static void PartitionActiveContacts(World3d *w)
{
    int active = 0;
    for (int i = 0; i < w->contacts.count; i++)
    {
        const Contact3d *k = &CONTACTS(w)[i];
        bool sensor = BODIES(w)[k->body_a].sensor || (k->body_b >= 0 && BODIES(w)[k->body_b].sensor);
        if (!sensor && (IsAwakeDynamic(w, k->body_a) || IsAwakeDynamic(w, k->body_b)))
        {
            Contact3d swap = CONTACTS(w)[active];
            CONTACTS(w)[active] = CONTACTS(w)[i];
            CONTACTS(w)[i] = swap;
            active++;
        }
    }
    w->active_count = active;
}

//----------------------------------------------------------------------------------
// Solve
//----------------------------------------------------------------------------------

// Two unit tangents at right angles to the unit normal n and to each other (chosen the same way every step, so warm
// started friction impulses keep their meaning).
static void TangentsOf(Vector3d n, Vector3d *out_t1, Vector3d *out_t2)
{
    Vector3d helper = (fabsf(n.x) < 0.57f) ? (Vector3d){1.0f, 0.0f, 0.0f} : (Vector3d){0.0f, 1.0f, 0.0f};
    *out_t1 = VectorNormalize_3d(VectorCross_3d(n, helper));
    *out_t2 = VectorCross_3d(n, *out_t1);
}

// The inverse mass and inverse inertia a body has in the solve: none for a sleeper (it is not moved), as for slot 0
// in the 2D solver.
static float SolveInverseMass(const World3d *w, int i)
{
    return IsAwakeDynamic(w, i) ? BODIES(w)[i].inv_mass : 0.0f;
}

// 1 / the effective mass of the contact along direction `dir`: how much the bodies' relative speed along it changes
// per unit impulse (inverse masses plus the turning each arm adds). 0 when nothing can move.
static float InverseEffectiveMass(const World3d *w, const Contact3d *k, Vector3d dir)
{
    float sum = 0.0f;
    if (IsAwakeDynamic(w, k->body_a))
    {
        sum += BODIES(w)[k->body_a].inv_mass +
               VectorDot_3d(dir, VectorCross_3d(Basis3d_MultiplyVector(w->inv_inertia[k->body_a], VectorCross_3d(k->arm_a, dir)),
                                                k->arm_a));
    }
    if (IsAwakeDynamic(w, k->body_b))
    {
        sum += BODIES(w)[k->body_b].inv_mass +
               VectorDot_3d(dir, VectorCross_3d(Basis3d_MultiplyVector(w->inv_inertia[k->body_b], VectorCross_3d(k->arm_b, dir)),
                                                k->arm_b));
    }
    return (sum > 1e-9f) ? 1.0f / sum : 0.0f;
}

// The relative velocity of A against B at the contact.
static Vector3d RelativeVelocity(const World3d *w, const Contact3d *k)
{
    Vector3d v = Body3d_PointVelocity(&BODIES(w)[k->body_a], k->point);
    if (k->body_b >= 0)
    {
        v = VectorDiff_3d(v, Body3d_PointVelocity(&BODIES(w)[k->body_b], k->point));
    }
    return v;
}

// Apply impulse `p` at the contact: + to A, - to B (only to awake dynamic bodies).
static void ApplyContactImpulse(World3d *w, const Contact3d *k, Vector3d p)
{
    if (IsAwakeDynamic(w, k->body_a))
    {
        Body3d_ApplyImpulse(&BODIES(w)[k->body_a], p, k->point, &w->inv_inertia[k->body_a]);
    }
    if (IsAwakeDynamic(w, k->body_b))
    {
        Body3d_ApplyImpulse(&BODIES(w)[k->body_b], VectorScale_3d(p, -1.0f), k->point, &w->inv_inertia[k->body_b]);
    }
}

// Find last step's impulses for `key`, or NULL.
static const World3dWarm *FindWarm(const World3d *w, uint64_t key)
{
    if (!w->warm || w->warm_capacity <= 0)
    {
        return NULL;
    }
    uint32_t mask = (uint32_t)w->warm_capacity - 1u;
    uint32_t h = ContactWarm_Hash(key, w->warm_log2); // The 2D warm table's hash
    for (int probe = 0; probe < w->warm_capacity; probe++)
    {
        const World3dWarm *entry = &w->warm[h];
        if (entry->key == key)
        {
            return entry;
        }
        if (entry->key == 0u)
        {
            return NULL;
        }
        h = (h + 1u) & mask;
    }
    return NULL;
}

// Rebuild the warm table from this step's contacts (load at most a half): the solved ones with their new impulses,
// and those between sleepers with the impulses they carried, so a woken pile starts from its resting pushes. On a
// failed allocation the table is emptied, so the next step simply starts cold.
static void StoreWarm(World3d *w)
{
    int log2 = 0;
    int capacity = NextPow2(w->contacts.count * 2, 64, &log2);
    if (capacity != w->warm_capacity)
    {
        FreeArray((void **)&w->warm, w->warm_capacity, sizeof(World3dWarm));
        w->warm = (World3dWarm *)TryAllocateBytes((size_t)capacity * sizeof(World3dWarm));
        w->warm_capacity = w->warm ? capacity : 0;
        w->warm_log2 = log2;
        if (!w->warm)
        {
            return;
        }
    }
    else
    {
        MemorySet(w->warm, 0, (size_t)capacity * sizeof(World3dWarm));
    }
    uint32_t mask = (uint32_t)capacity - 1u;
    for (int i = 0; i < w->contacts.count; i++)
    {
        const Contact3d *k = &CONTACTS(w)[i];
        uint32_t h = ContactWarm_Hash(k->key, log2);
        while (w->warm[h].key != 0u && w->warm[h].key != k->key)
        {
            h = (h + 1u) & mask;
        }
        w->warm[h] = (World3dWarm){k->key, k->lambda_n, k->lambda_t1, k->lambda_t2};
    }
}

// Work out each solved contact's arms, tangents, effective masses, material and bounce target, then warm start them;
// the contacts that are not solved only pick up their stored impulses (kept for when they are solved again).
static void PrepareContacts(World3d *w, const StaticWorld *world)
{
    const ContactSolverConfig *config = &w->config;
    for (int i = 0; i < w->active_count; i++)
    {
        Contact3d *k = &CONTACTS(w)[i];
        const Body3d *a = &BODIES(w)[k->body_a];
        const Body3d *b = (k->body_b >= 0) ? &BODIES(w)[k->body_b] : NULL;
        k->arm_a = VectorDiff_3d(k->point, a->position);
        k->arm_b = b ? VectorDiff_3d(k->point, b->position) : ZERO_VECTOR_3D;
        TangentsOf(k->normal, &k->tangent1, &k->tangent2);
        k->mass_n = InverseEffectiveMass(w, k, k->normal);
        k->mass_t1 = InverseEffectiveMass(w, k, k->tangent1);
        k->mass_t2 = InverseEffectiveMass(w, k, k->tangent2);

        // Materials combine by geometric mean, as in the 2D engine (a 0.9 body on a 0.4 wall bounces at about 0.6). A
        // matter body's own values are first scaled by the surface of the cell the contact touches (its material's grip
        // and bounce; 1 and 1 for any other body), so an icy patch slips and a rubber one bounces.
        float grip_a, bounce_a, grip_b = 1.0f, bounce_b = 1.0f;
        MatterBody_SurfaceAt(a, k->point, &grip_a, &bounce_a);
        if (b)
        {
            MatterBody_SurfaceAt(b, k->point, &grip_b, &bounce_b);
        }
        float restitution = fminf(sqrtf((a->restitution * bounce_a) * (b ? b->restitution * bounce_b : world->restitution)),
                                  1.0f);
        k->friction = sqrtf((a->friction * grip_a) * (b ? b->friction * grip_b : world->friction));
        // Bounce only above the restitution threshold, so resting contacts (about g * dt of closing speed) stay still.
        // Measured here, before any contact is warm started, so the bounce answers the bodies' own approach and not
        // another contact's stored push.
        float closing = VectorDot_3d(k->normal, RelativeVelocity(w, k));
        k->bias = (closing < -config->restitution_threshold) ? -restitution * closing : 0.0f;
    }

    // Warm start: last step's impulses for each contact, applied now (solved ones only); the iterations only correct
    // the change.
    for (int i = 0; i < w->contacts.count; i++)
    {
        Contact3d *k = &CONTACTS(w)[i];
        const World3dWarm *warm = FindWarm(w, k->key);
        w->warm_hits += warm ? 1 : 0;
        k->lambda_n = warm ? warm->lambda_n : 0.0f;
        k->lambda_t1 = warm ? warm->lambda_t1 : 0.0f;
        k->lambda_t2 = warm ? warm->lambda_t2 : 0.0f;
        if (warm && i < w->active_count)
        {
            Vector3d p = VectorSum_3d(VectorScale_3d(k->normal, k->lambda_n),
                                      VectorSum_3d(VectorScale_3d(k->tangent1, k->lambda_t1),
                                                   VectorScale_3d(k->tangent2, k->lambda_t2)));
            ApplyContactImpulse(w, k, p);
        }
    }
}

// One contact's friction along a tangent: the impulse that stops sliding along it, the accumulated total clamped to
// the Coulomb limit (friction x the normal impulse).
static void SolveFriction(World3d *w, Contact3d *k, Vector3d tangent, float mass, float *lambda)
{
    float speed = VectorDot_3d(tangent, RelativeVelocity(w, k));
    float limit = k->friction * k->lambda_n;
    float total = fminf(fmaxf(*lambda - (speed * mass), -limit), limit);
    float delta = total - *lambda;
    *lambda = total;
    ApplyContactImpulse(w, k, VectorScale_3d(tangent, delta));
}

// The velocity iterations: friction, then the normal impulse that removes the closing speed (or reaches the bounce
// target), its accumulated total kept >= 0 (a contact pushes, never pulls).
static void VelocityIterations(World3d *w)
{
    for (int iteration = 0; iteration < w->config.velocity_iterations; iteration++)
    {
        for (int i = 0; i < w->active_count; i++)
        {
            Contact3d *k = &CONTACTS(w)[i];
            SolveFriction(w, k, k->tangent1, k->mass_t1, &k->lambda_t1);
            SolveFriction(w, k, k->tangent2, k->mass_t2, &k->lambda_t2);
            float speed = VectorDot_3d(k->normal, RelativeVelocity(w, k));
            float total = fmaxf(k->lambda_n - ((speed - k->bias) * k->mass_n), 0.0f);
            float delta = total - k->lambda_n;
            k->lambda_n = total;
            ApplyContactImpulse(w, k, VectorScale_3d(k->normal, delta));
        }
    }
}

// The position iterations (NGS, as in the 2D solver): each contact's remaining overlap is tracked by projection
// (depth now = depth at detection - n . (dp_a - dp_b)), and a fraction of what is above the slop is removed by moving
// the bodies apart in proportion to their inverse masses (no speed is added, so no energy is injected).
static void PositionIterations(World3d *w)
{
    const ContactSolverConfig *config = &w->config;
    for (int iteration = 0; iteration < config->position_iterations; iteration++)
    {
        for (int i = 0; i < w->active_count; i++)
        {
            const Contact3d *k = &CONTACTS(w)[i];
            const float inv_a = SolveInverseMass(w, k->body_a);
            const float inv_b = SolveInverseMass(w, k->body_b);
            const float weights = inv_a + inv_b;
            if (weights <= 0.0f)
            {
                continue;
            }
            Vector3d moved = w->position_delta[k->body_a];
            if (k->body_b >= 0)
            {
                moved = VectorDiff_3d(moved, w->position_delta[k->body_b]);
            }
            float depth = k->depth0 - VectorDot_3d(k->normal, moved);
            float correction = fminf(config->position_beta * (depth - config->linear_slop), config->max_correction);
            if (correction <= 0.0f)
            {
                continue;
            }
            float share = correction / weights;
            w->position_delta[k->body_a] = VectorSum_3d(w->position_delta[k->body_a], VectorScale_3d(k->normal, share * inv_a));
            if (k->body_b >= 0)
            {
                w->position_delta[k->body_b] =
                    VectorDiff_3d(w->position_delta[k->body_b], VectorScale_3d(k->normal, share * inv_b));
            }
        }
    }
}

//----------------------------------------------------------------------------------
// Sleeping
//----------------------------------------------------------------------------------

// The island (union-find root) of body i, flattening the path as it goes.
static int IslandRoot(int *parent, int i)
{
    while (parent[i] != i)
    {
        parent[i] = parent[parent[i]];
        i = parent[i];
    }
    return i;
}

// Sleep timers and islands: an awake body slower than the sleep speeds gains time, any other restarts; the awake
// bodies joined by solved contacts form islands, and an island whose every body has been slow for the time to sleep
// falls asleep together (velocities zeroed), so nothing sleeps while something it rests on or holds up still moves.
static void SleepIslands(World3d *w, float dt)
{
    const int count = w->bodies.count;
    for (int i = 0; i < count; i++)
    {
        Body3d *body = &BODIES(w)[i];
        w->island[i] = i;
        if (!IsAwakeDynamic(w, i))
        {
            continue;
        }
        bool slow = VectorMagnitude_3d(body->linear_velocity) < WORLD3D_SLEEP_LINEAR_SPEED &&
                    VectorMagnitude_3d(body->angular_velocity) < WORLD3D_SLEEP_ANGULAR_SPEED;
        body->sleep_timer = slow ? body->sleep_timer + dt : 0.0f;
    }
    for (int i = 0; i < w->active_count; i++)
    {
        const Contact3d *k = &CONTACTS(w)[i];
        if (IsAwakeDynamic(w, k->body_a) && IsAwakeDynamic(w, k->body_b))
        {
            int ra = IslandRoot(w->island, k->body_a);
            int rb = IslandRoot(w->island, k->body_b);
            if (ra != rb)
            {
                w->island[ra] = rb;
            }
        }
    }
    // Each island's least sleep time, kept at its root (in the position deltas' x, free after integration).
    for (int i = 0; i < count; i++)
    {
        w->position_delta[i].x = INFINITY;
    }
    for (int i = 0; i < count; i++)
    {
        if (IsAwakeDynamic(w, i))
        {
            int root = IslandRoot(w->island, i);
            w->position_delta[root].x = fminf(w->position_delta[root].x, BODIES(w)[i].sleep_timer);
        }
    }
    for (int i = 0; i < count; i++)
    {
        if (IsAwakeDynamic(w, i) && w->position_delta[IslandRoot(w->island, i)].x >= NEWTONOID_TIME_TO_SLEEP)
        {
            Body3d *body = &BODIES(w)[i];
            body->asleep = true;
            body->linear_velocity = ZERO_VECTOR_3D;
            body->angular_velocity = ZERO_VECTOR_3D;
        }
    }
}

//----------------------------------------------------------------------------------
// The step
//----------------------------------------------------------------------------------

// Grow the per-body scratch arrays (inverse inertia, position deltas, islands) together to at least `count`. False
// when memory runs out (all are then unchanged).
static bool GrowScratch(World3d *w, int count)
{
    if (count <= w->scratch_capacity)
    {
        return true;
    }
    int capacity = w->scratch_capacity > 0 ? w->scratch_capacity : 16;
    while (capacity < count)
    {
        capacity *= 2;
    }
    Basis3d *inertia = (Basis3d *)TryAllocateBytes((size_t)capacity * sizeof(Basis3d));
    Vector3d *deltas = (Vector3d *)TryAllocateBytes((size_t)capacity * sizeof(Vector3d));
    int *islands = (int *)TryAllocateBytes((size_t)capacity * sizeof(int));
    if (!inertia || !deltas || !islands)
    {
        FreeArray((void **)&inertia, capacity, sizeof(Basis3d));
        FreeArray((void **)&deltas, capacity, sizeof(Vector3d));
        FreeArray((void **)&islands, capacity, sizeof(int));
        return false;
    }
    FreeArray((void **)&w->inv_inertia, w->scratch_capacity, sizeof(Basis3d));
    FreeArray((void **)&w->position_delta, w->scratch_capacity, sizeof(Vector3d));
    FreeArray((void **)&w->island, w->scratch_capacity, sizeof(int));
    w->inv_inertia = inertia;
    w->position_delta = deltas;
    w->island = islands;
    w->scratch_capacity = capacity;
    return true;
}

// How much wider than a body's bounding sphere the broad phase's extents are (world-local units).
#define BROAD_PHASE_MARGIN 1e-3f

// qsort orders: sweep entries by their start (then body, so equal starts sort the same way every time), and pairs as
// plain numbers ((lower << 32) | higher sorts by the lower index, then the higher).
static int CompareSweepEntries(const void *a, const void *b)
{
    const World3dSweepEntry *x = (const World3dSweepEntry *)a;
    const World3dSweepEntry *y = (const World3dSweepEntry *)b;
    if (x->min != y->min)
    {
        return (x->min < y->min) ? -1 : 1;
    }
    return (x->body > y->body) - (x->body < y->body);
}
static int ComparePairs(const void *a, const void *b)
{
    const uint64_t x = *(const uint64_t *)a;
    const uint64_t y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

// Broad phase (sort and sweep): the pairs of bodies whose bounding spheres' boxes overlap and that hold a dynamic body,
// into w->pairs, sorted. Each body's sphere (its position and Body3d_BoundingRadius, the same reach CollidePair tests)
// gives an interval along the sweep axis; the entries are kept sorted by its start from step to step, so re-sorting is an
// insertion sort over nearly sorted data (about linear), and a sweep then meets only the bodies whose intervals overlap.
// The sweep axis is x or y, whichever the bodies' centres spread along more (switching only when the other is clearly
// wider, so it does not flip back and forth; a switch, or a change in the body count, sorts afresh). The pairs are
// sorted at the end so CollidePair runs in exactly the order the all-pairs loop did, which keeps the contacts, and so
// the solver's results, the same as before. False when memory runs out (the caller then tests every pair).
static bool FindCandidatePairs(World3d *w, int count)
{
    w->pairs.count = 0;
    if (count > w->sweep_capacity)
    {
        int capacity = w->sweep_capacity > 0 ? w->sweep_capacity : 16;
        while (capacity < count)
        {
            capacity *= 2;
        }
        World3dSweepEntry *grown = (World3dSweepEntry *)TryAllocateBytes((size_t)capacity * sizeof(World3dSweepEntry));
        if (!grown)
        {
            return false;
        }
        FreeArray((void **)&w->sweep, w->sweep_capacity, sizeof(World3dSweepEntry));
        w->sweep = grown;
        w->sweep_capacity = capacity;
        w->sweep_count = 0; // Rebuilt below
    }

    // The axis the centres spread along more (hysteresis: the other must be half as wide again to take over).
    float low_x = INFINITY, high_x = -INFINITY, low_y = INFINITY, high_y = -INFINITY;
    for (int i = 0; i < count; i++)
    {
        const Vector3d p = BODIES(w)[i].position;
        low_x = fminf(low_x, p.x);
        high_x = fmaxf(high_x, p.x);
        low_y = fminf(low_y, p.y);
        high_y = fmaxf(high_y, p.y);
    }
    const float spread[2] = {high_x - low_x, high_y - low_y};
    const int other = 1 - w->sweep_axis;
    bool rebuild = (w->sweep_count != count);
    if (spread[other] > spread[w->sweep_axis] * 1.5f)
    {
        w->sweep_axis = other;
        rebuild = true;
    }
    if (rebuild)
    {
        for (int i = 0; i < count; i++)
        {
            w->sweep[i].body = i; // Every body once; the extents are filled in below
        }
        w->sweep_count = count;
    }

    // This step's extents (a body removed and another added keep the order a permutation of 0 .. count - 1).
    for (int k = 0; k < count; k++)
    {
        const Body3d *body = &BODIES(w)[w->sweep[k].body];
        const float centre = (w->sweep_axis == 0) ? body->position.x : body->position.y;
        const float reach = BodyReach(body); // A matter body's reaches its cells' box
        // A hair wider than the sphere, so rounding can never drop a pair CollidePair's own test would keep.
        w->sweep[k].reach = reach + BROAD_PHASE_MARGIN;
        w->sweep[k].min = centre - w->sweep[k].reach;
        w->sweep[k].max = centre + w->sweep[k].reach;
    }
    if (rebuild)
    {
        qsort(w->sweep, (size_t)count, sizeof(World3dSweepEntry), CompareSweepEntries);
    }
    else
    {
        // Insertion sort: bodies move a little per step, so each entry moves only a few places, if any.
        for (int k = 1; k < count; k++)
        {
            const World3dSweepEntry entry = w->sweep[k];
            int m = k - 1;
            while (m >= 0 && CompareSweepEntries(&w->sweep[m], &entry) > 0)
            {
                w->sweep[m + 1] = w->sweep[m];
                m--;
            }
            w->sweep[m + 1] = entry;
        }
    }

    // The sweep: each entry against the ones after it that start before it ends; then the cross axis (y or x) and the
    // height, by the same spheres' extents, and the rule that a pair needs a dynamic body.
    for (int k = 0; k < count; k++)
    {
        const World3dSweepEntry *a = &w->sweep[k];
        const Body3d *body_a = &BODIES(w)[a->body];
        for (int m = k + 1; m < count && w->sweep[m].min <= a->max; m++)
        {
            const World3dSweepEntry *b = &w->sweep[m];
            const Body3d *body_b = &BODIES(w)[b->body];
            if (!(body_a->inv_mass > 0.0f) && !(body_b->inv_mass > 0.0f))
            {
                continue;
            }
            const float reach = a->reach + b->reach;
            const float across = (w->sweep_axis == 0) ? body_a->position.y - body_b->position.y
                                                      : body_a->position.x - body_b->position.x;
            if (fabsf(across) > reach || fabsf(body_a->position.z - body_b->position.z) > reach)
            {
                continue;
            }
            const uint64_t low = (uint64_t)(a->body < b->body ? a->body : b->body);
            const uint64_t high = (uint64_t)(a->body < b->body ? b->body : a->body);
            const uint64_t pair = (low << 32) | high;
            if (!LArray_Push(&w->pairs, (void *)&pair))
            {
                return false;
            }
        }
    }
    qsort(w->pairs.items, (size_t)w->pairs.count, sizeof(uint64_t), ComparePairs);
    return true;
}

// CONTACT LIMIT. A matter body touches by its cell boxes, so a pair (or a body against the floor) can find a contact at
// every touching box corner: hundreds for a pile of ragged debris, which the solver then pays for each. As a contact
// manifold in other engines, at most MATTER_CONTACT_LIMIT of them are kept: the deepest, then each time the one farthest
// from all those kept (so the kept points spread over the whole touching area, and the overlap is still pushed out
// where it is worst). They keep their keys, so they keep their warm starts.
#define MATTER_CONTACT_LIMIT 4

// Cut the contacts from `first` to the end of this step's list down to `limit` (see CONTACT LIMIT).
static void ReduceContacts(World3d *w, int first, int limit)
{
    const int n = w->contacts.count - first;
    if (n <= limit)
    {
        return;
    }
    Contact3d *found = &CONTACTS(w)[first];
    int chosen[MATTER_CONTACT_LIMIT];
    int kept = 0;
    // The deepest first.
    int deepest = 0;
    for (int i = 1; i < n; i++)
    {
        deepest = (found[i].depth0 > found[deepest].depth0) ? i : deepest;
    }
    chosen[kept++] = deepest;
    // Then, each time, the contact whose nearest kept one is farthest away (farthest-point sampling).
    while (kept < limit)
    {
        int pick = -1;
        float pick_distance = 0.0f;
        for (int i = 0; i < n; i++)
        {
            float nearest = INFINITY;
            for (int c = 0; c < kept; c++)
            {
                const Vector3d gap = VectorDiff_3d(found[i].point, found[chosen[c]].point);
                nearest = fminf(nearest, VectorDot_3d(gap, gap));
            }
            if (nearest > pick_distance)
            {
                pick_distance = nearest;
                pick = i;
            }
        }
        if (pick < 0)
        {
            break; // Every other contact sits on a kept one: nothing more to spread
        }
        chosen[kept++] = pick;
    }
    Contact3d keep[MATTER_CONTACT_LIMIT];
    for (int c = 0; c < kept; c++)
    {
        keep[c] = found[chosen[c]];
    }
    for (int c = 0; c < kept; c++)
    {
        found[c] = keep[c];
    }
    w->contacts.count = first + kept;
}

// What a body's contacts depend on besides its pose: its pieces, collision flags and sensor setting, and for a matter
// body its cells (their revision). A hash (FNV-1a over those bytes): when it is unchanged, so is what the body collides
// with. A body edited, or a matter body broken, in place gets a new one.
static uint64_t ShapeKey(const Body3d *body)
{
    uint64_t h = 1469598103934665603ull;
    const unsigned char *bytes = (const unsigned char *)body->pieces;
    const size_t piece_bytes = (size_t)body->piece_count * sizeof(body->pieces[0]);
    for (size_t i = 0; i < piece_bytes; i++)
    {
        h = (h ^ bytes[i]) * 1099511628211ull;
    }
    const unsigned char *flags = (const unsigned char *)&body->flags;
    for (size_t i = 0; i < sizeof(body->flags); i++)
    {
        h = (h ^ flags[i]) * 1099511628211ull;
    }
    const MatterGrid *cells = CellsOf(body);
    const uint64_t extra = ((uint64_t)(unsigned int)body->piece_count << 33) | ((uint64_t)(body->sensor ? 1u : 0u) << 32) |
                           (uint64_t)(cells ? cells->revision : 0u);
    return (h ^ extra) * 1099511628211ull;
}

// RESTING PAIRS. A pair in which neither body is awake and dynamic (sleepers, or a sleeper and a static body) does not
// move, so while both bodies are exactly where they were, with the same shape, their contacts are the same as last
// step's: those are reused instead of detected again (a sleeping pile of matter debris no longer costs its box tests
// every step). They still take part in waking and the touch events as before. `cursor` walks last step's resting pairs,
// which are sorted by pair as the candidate pairs are.
static void DetectPair(World3d *w, int a, int b, int *cursor)
{
    const uint64_t pair = ((uint64_t)a << 32) | (uint64_t)b;
    const Body3d *body_a = &BODIES(w)[a];
    const Body3d *body_b = &BODIES(w)[b];
    const bool resting = !IsAwakeDynamic(w, a) && !IsAwakeDynamic(w, b);
    const int before = w->contacts.count;
    const uint64_t shape_a = resting ? ShapeKey(body_a) : 0u;
    const uint64_t shape_b = resting ? ShapeKey(body_b) : 0u;
    bool reused = false;
    if (resting)
    {
        const World3dRestingPair *last = (const World3dRestingPair *)w->resting.items;
        while (*cursor < w->resting.count && last[*cursor].pair < pair)
        {
            (*cursor)++;
        }
        const World3dRestingPair *entry = (*cursor < w->resting.count && last[*cursor].pair == pair) ? &last[*cursor] : NULL;
        if (entry && entry->id_a == body_a->id && entry->id_b == body_b->id && entry->shape_a == shape_a &&
            entry->shape_b == shape_b && memcmp(&entry->position_a, &body_a->position, sizeof(Vector3d)) == 0 &&
            memcmp(&entry->position_b, &body_b->position, sizeof(Vector3d)) == 0 &&
            memcmp(&entry->orientation_a, &body_a->orientation, sizeof(Quaternion3d)) == 0 &&
            memcmp(&entry->orientation_b, &body_b->orientation, sizeof(Quaternion3d)) == 0)
        {
            const Contact3d *contacts = (const Contact3d *)w->resting_contacts.items;
            for (int k = 0; k < entry->count; k++)
            {
                LArray_Push(&w->contacts, (void *)&contacts[entry->first + k]);
            }
            reused = true;
        }
    }
    if (!reused)
    {
        CollidePair(w, a, b);
        if (CellsOf(body_a) || CellsOf(body_b))
        {
            ReduceContacts(w, before, MATTER_CONTACT_LIMIT);
        }
    }
    if (resting)
    {
        // Kept for the next step (no contacts is kept too: a near miss between sleepers is not tested again either).
        const World3dRestingPair entry = {.pair = pair, .id_a = body_a->id, .id_b = body_b->id, .shape_a = shape_a,
                                          .shape_b = shape_b, .position_a = body_a->position,
                                          .position_b = body_b->position, .orientation_a = body_a->orientation,
                                          .orientation_b = body_b->orientation,
                                          .first = w->resting_contacts_next.count, .count = w->contacts.count - before};
        LArray_Push(&w->resting_next, (void *)&entry);
        for (int k = before; k < w->contacts.count; k++)
        {
            LArray_Push(&w->resting_contacts_next, (void *)&CONTACTS(w)[k]);
        }
    }
}

// One fixed step of the whole world (see world3d.h).
static void Step(World3d *w, const StaticWorld *world, Vector3d gravity, float dt)
{
    const int count = w->bodies.count;
    if (count <= 0 || !GrowScratch(w, count))
    {
        return;
    }
    MemorySet(w->position_delta, 0, (size_t)count * sizeof(Vector3d));

    // 1. Gravity for the awake bodies, and this step's world-space inverse inertia of each body.
    for (int i = 0; i < count; i++)
    {
        Body3d *body = &BODIES(w)[i];
        if (IsAwakeDynamic(w, i))
        {
            // Scaled by the body's own gravity scale, as a 2D entity's pull is.
            body->linear_velocity =
                VectorSum_3d(body->linear_velocity, VectorScale_3d(gravity, dt * body->gravity_scale));
        }
        w->inv_inertia[i] = Body3d_WorldInverseInertia(body);
    }

    // 2. Detect: every dynamic body against the static world, and every pair with a dynamic body (sleepers too) whose
    // bounding spheres the broad phase finds near each other. The pairs come sorted, so with each body's static contacts
    // first and then its pairs in order of the other's index, the contacts are emitted in the order the all-pairs loop
    // gave them. Should the broad phase run out of memory, every pair is tested as before.
    w->contacts.count = 0;
    w->resting_next.count = 0; // This step's resting pairs, for the next (DetectPair)
    w->resting_contacts_next.count = 0;
    int resting_cursor = 0;
    const bool swept = FindCandidatePairs(w, count);
    const uint64_t *pairs = (const uint64_t *)w->pairs.items;
    int next_pair = 0;
    for (int i = 0; i < count; i++)
    {
        if (BODIES(w)[i].inv_mass > 0.0f)
        {
            const int before = w->contacts.count;
            CollideStatic(w, world, i);
            if (CellsOf(&BODIES(w)[i]))
            {
                ReduceContacts(w, before, MATTER_CONTACT_LIMIT); // A matter body on the floor touches by every box
            }
        }
        if (swept)
        {
            for (; next_pair < w->pairs.count && (int)(pairs[next_pair] >> 32) == i; next_pair++)
            {
                DetectPair(w, i, (int)(pairs[next_pair] & 0xFFFFFFFFu), &resting_cursor);
            }
            continue;
        }
        for (int j = i + 1; j < count; j++)
        {
            if (BODIES(w)[i].inv_mass > 0.0f || BODIES(w)[j].inv_mass > 0.0f)
            {
                DetectPair(w, i, j, &resting_cursor);
            }
        }
    }
    // This step's resting pairs become the ones the next step looks up (swap, so neither list is reallocated).
    LArray swap_pairs = w->resting;
    w->resting = w->resting_next;
    w->resting_next = swap_pairs;
    LArray swap_contacts = w->resting_contacts;
    w->resting_contacts = w->resting_contacts_next;
    w->resting_contacts_next = swap_contacts;

    // 3 and 4. Wake, events, and which contacts are solved.
    WakeSleepers(w);
    UpdateTouches(w);
    PartitionActiveContacts(w);

    // 5. Warm start, velocity iterations, position iterations.
    w->warm_hits = 0;
    PrepareContacts(w, world);
    VelocityIterations(w);
    PositionIterations(w);

    // 6. Integrate the awake bodies, with the position phase's correction; keep the impulses; sleep the quiet islands.
    for (int i = 0; i < count; i++)
    {
        Body3d *body = &BODIES(w)[i];
        if (!IsAwakeDynamic(w, i))
        {
            continue;
        }
        body->position = VectorSum_3d(body->position,
                                      VectorSum_3d(VectorScale_3d(body->linear_velocity, dt), w->position_delta[i]));
        body->orientation = Quaternion_Integrate(body->orientation, body->angular_velocity, dt);
    }
    StoreWarm(w);
    SleepIslands(w, dt);
}

void World3d_Update(World2d *world, float frame_dt)
{
    World3d *w = world ? world->world3d : NULL;
    if (!w)
    {
        return;
    }
    w->events.count = 0; // This frame's events replace the last frame's
    if (!(frame_dt > 0.0f))
    {
        return;
    }
    // The static world's material is read from the world every update, as its gravity is below, so an edit in the World
    // Manager (Restitution, Friction) applies at once.
    w->restitution = world->grid_space.object.restitution;
    w->friction = world->grid_space.object.friction;
    StaticWorld surroundings = {&world->grid_space.space, world->grid_space.space.grid_origin.x,
                                world->grid_space.space.grid_origin.y, w->restitution, w->friction};
    // The world's pull as a vector: the 3D world's own x component, the 2D world's in-plane pull along +y, and the
    // height pull, which in 3D is along -z.
    Vector3d gravity = {w->gravity_x, world->gravity, -world->height_gravity};

    // Fixed steps: the frame's time is owed, and paid off one step at a time. A frame slower than WORLD3D_MAX_STEPS
    // steps drops the rest, so the world runs slow rather than spiralling.
    w->accumulator += frame_dt;
    int steps = 0;
    while (w->accumulator >= WORLD3D_FIXED_STEP && steps < WORLD3D_MAX_STEPS)
    {
        Step(w, &surroundings, gravity, WORLD3D_FIXED_STEP);
        w->accumulator -= WORLD3D_FIXED_STEP;
        steps++;
    }
    if (w->accumulator >= WORLD3D_FIXED_STEP)
    {
        w->accumulator = 0.0f;
    }
}

//----------------------------------------------------------------------------------
// Placement and picking
//----------------------------------------------------------------------------------

float World3d_ClampScaleZ(float scale_z)
{
    if (!isfinite(scale_z))
    {
        return WORLD3D_SCALE_Z_DEFAULT;
    }
    return fminf(fmaxf(scale_z, WORLD3D_SCALE_Z_MIN), WORLD3D_SCALE_Z_MAX);
}
bool World3d_SetOriginZ(World2d *world, float origin_z)
{
    if (!world || world->kind != WORLD_KIND_3D || !world->world3d || !isfinite(origin_z))
    {
        return false;
    }
    world->world3d->origin_z = origin_z;
    return true;
}
float World3d_ClampGravityX(float gravity_x)
{
    if (!isfinite(gravity_x))
    {
        return WORLD3D_GRAVITY_X_DEFAULT;
    }
    return fminf(fmaxf(gravity_x, -WORLD3D_GRAVITY_X_MAX), WORLD3D_GRAVITY_X_MAX);
}
bool World3d_SetGravityX(World2d *world, float gravity_x)
{
    if (!world || world->kind != WORLD_KIND_3D || !world->world3d || !isfinite(gravity_x))
    {
        return false;
    }
    world->world3d->gravity_x = World3d_ClampGravityX(gravity_x);
    return true;
}
bool World3d_SetScaleZ(World2d *world, float scale_z)
{
    if (!world || world->kind != WORLD_KIND_3D || !world->world3d || !isfinite(scale_z))
    {
        return false;
    }
    world->world3d->scale_z = World3d_ClampScaleZ(scale_z);
    return true;
}
Matrix4x4 World3d_LocalToRootMatrix(const World2d *world)
{
    const Matrix3x3 *m = &world->tunnel.source_to_dest_mtx;
    // Heights scale as the x axis does, times the world's own z multiplier. This is the 3D view's rule only: the 2D
    // view's ResolveWorldHeightColumn (world.c) keeps the plain |u| on purpose, because it draws no 3D bodies and
    // the 2D view has no use for a z origin or a z multiplier.
    float height_scale = sqrtf((m->col1.x * m->col1.x) + (m->col1.y * m->col1.y));
    float origin_z = 0.0f;
    if (world->world3d)
    {
        height_scale *= world->world3d->scale_z;
        origin_z = world->world3d->origin_z;
    }
    return (Matrix4x4){(Vector4d){m->col1.x, m->col1.y, 0.0f, 0.0f}, (Vector4d){m->col2.x, m->col2.y, 0.0f, 0.0f},
                       (Vector4d){0.0f, 0.0f, height_scale, 0.0f}, (Vector4d){m->col3.x, m->col3.y, origin_z, 1.0f}};
}

// Where the ray enters a sphere body (t >= 0, or from inside, 0); false when it misses. The direction need not be
// unit: |o + t d - c|^2 = r^2 is a t^2 + 2 b t + c = 0 with a = d.d.
static bool RayHitsSphere(const Body3dPiecePose *body, Ray3d ray, float *out_t)
{
    Vector3d offset = VectorDiff_3d(ray.origin, body->position);
    float a = VectorDot_3d(ray.direction, ray.direction);
    float b = VectorDot_3d(offset, ray.direction);
    float c = VectorDot_3d(offset, offset) - (body->half_extents.x * body->half_extents.x);
    float discriminant = (b * b) - (a * c);
    if (a <= 0.0f || discriminant < 0.0f)
    {
        return false;
    }
    float root = sqrtf(discriminant);
    float t_near = (-b - root) / a;
    float t_far = (-b + root) / a;
    if (t_far < 0.0f)
    {
        return false;
    }
    *out_t = (t_near > 0.0f) ? t_near : 0.0f;
    return true;
}

// Where the ray enters a placed box or hull piece: the interval of t inside every face's half-space (dot(n, p) <=
// offset), narrowed one face at a time (a convex solid is the meeting of its faces' half-spaces). False when it is
// empty or behind the origin.
static bool RayHitsPrism(const Body3dPiecePose *pose, Ray3d ray, float *out_t)
{
    Polyhedron solid;
    PolyhedronOfPose(pose, &solid);
    float t_enter = 0.0f;
    float t_exit = INFINITY;
    for (int f = 0; f < solid.face_count; f++)
    {
        float along = VectorDot_3d(solid.face_normal[f], ray.direction);
        float height = VectorDot_3d(solid.face_normal[f], ray.origin) - solid.face_offset[f]; // > 0: outside this face
        if (fabsf(along) < 1e-9f)
        {
            if (height > 0.0f)
            {
                return false; // Parallel to the face and outside it
            }
            continue;
        }
        float t = -height / along;
        if (along < 0.0f)
        {
            t_enter = fmaxf(t_enter, t); // Entering through this face
        }
        else
        {
            t_exit = fminf(t_exit, t); // Leaving through it
        }
        if (t_enter > t_exit)
        {
            return false;
        }
    }
    *out_t = t_enter;
    return true;
}

void World3d_CollectConvexSolids(const struct Universe *u)
{
    if (!u || !Body3dConvex_WantsCollect())
    {
        return;
    }
    // Mark every convex piece of every body of every 3D world (the root world is never 3D); the rest are freed.
    Body3dConvex_BeginCollect();
    for (int w = 0; w < u->world_count; w++)
    {
        const World3d *world3d = u->worlds[w].world3d;
        for (int i = 0; world3d && i < world3d->bodies.count; i++)
        {
            const Body3d *body = &BODIES(world3d)[i];
            for (int p = 0; p < body->piece_count; p++)
            {
                if (body->pieces[p].shape == BODY3D_SHAPE_CONVEX)
                {
                    Body3dConvex_Mark(body->pieces[p].convex);
                }
            }
        }
    }
    Body3dConvex_EndCollect();
}

bool World3d_RayCastStatic(const struct World2d *world, Ray3d ray, float max_t, float *out_t)
{
    if (!world || !(max_t >= 0.0f))
    {
        return false;
    }
    const Space2d *space = &world->grid_space.space;
    const float x0 = space->grid_origin.x;
    const float y0 = space->grid_origin.y;
    const float x1 = x0 + (float)space->columns;
    const float y1 = y0 + (float)space->rows;
    const Vector3d o = ray.origin;
    const Vector3d d = ray.direction;
    float end = max_t;
    bool hit = false;

    // The border walls (upright planes of unlimited height): from inside the grid, where the ray leaves it across x or y.
    const bool inside = o.x >= x0 && o.x <= x1 && o.y >= y0 && o.y <= y1;
    if (inside)
    {
        const float t_x = (d.x > 1e-12f) ? (x1 - o.x) / d.x : ((d.x < -1e-12f) ? (x0 - o.x) / d.x : INFINITY);
        const float t_y = (d.y > 1e-12f) ? (y1 - o.y) / d.y : ((d.y < -1e-12f) ? (y0 - o.y) / d.y : INFINITY);
        const float t_wall = fminf(t_x, t_y);
        if (t_wall <= end)
        {
            end = t_wall;
            hit = true;
        }
    }
    else
    {
        return false; // Outside the grid: the walls face inward and there are no blocks out there to meet
    }

    // The blocks, cell by cell along the ray (Amanatides and Woo's grid traversal). In each cell the ray spends
    // t_enter .. t_leave; a block there is met at t_enter when the ray is within its height then, or where it comes down
    // through the block's top inside that span.
    int col = (int)floorf(o.x - x0);
    int row = (int)floorf(o.y - y0);
    col = col >= space->columns ? space->columns - 1 : col;
    row = row >= space->rows ? space->rows - 1 : row;
    const int step_x = (d.x > 0.0f) ? 1 : -1;
    const int step_y = (d.y > 0.0f) ? 1 : -1;
    // The t of the next cell edge across x and across y, and the t one cell's width takes.
    const float delta_x = (fabsf(d.x) > 1e-12f) ? 1.0f / fabsf(d.x) : INFINITY;
    const float delta_y = (fabsf(d.y) > 1e-12f) ? 1.0f / fabsf(d.y) : INFINITY;
    float next_x = (fabsf(d.x) > 1e-12f) ? ((x0 + (float)(col + (step_x > 0 ? 1 : 0))) - o.x) / d.x : INFINITY;
    float next_y = (fabsf(d.y) > 1e-12f) ? ((y0 + (float)(row + (step_y > 0 ? 1 : 0))) - o.y) / d.y : INFINITY;
    float t_enter = 0.0f;
    const int max_cells = space->columns + space->rows + 2;
    for (int n = 0; n < max_cells && t_enter <= end; n++)
    {
        const float t_leave = fminf(fminf(next_x, next_y), end);
        const float z_enter = o.z + (d.z * t_enter);
        if (z_enter > WORLD3D_BLOCK_HEIGHT && d.z >= 0.0f)
        {
            break; // Above the blocks and not coming down: none can be met
        }
        if (World3d_IsBlockCell(space, col, row))
        {
            if (z_enter <= WORLD3D_BLOCK_HEIGHT)
            {
                end = t_enter;
                hit = true;
                break;
            }
            const float t_top = (WORLD3D_BLOCK_HEIGHT - o.z) / d.z; // d.z < 0 here (see above)
            if (t_top <= t_leave)
            {
                end = fmaxf(t_enter, t_top);
                hit = true;
                break;
            }
        }
        // On to the neighbouring cell across whichever edge comes first.
        if (next_x < next_y)
        {
            t_enter = next_x;
            next_x += delta_x;
            col += step_x;
        }
        else
        {
            t_enter = next_y;
            next_y += delta_y;
            row += step_y;
        }
        if (col < 0 || row < 0 || col >= space->columns || row >= space->rows)
        {
            break; // Out of the grid: the border wall (found above) is what it meets
        }
    }
    if (hit && out_t)
    {
        *out_t = end;
    }
    return hit;
}

// Where `ray` first meets a cell of `grid`, the cells of the matter body `body`: the ray is turned into the body's axes
// (the grid's frame) and walked through the cells, so it passes through holes the hull would stop at.
static bool RayHitsCells(const Body3d *body, const MatterGrid *grid, Ray3d ray, float *out_t)
{
    const Basis3d axes = Quaternion_ToBasis(body->orientation);
    const Vector3d from_body = VectorDiff_3d(ray.origin, body->position);
    // Projecting onto the orthonormal axes turns both vectors without scaling them, so t keeps its meaning.
    const Vector3d origin = {VectorDot_3d(from_body, axes.basis_u), VectorDot_3d(from_body, axes.basis_v),
                             VectorDot_3d(from_body, axes.basis_w)};
    const Vector3d direction = {VectorDot_3d(ray.direction, axes.basis_u), VectorDot_3d(ray.direction, axes.basis_v),
                                VectorDot_3d(ray.direction, axes.basis_w)};
    return MatterGrid_RayCast(grid, origin, direction, INFINITY, out_t);
}

int World3d_RayCastPieces(const Body3d *body, Ray3d ray, float *out_t)
{
    int best = -1;
    float best_t = INFINITY;
    for (int p = 0; body && p < body->piece_count; p++)
    {
        const Body3dPiecePose pose = Body3d_PiecePose(body, p);
        float t = 0.0f;
        const bool hit = (pose.shape == BODY3D_SHAPE_SPHERE) ? RayHitsSphere(&pose, ray, &t) : RayHitsPrism(&pose, ray, &t);
        if (hit && t < best_t)
        {
            best_t = t;
            best = p;
        }
    }
    // A matter body is hit where its cells are, not its hull (which fills holes and dents, and can sit a little inside
    // the outermost cells). The hull piece is still the piece reported, as the editors pick pieces.
    const MatterGrid *cells = body ? CellsOf(body) : NULL;
    if (cells)
    {
        float t = 0.0f;
        if (!RayHitsCells(body, cells, ray, &t))
        {
            return -1;
        }
        best_t = t;
        best = (best >= 0) ? best : 0;
        if (body->piece_count <= 0)
        {
            return -1;
        }
    }
    if (best >= 0 && out_t)
    {
        *out_t = best_t;
    }
    return best;
}

int World3d_RayCast(const World3d *world3d, Ray3d ray, EntityStatusFlags required_status, float *out_t)
{
    if (!world3d)
    {
        return -1;
    }
    int best = -1;
    float best_t = INFINITY;
    for (int i = 0; i < world3d->bodies.count; i++)
    {
        const Body3d *body = &BODIES(world3d)[i];
        if ((body->flags.status_flags & required_status) != required_status)
        {
            continue; // The ray passes through it (picking: not SELECTABLE)
        }
        // The nearest piece the ray enters is where it enters the body.
        float t = 0.0f;
        if (World3d_RayCastPieces(body, ray, &t) >= 0 && t < best_t)
        {
            best_t = t;
            best = i;
        }
    }
    if (best >= 0 && out_t)
    {
        *out_t = best_t;
    }
    return best;
}

EntityId World3d_PickBodyInWorld(const World2d *world, Ray3d local_ray, float *out_t)
{
    if (!world || !world->world3d)
    {
        return INVALID_ENTITY_ID;
    }
    float t = 0.0f;
    // Only bodies that can be picked, as 2D picking takes only ALIVE and SELECTABLE entities.
    int index = World3d_RayCast(world->world3d, local_ray, ENTITY_STATUS_FLAG_ALIVE | ENTITY_STATUS_FLAG_SELECTABLE, &t);
    if (index < 0 || BODIES(world->world3d)[index].id == INVALID_ENTITY_ID)
    {
        return INVALID_ENTITY_ID;
    }
    if (out_t)
    {
        *out_t = t;
    }
    return BODIES(world->world3d)[index].id;
}
EntityId World3d_PickBody(const Universe *u, Ray3d source_ray, float *out_t)
{
    EntityId best = INVALID_ENTITY_ID;
    float best_t = INFINITY;
    for (int i = 0; u && i < u->world_count; i++)
    {
        const World2d *world = &u->worlds[i];
        if (world->kind != WORLD_KIND_3D || !world->world3d || !Universe_IsWorldVisible(u, world))
        {
            continue;
        }
        // The ray in the world's local space (the same t names the same point in both, so hits compare directly).
        Ray3d local;
        if (!World3d_RayToLocal(world, source_ray, &local))
        {
            continue;
        }
        float t = 0.0f;
        EntityId id = World3d_PickBodyInWorld(world, local, &t);
        if (id != INVALID_ENTITY_ID && t < best_t)
        {
            best_t = t;
            best = id;
        }
    }
    if (best != INVALID_ENTITY_ID && out_t)
    {
        *out_t = best_t;
    }
    return best;
}
bool World3d_IsDrawnBlock(const Space2d *space, int col, int row)
{
    // Present and solid. Absent cells are blocks to the bodies (World3d_IsBlockCell) but nothing is drawn for them.
    return col >= 0 && row >= 0 && col < space->columns && row < space->rows &&
           Cell_IsPresent(space, (row * space->columns) + col) && World3d_IsBlockCell(space, col, row);
}
// Clips the parameter range [*t_in, *t_out] to where origin + t * direction lies within lo .. hi on one axis (the slab
// test). False when nothing is left.
static bool ClipRaySlab(float origin, float direction, float lo, float hi, float *t_in, float *t_out)
{
    if (fabsf(direction) <= 1e-12f)
    {
        return origin >= lo && origin <= hi; // Parallel to the slab: inside it for every t, or never
    }
    float a = (lo - origin) / direction;
    float b = (hi - origin) / direction;
    *t_in = fmaxf(*t_in, fminf(a, b));
    *t_out = fminf(*t_out, fmaxf(a, b));
    return *t_in <= *t_out;
}
bool World3d_RayCastGrid(const Space2d *space, Ray3d ray, float max_t, World3dGridHit *out)
{
    if (!space || !out || space->columns <= 0 || space->rows <= 0 || !(max_t >= 0.0f))
    {
        return false;
    }
    const Vector3d o = ray.origin;
    const Vector3d d = ray.direction;
    if (!isfinite(o.x) || !isfinite(o.y) || !isfinite(o.z) || !isfinite(d.x) || !isfinite(d.y) || !isfinite(d.z) ||
        (d.x == 0.0f && d.y == 0.0f && d.z == 0.0f))
    {
        return false;
    }
    const float x0 = space->grid_origin.x;
    const float y0 = space->grid_origin.y;
    // Both the floor and the blocks lie over the grid rectangle, so only the part of the ray inside it matters.
    float t_in = 0.0f;
    float t_out = max_t;
    if (!ClipRaySlab(o.x, d.x, x0, x0 + (float)space->columns, &t_in, &t_out) ||
        !ClipRaySlab(o.y, d.y, y0, y0 + (float)space->rows, &t_in, &t_out))
    {
        return false;
    }
    // The floor plane z = 0 within that span (met from either side).
    float t_floor = INFINITY;
    if (fabsf(d.z) > 1e-12f)
    {
        const float t = -o.z / d.z;
        if (t >= t_in && t <= t_out)
        {
            t_floor = t;
        }
    }
    // The span of t during which the ray is within the blocks' height 0 .. WORLD3D_BLOCK_HEIGHT.
    float tz_lo = -INFINITY;
    float tz_hi = INFINITY;
    bool within_height = true;
    if (fabsf(d.z) > 1e-12f)
    {
        const float a = -o.z / d.z;
        const float b = (WORLD3D_BLOCK_HEIGHT - o.z) / d.z;
        tz_lo = fminf(a, b);
        tz_hi = fmaxf(a, b);
    }
    else
    {
        within_height = o.z >= 0.0f && o.z <= WORLD3D_BLOCK_HEIGHT;
    }
    // The blocks, cell by cell along the ray (Amanatides and Woo's grid traversal, as World3d_RayCastStatic does, but
    // starting wherever the ray enters the grid). In each cell the ray spends t_enter .. t_leave; a drawn block there
    // is met where that span overlaps the height span.
    float t_block = INFINITY;
    int block_col = 0;
    int block_row = 0;
    if (within_height)
    {
        const float px = o.x + (d.x * t_in);
        const float py = o.y + (d.y * t_in);
        int col = (int)floorf(px - x0);
        int row = (int)floorf(py - y0);
        col = col < 0 ? 0 : (col >= space->columns ? space->columns - 1 : col);
        row = row < 0 ? 0 : (row >= space->rows ? space->rows - 1 : row);
        const int step_x = (d.x > 0.0f) ? 1 : -1;
        const int step_y = (d.y > 0.0f) ? 1 : -1;
        const float delta_x = (fabsf(d.x) > 1e-12f) ? 1.0f / fabsf(d.x) : INFINITY;
        const float delta_y = (fabsf(d.y) > 1e-12f) ? 1.0f / fabsf(d.y) : INFINITY;
        float next_x = (fabsf(d.x) > 1e-12f) ? ((x0 + (float)(col + (step_x > 0 ? 1 : 0))) - o.x) / d.x : INFINITY;
        float next_y = (fabsf(d.y) > 1e-12f) ? ((y0 + (float)(row + (step_y > 0 ? 1 : 0))) - o.y) / d.y : INFINITY;
        float t_enter = t_in;
        const int max_cells = space->columns + space->rows + 2;
        for (int n = 0; n < max_cells && t_enter <= t_out && t_enter <= t_floor; n++)
        {
            const float t_leave = fminf(fminf(next_x, next_y), t_out);
            if (World3d_IsDrawnBlock(space, col, row))
            {
                const float lo = fmaxf(t_enter, tz_lo);
                const float hi = fminf(t_leave, tz_hi);
                if (lo <= hi)
                {
                    t_block = lo;
                    block_col = col;
                    block_row = row;
                    break;
                }
            }
            // On to the neighbouring cell across whichever edge comes first.
            if (next_x < next_y)
            {
                t_enter = next_x;
                next_x += delta_x;
                col += step_x;
            }
            else
            {
                t_enter = next_y;
                next_y += delta_y;
                row += step_y;
            }
            if (col < 0 || row < 0 || col >= space->columns || row >= space->rows)
            {
                break; // Left the grid
            }
        }
    }
    // The nearer of the block and the floor (a block's hit wins a tie: it stands on that floor).
    if (t_block <= t_floor && isfinite(t_block))
    {
        *out = (World3dGridHit){t_block, Ray3d_PointAt(ray, t_block), block_col, block_row};
        return true;
    }
    if (isfinite(t_floor))
    {
        const Vector3d point = Ray3d_PointAt(ray, t_floor);
        int col = (int)floorf(point.x - x0);
        int row = (int)floorf(point.y - y0);
        col = col < 0 ? 0 : (col >= space->columns ? space->columns - 1 : col);
        row = row < 0 ? 0 : (row >= space->rows ? space->rows - 1 : row);
        *out = (World3dGridHit){t_floor, point, col, row};
        return true;
    }
    return false;
}
bool World3d_HitBeats(float t_b, int depth_b, float t_best, int depth_best)
{
    const float eps = WORLD3D_PICK_EPSILON * fmaxf(1.0f, t_best);
    if (fabsf(t_b - t_best) <= eps)
    {
        return depth_b >= depth_best; // A tie: the deeper world (equal depth: the later one, drawn on top)
    }
    return t_b < t_best;
}
bool World3d_GroundBlocksHit(bool ground_valid, float t_ground, float t_hit, bool ground_xy_in_footprint)
{
    // The ground is met first (by more than rounding) and not through the world's own opening in it.
    const float eps = WORLD3D_PICK_EPSILON * fmaxf(1.0f, t_hit);
    return ground_valid && t_ground >= 0.0f && t_ground < t_hit - eps && !ground_xy_in_footprint;
}

bool World3d_RayToLocal(const World2d *world, Ray3d source_ray, Ray3d *out_local)
{
    // The origin is a point (w = 1); the direction a vector (w = 0), not renormalised, so t is kept.
    Matrix4x4 to_local;
    if (!world || !out_local || !Matrix4x4_Invert(World3d_LocalToRootMatrix(world), &to_local))
    {
        return false;
    }
    Vector4d o = Matrix4x4_MultiplyVector(to_local, (Vector4d){source_ray.origin.x, source_ray.origin.y, source_ray.origin.z, 1.0f});
    Vector4d d = Matrix4x4_MultiplyVector(to_local, (Vector4d){source_ray.direction.x, source_ray.direction.y,
                                                               source_ray.direction.z, 0.0f});
    *out_local = (Ray3d){{o.x, o.y, o.z}, {d.x, d.y, d.z}};
    return true;
}
