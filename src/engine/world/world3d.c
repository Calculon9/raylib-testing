/**********************************************************************************************
*
WORLD 3D MODULE (implementation)
*
The fixed-step rigid-body solver of 3D worlds (see world3d.h for the step, the static surroundings, sleeping and
events): the life cycle and body management, the broad phase, and the step that runs detection, the solve and sleeping
in order. Detection is in world3d_collide.c, the wake rules, touch events, solve and sleep islands in world3d_solver.c,
and ray casts and picking in world3d_raycast.c (all declared in world3d_internal.h, as for the 2D world's
world_internal.h).
*
**********************************************************************************************/
#include "system/frame_profiler.h" // PROFILE_BEGIN / PROFILE_END (the step phases; tests link a no-op stub)
#include "world/fluid_spill.h"       // FluidSpill_Release
#include "world/world3d_internal.h" // The shared includes, key helpers and types (also used by world3d_collide.c, world3d_solver.c, world3d_raycast.c)

//----------------------------------------------------------------------------------
// Life cycle
//----------------------------------------------------------------------------------

bool World3d_Create(GridSpace2d space_obj, float gravity, Universe *universe, EntityId parent_world_id, World3d *out_world)
{
    if (!out_world)
    {
        return false;
    }
    // The slot may hold the remains of an earlier world: start from zero, keeping only the tunnel the universe pointed at
    // the new world's frames (CreateAndBindWorld).
    const FrameTunnel tunnel = out_world->base.tunnel;
    MemorySet(out_world, 0, sizeof(*out_world));
    out_world->base.tunnel = tunnel;
    // The kind-neutral part first: id, registry entry, ancestry, flags and the container friction and restitution.
    if (!World_InitCommon(&out_world->base, WORLD_KIND_3D, space_obj, gravity, universe, parent_world_id))
    {
        return false;
    }
    if (!World3d_InitEngine(out_world))
    {
        World_ReleaseCommon(&out_world->base);
        return false;
    }
    return true;
}

bool World3d_InitEngine(World3d *world3d)
{
    if (!world3d)
    {
        return false;
    }
    // The matter store is far larger than the rest of the world, so it is on the heap (the world itself sits in the
    // universe's slot array by value).
    world3d->matter = (MatterDebrisStore *)TryAllocateBytes(sizeof(MatterDebrisStore));
    if (!world3d->matter)
    {
        LOG_ERROR("World3d_InitEngine: out of memory.\n");
        return false;
    }
    *world3d->matter = (MatterDebrisStore){0};
    // The 2D solver's settings (Kp, beta, slop, restitution threshold, wake depth ...), with twice its velocity
    // iterations: a face resting on a face has four contacts here where the 2D engine has one, and a stack of four
    // cubes settles to rest at K = 8 but still rocks at K = 4 (measured, tests/world3d_solver_test.c).
    world3d->config = ContactSolverConfig_Default();
    world3d->config.velocity_iterations = 8;
    // The static world's friction and restitution are the world's container's (its walls and solid cells in 2D).
    world3d->restitution = world3d->base.grid_space.object.restitution;
    world3d->friction = world3d->base.grid_space.object.friction;
    // The lists, as the 2D world's (LArray: they grow on push).
    world3d->bodies = MakeLArray(16, sizeof(Body3d));
    world3d->contacts = MakeLArray(64, sizeof(Contact3d));
    world3d->contact_rows = MakeLArray(64, sizeof(World3dContactRows));
    world3d->touches = MakeLArray(64, sizeof(uint64_t));
    world3d->touches_previous = MakeLArray(64, sizeof(uint64_t));
    world3d->events = MakeLArray(16, sizeof(World3dEvent));
    world3d->pairs = MakeLArray(64, sizeof(uint64_t));
    world3d->resting = MakeLArray(16, sizeof(World3dRestingPair));
    world3d->resting_contacts = MakeLArray(64, sizeof(Contact3d));
    world3d->resting_next = MakeLArray(16, sizeof(World3dRestingPair));
    world3d->resting_contacts_next = MakeLArray(64, sizeof(Contact3d));
    world3d->seam_masks = MakeLArray(16, sizeof(uint64_t));
    // Vertical placement: on the root floor, heights scaled as the x axis is (today's placement).
    world3d->origin_z = WORLD3D_ORIGIN_Z_DEFAULT;
    world3d->scale_z = WORLD3D_SCALE_Z_DEFAULT;
    world3d->gravity_x = WORLD3D_GRAVITY_X_DEFAULT; // No sideways pull until the world is given one
    world3d->layers = WORLD3D_LAYERS_DEFAULT;
    return true;
}

