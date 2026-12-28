/**********************************************************************************************
 *
 * WORLD CONTACTS (detect/solve glue)
 *
 * Connects the engine to the pure contact solver in world/contact_cache.h. DETECT code (the pair,
 * container and solid-cell detectors) calls the Emit* functions to cache contacts; World2d_SolveContacts
 * runs the solver over them and is the ONLY place that writes the results back to entities.
 *
 **********************************************************************************************/
#include "world/world2d_internal.h"
#include "world/container_correction.h"
#include "world/contact_point.h"
#include "system/entities/damage_system.h"
#include "world/matter_body2d.h" // MatterBody2d_SurfaceAt (a matter entity's grip and bounce per contact)
#include "world/entity_gizmos.h"  // Gizmo_AddCollisionMarker (a touch that begins)
#include <math.h>                // sqrtf, fminf

// Physics step used by the solver: the same clamped delta as World2d_PhysicsJob and the old container pass.
float World2d_PhysicsDeltaTime(void)
{
    return fminf(frame_counter.delta_time, MAX_PHYSICS_DELTA_TIME);
}

// Find the body slot of an entity, gathering its working state on first touch. Returns -1 when the
// entity is not inside the object array or the cache cannot take another body.
static int AcquireEntityBody(World2d *world, const Body2d *entity)
{
    const Body2d *base = (const Body2d *)world->bodies.items;
    ptrdiff_t index = entity - base;
    if (index < 0 || index >= (ptrdiff_t)world->bodies.count)
        return -1;
    int slot = ContactCache_AcquireBody(&world->contact_cache, (int)index, entity->velocity.x, entity->velocity.y,
                                        entity->angular_velocity, entity->inverse_mass, entity->inverse_inertia);
    // The wake pass maps body slots back to entities through this id.
    ContactCache_SetBodyId(&world->contact_cache, slot, entity->id);
    return slot;
}

// Cache one pair contact from a SAT result. The pair is put in canonical order (lower entity slot first,
// normal negated if swapped) so warm-start keys and the tangent sign do not depend on which body the
// occupancy store listed first.
void World2d_EmitPairContact(World2d *world, Body2d *a, Body2d *b, const CollisionResult_SAT *result)
{
    Vector2d normal = result->collision_normal;
    if (EntityId_GetSlotIndex(a->id) > EntityId_GetSlotIndex(b->id))
    {
        Body2d *swap = a;
        a = b;
        b = swap;
        normal = VectorScale_2d(normal, -1.0f);
    }

    int body_a = AcquireEntityBody(world, a);
    int body_b = AcquireEntityBody(world, b);
    if (body_a < 0 || body_b < 0)
    {
        world->contact_cache.stats.dropped++;
        return;
    }

    Vector2d point = result->contact_point;
    ContactInput in = {0};
    // Touch the persistence record: a pair with no record yet is a NEW contact (wake event B for a sleeper).
    const bool touch_began = !ContactPersist_Touch(&world->contact_persist, a->id, b->id, normal.x, normal.y);
    if (touch_began)
    {
        in.flags |= CONTACT_FLAG_NEW;
        // The collision marker gizmo records only a touch that begins (a no-op while the gizmo is off). A 2D touch sits
        // at the upper body's height, where the two overlap in the 3D view.
        Gizmo_AddCollisionMarker(world->base.grid_space.object.id, (Vector3d){point.x, point.y, fmaxf(a->z, b->z)},
                                 (Vector3d){normal.x, normal.y, 0.0f});
    }
    in.id_a = a->id;
    in.id_b = b->id;
    in.body_a = body_a;
    in.body_b = body_b;
    in.kind = CONTACT_KIND_PAIR;
    in.nx = normal.x;
    in.ny = normal.y;
    in.px = point.x;
    in.py = point.y;
    in.rax = point.x - a->anchor_position.x;
    in.ray = point.y - a->anchor_position.y;
    in.rbx = point.x - b->anchor_position.x;
    in.rby = point.y - b->anchor_position.y;
    in.depth = result->penetration_depth;
    // A matter entity's surface where the contact touches it scales its own values (its cell's grip and bounce; 1 and
    // 1 otherwise). Under the geometric mean, scaling a side's value by s scales the pair's by sqrt(s).
    float grip_a, bounce_a, grip_b, bounce_b;
    MatterBody2d_SurfaceAt(a, point, &grip_a, &bounce_a);
    MatterBody2d_SurfaceAt(b, point, &grip_b, &bounce_b);
    in.restitution = fminf(CalcCollisionRestitution(a, b) * sqrtf(bounce_a * bounce_b), 1.0f);
    in.friction = CalcCollisionFriction(a, b) * sqrtf(grip_a * grip_b);
    in.flags |= ((a->status_flags & ENTITY_STATUS_FLAG_SLEEPING) ? CONTACT_FLAG_A_SLEEPING : 0u) |
                ((b->status_flags & ENTITY_STATUS_FLAG_SLEEPING) ? CONTACT_FLAG_B_SLEEPING : 0u);
    ContactCache_Add(&world->contact_cache, &in);
}

// Cache one static contact for an entity against the container wall or a solid cell. The partner is the
// solver's immovable slot 0, so the loops need no static branch. Normal points from the entity into the wall.
void World2d_EmitStaticContact(World2d *world, Body2d *entity, ContactKind kind, uint32_t aux, Vector2d normal_to_wall,
                       Vector2d contact_point, float depth)
{
    int body = AcquireEntityBody(world, entity);
    if (body < 0)
    {
        world->contact_cache.stats.dropped++;
        return;
    }
    const Body2d *container = &world->base.grid_space.object;
    ContactInput in = {0};
    in.id_a = entity->id;
    in.id_b = INVALID_ENTITY_ID;
    in.body_a = body;
    in.body_b = CONTACT_BODY_STATIC;
    in.kind = kind;
    in.aux = aux;
    in.nx = normal_to_wall.x;
    in.ny = normal_to_wall.y;
    in.px = contact_point.x;
    in.py = contact_point.y;
    in.rax = contact_point.x - entity->anchor_position.x;
    in.ray = contact_point.y - entity->anchor_position.y;
    in.depth = depth;
    // As a pair's: the entity's surface at the contact scales its side (the wall's is its own).
    float grip, bounce;
    MatterBody2d_SurfaceAt(entity, contact_point, &grip, &bounce);
    in.restitution = fminf(CalcCollisionRestitution(entity, container) * sqrtf(bounce), 1.0f);
    in.friction = CalcCollisionFriction(entity, container) * sqrtf(grip);
    in.flags = (entity->status_flags & ENTITY_STATUS_FLAG_SLEEPING) ? CONTACT_FLAG_A_SLEEPING : 0u;
    ContactCache_Add(&world->contact_cache, &in);
}

// Contact point of an entity against a wall or solid cell: the deepest support face's centre. `inward` points from
// the wall into the legal region. The tolerance is relative to the penetration and the entity's AABB half-diagonal.
Vector2d StaticContactPoint(const Body2d *entity, const Vector2d *vertices, size_t count, Vector2d inward, float depth)
{
    float extent = 0.5f * sqrtf(entity->bounds_size.x * entity->bounds_size.x + entity->bounds_size.y * entity->bounds_size.y);
    return FindDeepestSupportInterval(vertices, count, inward, ContactPoint_FaceTolerance(depth, extent), NULL, NULL);
}

// True for the physical, world-owned bodies the container acts on (the World2d_PhysicsJob gate).
static bool IsContainerBody(const World2d *world, const Body2d *entity)
{
    return (entity->status_flags & ENTITY_STATUS_FLAG_ALIVE) && !(entity->roles & ENTITY_ROLE_EFFECT) &&
           entity->parent_id == world->base.grid_space.object.id;
}