void World3d_Destroy(World3d *world)
{
    if (!world)
    {
        return;
    }
    World3d *w = world;
    FluidSpill_Release(w); // Before the volume its cells follow
    World3d_ReleaseVolume(w);
    if (w->matter)
    {
        MatterDebris_ClearPending(w->matter); // Breaks still waiting to be cut into debris
        Deallocate((void **)&w->matter, sizeof(MatterDebrisStore));
    }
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
    FreeArray((void **)&w->shape_key, w->scratch_capacity, sizeof(uint64_t));
    FreeArray((void **)&w->solver_bodies, w->scratch_capacity + 1, sizeof(World3dSolverBody));
    FreeArray((void **)&w->island_change, w->scratch_capacity, sizeof(float));
    World3dSeams_Free(w);
    ClearLArray(&w->contact_rows);
    ClearDArray(&w->base.grid_space.space.cells); // The world's grid, as World2d_Destroy frees it
    MemorySet(w, 0, sizeof(*w));
}

int World3d_AddBody(World3d *world3d, const Body3d *body)
{
    if (!world3d || !body || world3d->bodies.count >= WORLD3D_MAX_BODIES || !LArray_Push(&world3d->bodies, (void *)body))
    {
        return -1;
    }
    return world3d->bodies.count - 1;
}

EntityId World3d_AddBodyWithId(World3d *world, const Body3d *body, EntityId id)
{
    if (!world || !body || id == INVALID_ENTITY_ID)
    {
        return INVALID_ENTITY_ID;
    }
    Body3d named = *body;
    named.id = id;
    // The id's components shape the body as they did whatever it was before (a loaded body, an entity moved in, a body
    // from another world): a portal makes it a sensor and may hold it.
    World3d_ApplyAttachedComponents(&named);
    int index = World3d_AddBody(world, &named);
    if (index < 0)
    {
        return INVALID_ENTITY_ID;
    }
    if (!EntityRegistry_SetBody3dLocation(id, world->base.grid_space.object.id, index))
    {
        world->bodies.count--; // Undo the add: an unlocated body could never be found or removed
        return INVALID_ENTITY_ID;
    }
    return id;
}