// DETECT the container walls. The legal region is the grid rectangle in space-local units; each penetrated
// axis (left/right, top/bottom) becomes one static contact carrying that axis' depth. No NO_CONTACT_RESPONSE
// test, as before; role masks must match in both directions. Vertices are transformed only for the few
// entities actually penetrating a wall.
void World2d_DetectContainerContacts(World2d *world)
{
    const Body2d *container = &world->base.grid_space.object;
    const Space2d *space = &world->base.grid_space.space;
    Vector2d grid_min = space->grid_origin;
    Vector2d grid_max = {space->grid_origin.x + (float)space->columns, space->grid_origin.y + (float)space->rows};

    Body2d *entity = NULL;
    LArray_ForEach(&world->bodies, Body2d *, entity)
    {
        if (!IsContainerBody(world, entity))
            continue;
        if (!(entity->collision_role_mask & container->roles) || !(container->collision_role_mask & entity->roles))
            continue;

        ContainerCorrection correction = ContainerCorrection_Compute(entity->bounds_origin, entity->bounds_size,
                                                                     entity->anchor_position, grid_min, grid_max);
        if (!(correction.depth_x > 0.0f) && !(correction.depth_y > 0.0f))
            continue;

        // A projectile touching a container wall is consumed instead of bouncing (no contact emitted).
        if (DamageSystem_ResolveEnvironmentHit(world, entity))
            continue;

        // A wall is a half-plane, so the support of ALL the pieces' corners together is the body's support.
        Vector2d vertices[COLLIDER2D_MAX_PIECES * COLLIDER2D_MAX_PIECE_POINTS] = {0};
        int count = Collider2d_WorldPoints(entity, vertices, COLLIDER2D_MAX_PIECES * COLLIDER2D_MAX_PIECE_POINTS);
        if (count < 1)
            continue;

        for (int axis = 0; axis < 2; axis++)
        {
            float depth = axis == 0 ? correction.depth_x : correction.depth_y;
            if (!(depth > 0.0f))
                continue;
            Vector2d inward = axis == 0 ? correction.normal_x : correction.normal_y;
            // Wall ids: 0 = left, 1 = right, 2 = top, 3 = bottom (warm-start key).
            int wall = axis == 0 ? (inward.x > 0.0f ? 0 : 1) : (inward.y > 0.0f ? 2 : 3);
            Vector2d point = StaticContactPoint(entity, vertices, (size_t)count, inward, depth);
            World2d_EmitStaticContact(world, entity, CONTACT_KIND_CONTAINER, (uint32_t)wall,
                              VectorScale_2d(inward, -1.0f), point, depth);
        }
    }
}

// Safety net after the solve: move any entity whose CENTRE escaped the grid back inside, shifting anchor
// and bounds together. The container contacts already removed wall penetration (final static sweep); this
// only covers an axis with no detected contact and oversized bodies. No impulse is applied.
void World2d_ClampBodiesToContainer(World2d *world)
{
    const Body2d *container = &world->base.grid_space.object;
    const Space2d *space = &world->base.grid_space.space;
    Vector2d grid_min = space->grid_origin;
    Vector2d grid_max = {space->grid_origin.x + (float)space->columns, space->grid_origin.y + (float)space->rows};

    Body2d *entity = NULL;
    LArray_ForEach(&world->bodies, Body2d *, entity)
    {
        if (!IsContainerBody(world, entity))
            continue;
        if (!(entity->collision_role_mask & container->roles) || !(container->collision_role_mask & entity->roles))
            continue;
        Vector2d shift = ContainerCorrection_ClampCentre(entity->anchor_position, grid_min, grid_max);
        if (shift.x != 0.0f || shift.y != 0.0f)
        {
            // A moved body must not stay a static sleeper: wake it and release what rested on it.
            Body2d_Wake(entity);
            ContactPersist_NoteGone(&world->contact_persist, entity->id);
            entity->anchor_position = VectorSum_2d(entity->anchor_position, shift);
            entity->bounds_origin = VectorSum_2d(entity->bounds_origin, shift);
        }
    }
}

// Write the solved state back to the entities (the only entity writes of the solve phase). Bodies are
// reloaded by object index each time: collision markers may have grown the object array during detect.
// A body that is still asleep is a static body in the solve (see World2d_SolveContacts): it is never written
// back, so it keeps the zero velocity and the position it went to sleep with.
static void ApplySolverResults(World2d *world)
{
    ContactCache *cache = &world->contact_cache;
    Body2d *entities = (Body2d *)world->bodies.items;
    int object_count = (int)world->bodies.count;

    for (int slot = 1; slot < cache->body_count; slot++)
    {
        const SolverBody *body = &cache->bodies[slot];
        if (body->object_index < 0 || body->object_index >= object_count)
            continue;
        if (!isfinite(body->vx) || !isfinite(body->vy) || !isfinite(body->w) ||
            !isfinite(body->dpx) || !isfinite(body->dpy))
        {
            LOG_WARN_LIMIT(1, 1.0f, "Contact solver produced a non-finite body state; entity %d keeps its old state.\n",
                           entities[body->object_index].id);
            continue;
        }

        Body2d *entity = &entities[body->object_index];
        if (entity->status_flags & ENTITY_STATUS_FLAG_SLEEPING)
            continue; // Static sleeper: its state is final (velocity zero, no position delta by construction).

        entity->velocity = (Vector2d){body->vx, body->vy};
        entity->angular_velocity = body->w;
        entity->momentum = VectorScale_2d(entity->velocity, entity->mass);

        // Positional correction accumulated by the solver; anchor and bounds origin always move together.
        if (body->dpx != 0.0f || body->dpy != 0.0f)
        {
            Vector2d shift = {body->dpx, body->dpy};
            entity->anchor_position = VectorSum_2d(entity->anchor_position, shift);
            entity->bounds_origin = VectorSum_2d(entity->bounds_origin, shift);
        }

        // A body overlapped deeper than the inhibit depth by an AWAKE body, the container or a solid cell must
        // not start sleeping (sleep would freeze the overlap, because sleeping pairs are skipped by detection).
        // Overlap against a SLEEPER is ignored (see ContactSolver_AccumulateBodyStats): a static sleeper cannot
        // yield, so staying awake would pin the body forever. Wake rule F still frees a sleeper embedded deeper
        // than wake_embed_depth, so residual overlap up to that depth may be frozen between sleepers.
        // Only the velocity solver makes resting bodies quiet enough to sleep.
        if (cache->body_stats[slot].max_depth0 > cache->config.sleep_inhibit_depth)
            entity->sleep_timer = 0.0f;

        Body2d_SyncOrientationToVelocity(entity);
    }
}

// Wake-pass host callback: classify an entity that is asleep right now (see SleeperKind).
static int WakeHost_SleeperKind(void *user, EntityId id)
{
    const Body2d *entity = (const Body2d *)World2d_GetBody((World2d *)user, id);
    if (!entity || !(entity->status_flags & ENTITY_STATUS_FLAG_SLEEPING))
        return SLEEPER_NONE;
    if (entity->inverse_mass == 0.0f)
        return entity->inverse_inertia == 0.0f ? SLEEPER_LOCKED : SLEEPER_ROTOR;
    return SLEEPER_DYNAMIC;
}

// Wake-pass host callback: wake a sleeping entity (loud flags it WOKEN so the wake propagates). False if it
// was not asleep or no longer resolves.
static bool WakeHost_Wake(void *user, EntityId id, bool loud)
{
    Body2d *entity = World2d_GetBody((World2d *)user, id);
    if (!entity || !(entity->status_flags & ENTITY_STATUS_FLAG_SLEEPING))
        return false;
    if (loud)
        Body2d_Wake(entity);
    else
        Body2d_WakeQuiet(entity);
    return true;
}

// Wake-pass host callback: hold an awake body just short of sleeping (a support record under it is ageing).
static void WakeHost_HoldSleep(void *user, EntityId id)
{
    World2d *world = (World2d *)user;
    Body2d_HoldSleep(World2d_GetBody(world, id), world->contact_persist.dt);
}

// Wake-pass host callback: are the two bodies still touching, or within the sleep-inhibit depth (0.05) of it?
// That margin is the overlap the engine already tolerates before refusing sleep, and a falling partner covers
// it in about 0.1 s (0.5 g t^2), so a partner that really leaves is noticed within a few frames.
static bool WakeHost_StillAdjacent(void *user, EntityId a, EntityId b)
{
    World2d *world = (World2d *)user;
    return World2d_CheckAdjacencySat(World2d_GetBody(world, a), World2d_GetBody(world, b),
                                 world->contact_cache.config.sleep_inhibit_depth);
}