EntityId World3d_SpawnBody(World3d *world, const Body3d *body)
{
    if (!world)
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

// The lookup shared by Universe_GetBody3d and World3d_GetBody: resolves the body's world through `u`, writing the
// world's pointer to *out_world when the body is live.
static Body3d *FindBody3d(const Universe *u, EntityId id, World3d **out_world)
{
    EntityId world_id = INVALID_ENTITY_ID;
    int index = -1;
    if (!u || !EntityRegistry_GetBody3dLocation(id, &world_id, &index))
    {
        return NULL;
    }
    // Universe_GetWorldById takes a mutable universe; reading through it here changes nothing.
    World3d *world = Universe_GetWorld3dById((Universe *)u, world_id);
    if (!world || index < 0 || index >= world->bodies.count || BODIES(world)[index].id != id)
    {
        return NULL;
    }
    if (out_world)
    {
        *out_world = world;
    }
    return &BODIES(world)[index];
}
Body3d *Universe_GetBody3d(const Universe *u, EntityId entity_id, EntityId *world_id_out)
{
    World3d *world = NULL;
    Body3d *body = FindBody3d(u, entity_id, &world);
    if (body && world_id_out)
    {
        *world_id_out = world->base.grid_space.object.id;
    }
    return body;
}
Body3d *World3d_GetBody(EntityId id, World3d **out_world)
{
    return FindBody3d(&G_Universe, id, out_world);
}

// A stand-in 2D body carrying the body's flags (and id), for the 2D component lifecycle to act on: the lifecycle only
// reads and writes an entity's flags, its id and its spin, so running it on this and copying the flags back gives a
// body exactly the flags a 2D body would get.
static Body2d LifecycleStandIn(const Body3d *body)
{
    Body2d stand_in = {0};
    stand_in.id = body->id;
    stand_in.roles = body->flags.roles;
    stand_in.collision_role_mask = body->flags.collision_role_mask;
    stand_in.capabilities = body->flags.capabilities;
    stand_in.constraints = body->flags.constraints;
    stand_in.status_flags = body->flags.status_flags;
    return stand_in;
}

// Copy the stand-in's flags back to the body and bring its native state in line (Body3d_ApplyFlags).
static void TakeFlagsFromStandIn(Body3d *body, const Body2d *stand_in)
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
    Body2d stand_in = LifecycleStandIn(body);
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
    Body2d stand_in = LifecycleStandIn(body);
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
    World3d *world = NULL;
    Body3d *body = World3d_GetBody(id, &world);
    if (!body)
    {
        return false;
    }
    if (out_body)
    {
        *out_body = *body; // Copied before the swap-pop below overwrites its slot
    }
    World3d *w = world;
    int index = (int)(body - BODIES(w));
    // The last body fills the gap (LArray_SwapPopAt), and the registry learns its new index.
    LArray_SwapPopAt(&w->bodies, index);
    if (index < w->bodies.count && BODIES(w)[index].id != INVALID_ENTITY_ID)
    {
        EntityRegistry_SetBody3dLocation(BODIES(w)[index].id, world->base.grid_space.object.id, index);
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

// Collision detection (the static world, spheres, convex polyhedra, matter cells and the per-pair dispatch:
// CollideStatic and CollidePair) is in world3d_collide.c. The wake rules, touch events, solve and sleep islands are in
// world3d_solver.c (all declared in world3d_internal.h).

//----------------------------------------------------------------------------------
// The step
//----------------------------------------------------------------------------------

// Grow the per-body scratch arrays (inverse inertia, position deltas, islands, shape keys, solver bodies) together to at
// least `count`. False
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
    uint64_t *shape_keys = (uint64_t *)TryAllocateBytes((size_t)capacity * sizeof(uint64_t));
    // One more solver body than bodies: the static world's (SOLVER BODIES AND ROWS, world3d.h).
    World3dSolverBody *solver = (World3dSolverBody *)TryAllocateBytes((size_t)(capacity + 1) * sizeof(World3dSolverBody));
    float *changes = (float *)TryAllocateBytes((size_t)capacity * sizeof(float));
    if (!inertia || !deltas || !islands || !shape_keys || !solver || !changes)
    {
        FreeArray((void **)&inertia, capacity, sizeof(Basis3d));
        FreeArray((void **)&deltas, capacity, sizeof(Vector3d));
        FreeArray((void **)&islands, capacity, sizeof(int));
        FreeArray((void **)&shape_keys, capacity, sizeof(uint64_t));
        FreeArray((void **)&solver, capacity + 1, sizeof(World3dSolverBody));
        FreeArray((void **)&changes, capacity, sizeof(float));
        return false;
    }
    FreeArray((void **)&w->inv_inertia, w->scratch_capacity, sizeof(Basis3d));
    FreeArray((void **)&w->position_delta, w->scratch_capacity, sizeof(Vector3d));
    FreeArray((void **)&w->island, w->scratch_capacity, sizeof(int));
    FreeArray((void **)&w->shape_key, w->scratch_capacity, sizeof(uint64_t));
    FreeArray((void **)&w->solver_bodies, w->scratch_capacity + 1, sizeof(World3dSolverBody));
    FreeArray((void **)&w->island_change, w->scratch_capacity, sizeof(float));
    w->inv_inertia = inertia;
    w->position_delta = deltas;
    w->island = islands;
    w->shape_key = shape_keys;
    w->solver_bodies = solver;
    w->island_change = changes;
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
    uint64_t h = Hash_Fnv1a64(HASH_FNV1A64_SEED, body->pieces, (size_t)body->piece_count * sizeof(body->pieces[0]));
    h = Hash_Fnv1a64(h, &body->flags, sizeof(body->flags));
    const MatterGrid *cells = CellsOf(body);
    const uint64_t extra = ((uint64_t)(unsigned int)body->piece_count << 33) | ((uint64_t)(body->sensor ? 1u : 0u) << 32) |
                           (uint64_t)(cells ? cells->revision : 0u);
    return Hash_Fnv1a64(h, &extra, sizeof(extra));
}

// CONTACT REUSE. Detecting a pair's contacts is the most expensive part of a step, so a pair's contacts are kept (as an
// entry of World3d.resting, with the two bodies' poses when they were detected) and used again on the next step when they
// still hold, in two cases:
//  - the pair rests: neither body is awake and dynamic, and both are bit for bit where they were. The contacts are used
//    as they were (a sleeping pile of matter debris costs no box tests).
//  - the pair is RECYCLED: both bodies have moved only a little, so the contact points are the same apart from how far
//    they have moved. Each contact's point and depth are brought up to date from the bodies' movement and its normal is
//    kept (the technique of Box2D v3's contact recycling). Used for awake pairs too, such as a pile that has nearly
//    settled, where each pair's contacts are re-found every step for nothing.
// An entry is valid only while both bodies are the same (ids), with the same shape (pieces, flags, matter cell revision) and,
// for a body against the static world, the same static world around it (see DetectStatic). An entry is never refreshed
// while it is recycled, only when contacts are detected afresh, or the movement since then would add up.
// A body against the static world is an entry of its own: its `pair` is its index in the high half and 0 below, so it
// falls before that body's pairs, and both bodies of the entry are the same one. `cursor` walks last step's entries, which
// are sorted by `pair` as the candidate pairs are.

// Last step's entry for `pair`, when there is one and it describes these two bodies (ids and shapes; not their poses).
// For a body's static entry both are the same body, with `shape_b` its StaticWorldKey.
static const World3dRestingPair *FindResting(World3d *w, uint64_t pair, int *cursor, const Body3d *body_a,
                                             const Body3d *body_b, uint64_t shape_a, uint64_t shape_b)
{
    const World3dRestingPair *last = (const World3dRestingPair *)w->resting.items;
    while (*cursor < w->resting.count && last[*cursor].pair < pair)
    {
        (*cursor)++;
    }
    const World3dRestingPair *entry = (*cursor < w->resting.count && last[*cursor].pair == pair) ? &last[*cursor] : NULL;
    if (entry && entry->id_a == body_a->id && entry->id_b == body_b->id && entry->shape_a == shape_a &&
        entry->shape_b == shape_b)
    {
        return entry;
    }
    return NULL;
}

// Whether both bodies are bit for bit where `entry` found them.
static bool RestingPosesSame(const World3dRestingPair *entry, const Body3d *body_a, const Body3d *body_b)
{
    return memcmp(&entry->position_a, &body_a->position, sizeof(Vector3d)) == 0 &&
           memcmp(&entry->position_b, &body_b->position, sizeof(Vector3d)) == 0 &&
           memcmp(&entry->orientation_a, &body_a->orientation, sizeof(Quaternion3d)) == 0 &&
           memcmp(&entry->orientation_b, &body_b->orientation, sizeof(Quaternion3d)) == 0;
}

// The angle (radians, small-angle) between orientation `from` and `to`: twice the vector part of the turn between them.
static float TurnAngle(Quaternion3d from, Quaternion3d to)
{
    const Quaternion3d turn = Quaternion_Multiply(to, Quaternion_Conjugate(from));
    return 2.0f * sqrtf((turn.x * turn.x) + (turn.y * turn.y) + (turn.z * turn.z)); // The vector part's length
}

// An upper bound on how far any point of either body can have moved relative to the other since `entry` was detected:
// the bodies' relative translation, plus each body's turn times how far its points reach from its centre. For a static
// entry (`body_b` is NULL) only body A moves.
static float RelativeMovement(const World3dRestingPair *entry, const Body3d *body_a, const Body3d *body_b)
{
    Vector3d moved = VectorDiff_3d(body_a->position, entry->position_a);
    float turned = TurnAngle(entry->orientation_a, body_a->orientation) * BodyReach(body_a);
    if (body_b)
    {
        moved = VectorDiff_3d(moved, VectorDiff_3d(body_b->position, entry->position_b));
        turned += TurnAngle(entry->orientation_b, body_b->orientation) * BodyReach(body_b);
    }
    return VectorMagnitude_3d(moved) + turned;
}

// Append last step's contacts of `entry` to this step's, as they were.
static void ReuseResting(World3d *w, const World3dRestingPair *entry)
{
    const Contact3d *contacts = (const Contact3d *)w->resting_contacts.items;
    for (int k = 0; k < entry->count; k++)
    {
        LArray_Push(&w->contacts, (void *)&contacts[entry->first + k]);
    }
}

// Append `entry`'s contacts to this step's brought up to date for the bodies' movement since they were detected
// (`body_b` is NULL against the static world). Each contact point is carried with the bodies: its offset from each body's
// centre turns with that body, the point is put between the two carried positions, and its depth changes by how far they
// moved apart along the normal (which is kept). One that no longer overlaps is dropped.
static void RecycleResting(World3d *w, const World3dRestingPair *entry, const Body3d *body_a, const Body3d *body_b)
{
    const Contact3d *contacts = (const Contact3d *)w->resting_contacts.items;
    const Quaternion3d turn_a = Quaternion_Multiply(body_a->orientation, Quaternion_Conjugate(entry->orientation_a));
    const Quaternion3d turn_b = body_b ? Quaternion_Multiply(body_b->orientation, Quaternion_Conjugate(entry->orientation_b))
                                       : IDENTITY_QUATERNION;
    for (int k = 0; k < entry->count; k++)
    {
        Contact3d contact = contacts[entry->first + k];
        const Vector3d on_a = VectorSum_3d(body_a->position,
                                           Quaternion_RotateVector(turn_a, VectorDiff_3d(contact.point, entry->position_a)));
        const Vector3d moved_a = VectorDiff_3d(on_a, contact.point);
        Vector3d moved_b = ZERO_VECTOR_3D;
        if (body_b)
        {
            const Vector3d on_b = VectorSum_3d(
                body_b->position, Quaternion_RotateVector(turn_b, VectorDiff_3d(contact.point, entry->position_b)));
            moved_b = VectorDiff_3d(on_b, contact.point);
        }
        // The normal points from B toward A: A moving along it opens the contact, B moving along it closes it.
        contact.depth0 += VectorDot_3d(contact.normal, VectorDiff_3d(moved_b, moved_a));
        if (contact.depth0 <= 0.0f)
        {
            continue;
        }
        contact.point = VectorSum_3d(contact.point, VectorScale_3d(VectorSum_3d(moved_a, moved_b), 0.5f));
        LArray_Push(&w->contacts, (void *)&contact);
    }
}

// Keep the contacts this step found from `before` on (the new ones, reused or detected) as the entry of `pair` for the
// next step to find, with the bodies' poses as they are now.
static void KeepResting(World3d *w, uint64_t pair, const Body3d *body_a, const Body3d *body_b, uint64_t shape_a,
                        uint64_t shape_b, int before)
{
    // (no contacts is kept too: a near miss between sleepers is not tested again either)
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

// Keep a recycled `entry` for the next step exactly as it was found (its poses and contacts of the step it was detected),
// so the movement is always measured from there and never adds up unseen.
static void CarryResting(World3d *w, const World3dRestingPair *entry)
{
    World3dRestingPair carried = *entry;
    carried.first = w->resting_contacts_next.count;
    carried.recycled = entry->recycled + 1;
    LArray_Push(&w->resting_next, (void *)&carried);
    const Contact3d *contacts = (const Contact3d *)w->resting_contacts.items;
    for (int k = 0; k < entry->count; k++)
    {
        LArray_Push(&w->resting_contacts_next, (void *)&contacts[entry->first + k]);
    }
}

// How a pair or a static entry is settled this step: contacts used as they were, brought up to date, or found afresh.
typedef enum
{
    REUSE_NONE,     // Detect afresh
    REUSE_SAME,     // Neither body moved: use the contacts as they were
    REUSE_RECYCLED, // Bodies moved a little: bring the contacts up to date
} ReuseKind;

// Whether `entry` can stand in for detection now: the bodies are where it found them, or have moved little enough
// (WORLD3D_RECYCLE_TOLERANCE) that its contacts, brought up to date, still hold. A recycled entry needs a contact to bring
// up to date (a near miss could start touching), is used for at most WORLD3D_RECYCLE_MAX_STEPS steps in a row, and only
// while a body is awake: a pair that has come to rest is detected once at the pose it rests in, which is then kept.
static ReuseKind ClassifyReuse(const World3dRestingPair *entry, const Body3d *body_a, const Body3d *body_b, bool resting)
{
    if (RestingPosesSame(entry, body_a, body_b))
    {
        return REUSE_SAME;
    }
    if (!resting && entry->count > 0 && entry->recycled < WORLD3D_RECYCLE_MAX_STEPS && RelativeMovement(entry, body_a, body_b == body_a ? NULL : body_b) < WORLD3D_RECYCLE_TOLERANCE)
    {
        return REUSE_RECYCLED;
    }
    return REUSE_NONE;
}

// Bodies a and b (a < b) against each other: contacts used as they were or brought up to date when the entry allows
// (above), else detected afresh.
static void DetectPair(World3d *w, int a, int b, int *cursor)
{
    const uint64_t pair = ((uint64_t)a << 32) | (uint64_t)b;
    const Body3d *body_a = &BODIES(w)[a];
    const Body3d *body_b = &BODIES(w)[b];
    const int before = w->contacts.count;
    const uint64_t shape_a = w->shape_key[a];
    const uint64_t shape_b = w->shape_key[b];
    const World3dRestingPair *entry = FindResting(w, pair, cursor, body_a, body_b, shape_a, shape_b);
    const bool resting = !IsAwakeDynamic(w, a) && !IsAwakeDynamic(w, b);
    const ReuseKind reuse = entry ? ClassifyReuse(entry, body_a, body_b, resting) : REUSE_NONE;
    if (reuse == REUSE_RECYCLED)
    {
        RecycleResting(w, entry, body_a, body_b);
        CarryResting(w, entry);
        PROFILE_COUNT_ADD(PROFC_PAIRS_REUSED_3D, 1);
        return;
    }
    if (reuse == REUSE_SAME)
    {
        ReuseResting(w, entry);
        PROFILE_COUNT_ADD(PROFC_PAIRS_REUSED_3D, 1);
    }
    else
    {
        CollidePair(w, a, b);
        if (CellsOf(body_a) || CellsOf(body_b))
        {
            ReduceContacts(w, before, MATTER_CONTACT_LIMIT);
        }
        PROFILE_COUNT_ADD(PROFC_PAIRS_DETECTED_3D, 1);
    }
    KeepResting(w, pair, body_a, body_b, shape_a, shape_b, before);
}

// Body `index` (dynamic) against the static world: contacts used as they were or brought up to date when the entry allows,
// else detected afresh. The entry is valid only while the static world around the body is unchanged (StaticWorldKey).
static void DetectStatic(World3d *w, const StaticWorld *world, int index, int *cursor)
{
    const Body3d *body = &BODIES(w)[index];
    const uint64_t pair = (uint64_t)index << 32;
    const int before = w->contacts.count;
    const uint64_t shape = w->shape_key[index];
    const uint64_t world_key = StaticWorldKey(world, body);
    const World3dRestingPair *entry = FindResting(w, pair, cursor, body, body, shape, world_key);
    const ReuseKind reuse = entry ? ClassifyReuse(entry, body, body, !IsAwakeDynamic(w, index)) : REUSE_NONE;
    if (reuse == REUSE_RECYCLED)
    {
        RecycleResting(w, entry, body, NULL);
        CarryResting(w, entry);
        return;
    }
    if (reuse == REUSE_SAME)
    {
        ReuseResting(w, entry);
    }
    else
    {
        CollideStatic(w, world, index);
        if (CellsOf(body))
        {
            ReduceContacts(w, before, MATTER_CONTACT_LIMIT); // A matter body on the floor touches by every box
        }
    }
    KeepResting(w, pair, body, body, shape, world_key, before);
}// One fixed step of the whole world (see world3d.h).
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
            // Scaled by the body's own gravity scale, as a 2D body's pull is.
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
    for (int i = 0; i < count; i++)
    {
        w->shape_key[i] = ShapeKey(&BODIES(w)[i]); // Once per body: each is in its static entry and several pairs
    }
    World3dSeams_Update(w); // The static bodies' closed faces (which also go into their shape keys)
    w->resting_contacts_next.count = 0;
    int resting_cursor = 0;
    PROFILE_BEGIN(PROF_3D_BROAD);
    const bool swept = FindCandidatePairs(w, count);
    PROFILE_END(PROF_3D_BROAD);
    const uint64_t *pairs = (const uint64_t *)w->pairs.items;
    int next_pair = 0;
    PROFILE_BEGIN(PROF_3D_DETECT);
    for (int i = 0; i < count; i++)
    {
        if (BODIES(w)[i].inv_mass > 0.0f)
        {
            PROFILE_BEGIN(PROF_3D_STATIC);
            DetectStatic(w, world, i, &resting_cursor);
            PROFILE_END(PROF_3D_STATIC);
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
    PROFILE_END(PROF_3D_DETECT);
    // This step's resting pairs become the ones the next step looks up (swap, so neither list is reallocated).
    LArray swap_pairs = w->resting;
    w->resting = w->resting_next;
    w->resting_next = swap_pairs;
    LArray swap_contacts = w->resting_contacts;
    w->resting_contacts = w->resting_contacts_next;
    w->resting_contacts_next = swap_contacts;

    // 3 and 4. Wake, events, and which contacts are solved.
    PROFILE_BEGIN(PROF_3D_EVENTS);
    WakeSleepers(w);
    UpdateTouches(w);
    PartitionActiveContacts(w);
    PROFILE_END(PROF_3D_EVENTS);

    // 5. Warm start, velocity iterations, position iterations.
    w->warm_hits = 0;
    PROFILE_BEGIN(PROF_3D_PREPARE);
    PrepareContacts(w, world);
    PROFILE_END(PROF_3D_PREPARE);
    PROFILE_BEGIN(PROF_3D_ITERATE);
    VelocityIterations(w);
    PositionIterations(w);
    PROFILE_END(PROF_3D_ITERATE);

    // 6. Integrate the awake bodies, with the position phase's correction; keep the impulses; sleep the quiet islands.
    PROFILE_BEGIN(PROF_3D_SLEEP);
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
    PROFILE_END(PROF_3D_SLEEP);
}

void World3d_Update(World3d *world, float frame_dt)
{
    World3d *w = world;
    if (!w)
    {
        return;
    }
    w->events.count = 0; // This frame's events replace the last frame's
    w->steps_last_update = 0;
    if (!(frame_dt > 0.0f))
    {
        return;
    }
    // The static world's friction and restitution are read from the world every update, as its gravity is below, so an edit in the World
    // Manager (Restitution, Friction) applies at once.
    w->restitution = world->base.grid_space.object.restitution;
    w->friction = world->base.grid_space.object.friction;
    World3d_SyncVolume(w); // The volume follows the grid's cells and size before anything collides with it
    StaticWorld surroundings = {&world->base.grid_space.space, world->base.grid_space.space.grid_origin.x,
                                world->base.grid_space.space.grid_origin.y, w->restitution, w->friction,
                                World3d_Volume(w)};
    Vector3d gravity = World3d_Gravity(w);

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
    w->steps_last_update = steps;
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
    return ClampFloat(scale_z, WORLD3D_SCALE_Z_MIN, WORLD3D_SCALE_Z_MAX);
}
bool World3d_SetOriginZ(World3d *world, float origin_z)
{
    if (!world || !isfinite(origin_z))
    {
        return false;
    }
    world->origin_z = origin_z;
    return true;
}
Vector3d World3d_Gravity(const World3d *world)
{
    return (Vector3d){world->gravity_x, world->base.gravity, -world->base.height_gravity};
}
float World3d_ClampGravityX(float gravity_x)
{
    if (!isfinite(gravity_x))
    {
        return WORLD3D_GRAVITY_X_DEFAULT;
    }
    return ClampFloat(gravity_x, -WORLD3D_GRAVITY_X_MAX, WORLD3D_GRAVITY_X_MAX);
}
bool World3d_SetGravityX(World3d *world, float gravity_x)
{
    if (!world || !isfinite(gravity_x))
    {
        return false;
    }
    world->gravity_x = World3d_ClampGravityX(gravity_x);
    return true;
}
int World3d_ClampLayers(int layers)
{
    return ClampInt(layers, 1, WORLD3D_LAYERS_MAX);
}
bool World3d_SetLayers(World3d *world, int layers)
{
    if (!world)
    {
        return false;
    }
    world->layers = World3d_ClampLayers(layers);
    return true;
}
bool World3d_SetScaleZ(World3d *world, float scale_z)
{
    if (!world || !isfinite(scale_z))
    {
        return false;
    }
    world->scale_z = World3d_ClampScaleZ(scale_z);
    return true;
}
Matrix4x4 World3d_LocalToRootMatrix(const World3d *world)
{
    return World_LocalToRootMatrix(&world->base);
}

Matrix4x4 World_LocalToRootMatrix(const World *world)
{
    const Matrix3x3 *m = &world->tunnel.source_to_dest_mtx;
    // A 2D world has no vertical placement: heights scale as its x axis does, from the root floor (the 3D defaults).
    const World3d *world_3d = World_AsConst3d(world);
    const float scale_z = world_3d ? world_3d->scale_z : WORLD3D_SCALE_Z_DEFAULT;
    const float origin_z = world_3d ? world_3d->origin_z : WORLD3D_ORIGIN_Z_DEFAULT;
    // Heights scale as the x axis does, times the world's own z multiplier. This is the 3D view's rule only: the 2D
    // view's ResolveWorldHeightColumn (world.c) keeps the plain |u| on purpose, because it draws no 3D bodies and
    // the 2D view has no use for a z origin or a z multiplier.
    float height_scale = sqrtf((m->col1.x * m->col1.x) + (m->col1.y * m->col1.y));
    height_scale *= scale_z;
    return (Matrix4x4){(Vector4d){m->col1.x, m->col1.y, 0.0f, 0.0f}, (Vector4d){m->col2.x, m->col2.y, 0.0f, 0.0f},
                       (Vector4d){0.0f, 0.0f, height_scale, 0.0f}, (Vector4d){m->col3.x, m->col3.y, origin_z, 1.0f}};
}

// Ray casts and picking (World3d_RayCast*, World3d_Pick*, World3d_RayToLocal, World3d_IsDrawnBlock and the pick
// tie-break helpers) are in world3d_raycast.c; World3d_CollectConvexSolids is there too.