// WAKE pass of the frame, between detection and the solve (static sleepers + event waking, sleep_wake.h).
// 1. Collect the bodies loudly woken since the last pass (WOKEN flag, read and cleared here).
// 2. Sweep the persistence set and wake sleepers on impact, new contact, support lost and neighbour waking.
// 3. A body woken now may have pairs with sleeping neighbours that were only CARRIED, not emitted. Detect
//    those through World2d_DetectPair (carried pairs are not marked resolved, so each pair's gameplay
//    callbacks still fire once), so the newly dynamic body is constrained in this same frame.
// Runs every tick, also with no contacts: support loss needs none.
void World2d_ResolveSleepWakes(World2d *world)
{
    ContactCache *cache = &world->contact_cache;
    ContactPersist *persist = &world->contact_persist;
    SleepWakeScratch *scratch = &world->sleep_wake_scratch;

    SleepWake_BeginFrame(scratch);
    Body2d *entity = NULL;
    LArray_ForEach(&world->bodies, Body2d *, entity)
    {
        if (entity->status_flags & ENTITY_STATUS_FLAG_WOKEN)
        {
            entity->status_flags &= ~ENTITY_STATUS_FLAG_WOKEN;
            SleepWake_AddPrevWoken(scratch, entity->id);
        }
    }

    int gone_count = 0;
    const GonePair *gone = ContactPersist_Sweep(persist, &gone_count);
    SleepWakeHost host = {world, WakeHost_SleeperKind, WakeHost_Wake, WakeHost_HoldSleep, WakeHost_StillAdjacent};
    int woken = SleepWake_Resolve(cache, persist, gone, gone_count, &host, scratch);
    // Sleep-onset hold: the next Body2d_Integrate decides sleep, so clamp the timers of bodies over an ageing record now.
    SleepWake_HoldAgeing(cache, persist, &host);

    if (woken > 0 && persist->records)
    {
        // Late detection. World2d_DetectPair only refreshes existing records here (Touch never inserts for a
        // carried pair), so the table is not rebuilt under this loop. A collision marker may grow the object array.
        for (int i = 0; i < persist->capacity; i++)
        {
            const PersistRecord *record = &persist->records[i];
            if (!ContactPersist_RecordLive(record) || !ContactPersist_IsCarriedThisFrame(persist, record))
                continue;
            if (SleepWake_WasWoken(scratch, record->id_a) || SleepWake_WasWoken(scratch, record->id_b))
                World2d_DetectPair(world, record->id_a, record->id_b, -1, &world->resolved_collisions);
        }
        SleepWake_ClearWarmOfWoken(cache, scratch);
    }

    if (persist->pending > 0)
        LOG_WARN_LIMIT(1, 1.0f, "Contact persistence: %d expired pairs are waiting for output space.\n", persist->pending);
    if (ContactPersist_TakeAllocFailureReport(persist) || SleepWake_TakeAllocFailureReport(scratch))
        LOG_ERROR("Contact persistence / wake lists allocation failed. Some wake events are delayed this tick.\n");
}

// SOLVE half of the frame. Order: sleepers made static, sort bottom-up, warm start, K velocity iterations,
// position iterations, per-body stats, write-back, and the warm table for next frame. No geometry tests
// and no gameplay callbacks happen here.
void World2d_SolveContacts(World2d *world, float dt)
{
    (void)dt; // The cache holds the step set by BeginFrame; kept in the signature for the call site's clarity.
    ContactCache *cache = &world->contact_cache;

    if (cache->count > 0)
    {
        // Static sleepers: World2d_ResolveSleepWakes has already woken whatever must move, so a body that is STILL
        // asleep now is immovable for this solve (zero inverse mass and inertia, like the container). An awake
        // body resting on it is supported as by the floor and its weight never reaches the sleeper.
        const Body2d *entities = (const Body2d *)world->bodies.items;
        int object_count = (int)world->bodies.count;
        for (int slot = 1; slot < cache->body_count; slot++)
        {
            int index = cache->bodies[slot].object_index;
            if (index >= 0 && index < object_count && (entities[index].status_flags & ENTITY_STATUS_FLAG_SLEEPING))
                cache->body_stats[slot].flags |= BODY_STAT_STATIC;
        }
        ContactCache_MakeSleepersStatic(cache);
        ContactCache_RefreshEffectiveMass(cache);

        const Space2d *space = &world->base.grid_space.space;
        ContactCache_Sort(cache, space->grid_origin.y, space->grid_origin.y + (float)space->rows);
        ContactSolver_WarmStart(cache);
        ContactSolver_VelocityIterations(cache);
        ContactSolver_PositionIterations(cache);
        ContactSolver_AccumulateBodyStats(cache);
        ApplySolverResults(world);
    }
    ContactCache_StoreWarm(cache);

    if (cache->stats.dropped > 0)
        LOG_WARN_LIMIT(1, 1.0f, "Contact cache dropped %d contacts this frame (capacity or invalid input).\n", cache->stats.dropped);
    if (cache->stats.warm_dropped > 0)
        LOG_WARN_LIMIT(1, 1.0f, "Warm-start table overflow: %d contacts start cold next frame.\n", cache->stats.warm_dropped);
    if (ContactCache_TakeAllocFailureReport(cache))
        LOG_ERROR("Contact cache allocation failed. Some contacts are dropped or start cold this tick.\n");
}
