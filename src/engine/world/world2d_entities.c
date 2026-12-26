/**********************************************************************************************
 *
 * WORLD ENTITY MANAGEMENT
 *
 **********************************************************************************************/

#include "world/world2d_internal.h"
#include "world/universe.h"
#include "entities/entity_registry.h"
#include "entities/entity_factory.h" // EntityFactory_Body3dParamsOf (an entity moving into a 3D world)
#include "world/world3d.h"         // World3d_AddBodyWithId

static void FreeEntitySurfaceVectors(Newtonoid2d *entity)
{
    if (!entity)
    {
        return;
    }

    // Entity surfaces are nested allocations, so release them before clearing the entity array.
    ClearLArray(&entity->surface.surface_vectors);
}

// Free every entity component, surface, and backing allocation of an entity array.
static void FreeWorldEntityArray(LArray *entities)
{
    if (!entities)
    {
        return;
    }

    for (int entity_index = 0; entity_index < entities->count; entity_index++)
    {
        Newtonoid2d *entity = (Newtonoid2d *)LArray_Get(entities, entity_index);
        if (entity)
        {
            EntityRegistry_ReleaseId(entity->id);
        }
        FreeEntitySurfaceVectors(entity);
    }

    ClearLArray(entities);
}

// Release entity-owned nested surface data and the entity array for a world.
void World2d_FreeBodies(World2d *world)
{
    if (!world)
    {
        return;
    }

    FreeEntitySurfaceVectors(&world->base.grid_space.object);
    FreeWorldEntityArray(&world->objects);
    EntityRegistry_ReleaseId(world->base.grid_space.object.id);
}

// Add an entity after validating its world position and initial spatial cell.
// Registration happens only after those checks so failed additions leave no
// entity or cell state behind.
// `require_present_cell` rejects a spawn point inside an ABSENT cell (a wall). Only the
// transfer rollback passes false, so a restore to the entity's original position can never
// be refused (and the entity lost) because that position has since become absent.
// `preserve_state` skips the quiet wake, so a scene restore keeps sleepers asleep.
static EntityId World2d_AddBodyChecked(World2d *world, Newtonoid2d *object, EntityId parent_id,
                                        bool require_present_cell, bool preserve_state)
{
    // Object placement is centre-based; grid occupancy still snaps that centre into a cell index.
    Vector2d local_coords = object->anchor_position;
    Space2d *space = &world->base.grid_space.space;
    int grid_cell_index = GetIndexFromCoords(space, local_coords);
    if (grid_cell_index < 0)
    {
        LOG_WARN("Desired spawn point (%0.2f,%0.2f) out of bounds. Cannot add entity to the world.\n", local_coords.x, local_coords.y);
        return INVALID_ENTITY_ID;
    }
    // Absent cells are walls, so nothing may be placed inside one.
    if (require_present_cell && !Cell_IsPresent(space, grid_cell_index))
    {
        LOG_WARN("Desired spawn point (%0.2f,%0.2f) is in an absent cell. Cannot add entity to the world.\n", local_coords.x, local_coords.y);
        return INVALID_ENTITY_ID;
    }

    // Only eligible physical objects are collision-enabled and need room in
    // their initial cell; effects and dead entities remain outside the map.
    int cell_index = -1;
    if (EntityIsEligbleForSpatialMap(object))
    {
        cell_index = grid_cell_index;
        // PrepareAdd reports what Add would return and reserves any pool space now, so the Add after
        // registration cannot fail and a rejected spawn leaves nothing half-registered.
        OccupancyAddResult prepared = CellOccupancy_PrepareAdd(&world->cell_occupancy, cell_index);
        if (prepared == CELL_OCC_FULL)
        {
            LOG_WARN("Cell %d full. ID %d not tracked spatially.\n", cell_index, object->id);
            return INVALID_ENTITY_ID;
        }
        if (prepared != CELL_OCC_OK)
        {
            if (prepared == CELL_OCC_ALLOC_FAILED)
                CellOccupancy_TakeAllocFailureReport(&world->cell_occupancy); // Reported here, once.
            LOG_ERROR("Cell %d cannot accept ID %d (occupancy store %s). Cannot add entity to the world.\n",
                      cell_index, object->id, prepared == CELL_OCC_ALLOC_FAILED ? "allocation failed" : "range mismatch");
            return INVALID_ENTITY_ID;
        }
    }

    object->parent_id = parent_id;

    // Static sleepers: an entity entering a world (spawn, prefab copy, portal transfer, rollback) starts awake,
    // so it is detected against the sleeping pile. Quiet: nothing rests on a new body, so no wave is needed.
    // This runs BEFORE World2d_RegisterBody copies *object, so the stored copy carries the cleared flag.
    if (!preserve_state)
    {
        Newtonoid_WakeQuiet(object);
    }

    EntityId assigned_id = World2d_RegisterBody(world, object);
    if (assigned_id == INVALID_ENTITY_ID)
    {
        return INVALID_ENTITY_ID;
    }

    if (cell_index >= 0)
    {
        // Guaranteed to succeed: PrepareAdd already validated the cell and reserved space.
        CellOccupancy_Add(&world->cell_occupancy, cell_index, object->id);
    }

    LOG_INFO("CREATED OBJECT (ID %d): Cell %d : Centre(%.1f, %.1f)\n", object->id, cell_index, local_coords.x, local_coords.y);
    return assigned_id;
}

// Public entry point: add an entity, rejecting spawn points in absent cells.
EntityId World2d_AddBody(World2d *world, Newtonoid2d *object, EntityId parent_id)
{
    return World2d_AddBodyChecked(world, object, parent_id, true, false);
}

// Scene-restore entry point: registers the entity exactly as given. No quiet wake (a saved sleeper stays
// asleep) and no absent-cell refusal (the saved state is restored as it was).
EntityId World2d_AddBodyRestore(World2d *world, Newtonoid2d *object, EntityId parent_id)
{
    return World2d_AddBodyChecked(world, object, parent_id, false, true);
}

static void EnqueueWorldCommand(LArray *scheduled_events, WorldCmdType type, EntityId object_id, int payload_value,
                                int initial_frame_delay, int interval_frames, int run_limit)
{
    if (!scheduled_events)
    {
        return;
    }

    WorldCommand cmd = {
        .type = type,
        .target_id = object_id,
        .payload_value = payload_value,
        .interval_frames = interval_frames <= 0 ? 1 : interval_frames,
        .run_limit = run_limit,
        .frame_count = 0,
        .initial_frame_delay = initial_frame_delay,
        .active = true};
    LArray_Push(scheduled_events, &cmd);
}

void World2d_SetBodyFlag(World2d *world, EntityId object_id, int flag_to_update)
{
    Newtonoid2d *object = World2d_GetBody(world, object_id);
    if (!object)
        return;

    object->status_flags = (object->status_flags | flag_to_update);
}

void World2d_ClearBodyFlag(World2d *world, EntityId object_id, int flag_to_update)
{
    Newtonoid2d *object = World2d_GetBody(world, object_id);
    if (!object)
        return;

    int inverse_flag = ~flag_to_update;
    object->status_flags = object->status_flags & inverse_flag;
}

EntityId World2d_RegisterBody(World2d *world, Newtonoid2d *entity)
{
    if (!world)
    {
        return INVALID_ENTITY_ID;
    }

    LArray *world_objects = &world->objects;

    bool allocated_id = false;
    if (entity->id > 0)
    {
        // Transfers preserve active IDs, but a live location cannot be registered twice.
        if (!EntityRegistry_IsIdActive(entity->id) || EntityRegistry_GetEntity(entity->id))
        {
            LOG_WARN("Cannot register duplicate entity ID %d in world.\n", entity->id);
            return INVALID_ENTITY_ID;
        }
    }
    else
    {
        entity->id = EntityRegistry_AllocateId();
        allocated_id = entity->id != INVALID_ENTITY_ID;
    }

    if (entity->id == INVALID_ENTITY_ID)
    {
        return INVALID_ENTITY_ID;
    }
    if (!LArray_Push(world_objects, entity))
    {
        if (allocated_id)
        {
            EntityRegistry_ReleaseId(entity->id);
        }
        return INVALID_ENTITY_ID;
    }

    int assigned_index = world_objects->count - 1;
    if (!EntityRegistry_SetLocation(entity->id, world->base.grid_space.object.id, assigned_index))
    {
        LArray_SwapPopAt(world_objects, assigned_index);
        if (allocated_id)
        {
            EntityRegistry_ReleaseId(entity->id);
        }
        return INVALID_ENTITY_ID;
    }

    LOG_INFO("Registered entity %d at index %d in world %d", entity->id, assigned_index, world->base.grid_space.object.id);
    return entity->id;
}

static bool RemoveRegisteredEntity(World2d *world, EntityId entity_id, bool release_id)
{
    EntityId registered_world_id = INVALID_ENTITY_ID;
    int deleted_idx = -1;
    if (!world || !EntityRegistry_GetLocation(entity_id, &registered_world_id, &deleted_idx) ||
        registered_world_id != world->base.grid_space.object.id)
    {
        return false;
    }

    LArray *world_objects = &world->objects;
    if (deleted_idx < 0 || deleted_idx >= world_objects->count)
    {
        EntityRegistry_ClearLocation(entity_id);
        return false;
    }

    Newtonoid2d *entity_to_remove = (Newtonoid2d *)LArray_Get(world_objects, deleted_idx);
    // Static sleepers: tell the contact persistence set this body is gone, so the sleepers that rested on it
    // wake this frame instead of waiting out the grace period. Effects (collision markers) never get records.
    if (!(entity_to_remove->roles & ENTITY_ROLE_EFFECT))
        ContactPersist_NoteGone(&world->contact_persist, entity_id);
    if (release_id)
    {
        FreeEntitySurfaceVectors(entity_to_remove);
    }

    int last_idx = world_objects->count - 1;
    if (deleted_idx != last_idx)
    {
        // LArray removal uses swap-pop, so the moved last entity needs a new registry index.
        Newtonoid2d *last_entity = (Newtonoid2d *)LArray_Get(world_objects, last_idx);
        if (last_entity)
        {
            EntityRegistry_SetLocation(last_entity->id, world->base.grid_space.object.id, deleted_idx);
        }
        else
        {
            LOG_WARN("World2d_DeregisterBody: last entity lookup failed (last_idx=%zu, count=%d).\n", last_idx, world_objects->count);
        }
    }

    LArray_SwapPopAt(world_objects, deleted_idx);
    EntityRegistry_ClearLocation(entity_id);
    if (release_id)
    {
        EntityRegistry_ReleaseId(entity_id);
    }
    return true;
}

// Move the 2D entity object_id of source_world into the 3D world destination_world as a 3D body standing at the
// world-local floor point destination_coords (EntityFactory_Body3dParamsOf): it keeps its id and components; its 2D
// state is gone. Returns the id, or INVALID_ENTITY_ID (the entity left where it was) when refused. The 3D branch of
// World_MoveBody, which has already checked the bounds and walls.
static EntityId World_MoveBodyIntoWorld3d(World2d *source_world, World3d *destination_world, EntityId object_id,
                                      Vector2d destination_coords)
{
    const Newtonoid2d *entity = (const Newtonoid2d *)World2d_GetBody(source_world, object_id);
    Body3dParams params;
    Body3d body;
    // The body it becomes (standing at the drop point), made before anything changes, so a refusal leaves the entity
    // where it was.
    if (!entity || !EntityFactory_Body3dParamsOf(entity, destination_coords, &params) ||
        !Body3d_MakeInPlace(&params, &body)) // In place: the solid stands where its params put it
    {
        LOG_WARN("Cannot move entity %d into a 3D world: it has no usable outline.\n", object_id);
        return INVALID_ENTITY_ID;
    }
    // Detach the 2D entity, keeping its id and components (release_id false), then give the id to the body. The
    // outline is the entity's own heap data and is no longer needed.
    Newtonoid2d detached = *entity;
    if (!RemoveRegisteredEntity(source_world, object_id, false))
    {
        return INVALID_ENTITY_ID;
    }
    if (World3d_AddBodyWithId(destination_world, &body, object_id) == INVALID_ENTITY_ID)
    {
        // Put it back as it was (no presence check: its cell may have become absent meanwhile).
        if (World2d_AddBodyChecked(source_world, &detached, detached.parent_id, false, false) == INVALID_ENTITY_ID)
        {
            LOG_ERROR("Failed to restore entity %d after a refused move into a 3D world.\n", object_id);
        }
        return INVALID_ENTITY_ID;
    }
    FreeEntitySurfaceVectors(&detached);
    RefreshWorldSpatialMap(source_world);
    LOG_INFO("Moved entity %d into 3D world %d as a body.\n", object_id, destination_world->base.grid_space.object.id);
    return object_id;
}

// Re-apply the entity-level effects (flags, sensor rules) of every component the id already has to `entity`, as
// attaching them did: a 3D body that becomes an entity keeps its components, but its new Newtonoid2d starts plain.
static void ReapplyComponentLifecycles(Newtonoid2d *entity)
{
    for (int type = ENTITY_COMPONENT_NONE + 1; type <= ENTITY_COMPONENT_MAX; type++)
    {
        void *component = EntityRegistry_GetComponent(entity->id, (EntityComponentType)type);
        if (component)
        {
            EntityLifecycle_ApplyAttachedComponent(entity, (EntityComponentType)type, component);
        }
    }
}

// Move the 3D body object_id of the 3D world source_world to the world-local point destination_coords of
// destination_world, keeping its id and components. Into a 3D world it stays a body (at its height, its motion kept;
// moved in place when it is the same world, as a portal does); into a 2D world it becomes the entity
// EntityFactory_EntityOfBody3d maps it to (given an extrusion of the solid it was when the id has none). Returns the
// id, or INVALID_ENTITY_ID (the body left where it was) when refused. The 3D-source branch of World_MoveBody,
// which has already checked the destination's bounds and walls.
static EntityId MoveBodyOutOfWorld3d(World3d *source_world, World *destination, EntityId object_id,
                                     EntityId destination_parent_id, Vector2d destination_coords)
{
    World3d *body_world = NULL;
    Body3d *body = World3d_GetBody(object_id, &body_world);
    if (!body || body_world != source_world)
    {
        LOG_WARN("Cannot move missing 3D body %d between worlds.\n", object_id);
        return INVALID_ENTITY_ID;
    }

    World3d *destination_world = World_As3d(destination);
    if (destination_world)
    {
        if (destination_world == source_world)
        {
            body->position.x = destination_coords.x;
            body->position.y = destination_coords.y;
            Body3d_Wake(body);
            return object_id;
        }
        Body3d moved;
        if (!World3d_DetachBody(object_id, &moved))
        {
            return INVALID_ENTITY_ID;
        }
        Body3d original = moved;
        moved.position.x = destination_coords.x;
        moved.position.y = destination_coords.y;
        Body3d_Wake(&moved);
        if (World3d_AddBodyWithId(destination_world, &moved, object_id) == INVALID_ENTITY_ID)
        {
            if (World3d_AddBodyWithId(source_world, &original, object_id) == INVALID_ENTITY_ID)
            {
                LOG_ERROR("Failed to restore 3D body %d after a refused move.\n", object_id);
            }
            return INVALID_ENTITY_ID;
        }
        return object_id;
    }

    // Into a 2D world: the entity is made (from the body, while its pointer is valid) before anything changes, so a
    // refusal leaves the body where it was.
    ExtrusionComponentParams extrusion_params;
    Newtonoid2d *entity = EntityFactory_EntityOfBody3d(body, destination_coords, &extrusion_params);
    if (!entity)
    {
        LOG_WARN("Cannot move 3D body %d into a 2D world: it has no usable outline.\n", object_id);
        return INVALID_ENTITY_ID;
    }
    Body3d detached;
    if (!World3d_DetachBody(object_id, &detached))
    {
        FreeEntitySurfaceVectors(entity);
        Deallocate((void **)&entity, sizeof(Newtonoid2d));
        return INVALID_ENTITY_ID;
    }
    World2d *destination_world_2d = World_As2d(destination);
    if (!destination_world_2d || World2d_AddBody(destination_world_2d, entity, destination_parent_id) == INVALID_ENTITY_ID)
    {
        if (World3d_AddBodyWithId(source_world, &detached, object_id) == INVALID_ENTITY_ID)
        {
            LOG_ERROR("Failed to restore 3D body %d after a refused move into a 2D world.\n", object_id);
        }
        FreeEntitySurfaceVectors(entity);
        Deallocate((void **)&entity, sizeof(Newtonoid2d));
        return INVALID_ENTITY_ID;
    }
    // The world's objects array now owns the outline; only the temporary struct is freed (as EntityFactory_Spawn).
    Deallocate((void **)&entity, sizeof(Newtonoid2d));

    // Its extrusion is the solid it was: as a body its height and roundness were edited as its Size on the PHYS tab, so an
    // extrusion its id kept from before takes the body's height (and SPHERE exactly when it was a ball; a taper's or a
    // dome's other settings are kept), and an id without one is given one.
    ExtrusionComponent *kept = EntityRegistry_GetExtrusion(object_id);
    ExtrusionComponent extrusion;
    if (kept)
    {
        kept->height = extrusion_params.height;
        const bool ball = extrusion_params.profile == EXTRUSION_PROFILE_SPHERE;
        if (ball || kept->profile == EXTRUSION_PROFILE_SPHERE)
        {
            kept->profile = (uint8_t)extrusion_params.profile;
        }
    }
    else if (ExtrusionComponent_Initialise(&extrusion, &extrusion_params))
    {
        EntityRegistry_AttachExtrusion(object_id, &extrusion);
    }
    Newtonoid2d *placed = World2d_GetBody(destination_world_2d, object_id);
    if (placed)
    {
        ReapplyComponentLifecycles(placed);
    }
    RefreshWorldSpatialMap(destination_world_2d);
    LOG_INFO("Moved 3D body %d into world %d as an entity.\n", object_id, destination->grid_space.object.id);
    return object_id;
}

// How many objects a world holds: a 2D world's entities or a 3D world's bodies (a 3D world holds no 2D entities, only bodies).
int World_BodyCount(const World *world)
{
    if (!world)
    {
        return 0;
    }
    const World3d *world3d = World_AsConst3d(world);
    if (world3d)
    {
        return World3d_BodyCount(world3d);
    }
    return (int)((const World2d *)world)->objects.count;
}

// The 2D-to-2D half of World_MoveBody: the entity leaves source_world for destination_world (the same world, for a portal),
// bounds and walls already checked.
static EntityId MoveBodyBetween2dWorlds(World2d *source_world, World2d *destination_world, EntityId object_id,
                                        EntityId destination_parent_id, Vector2d destination_coords)
{
    Newtonoid2d *source_entity = World2d_GetBody(source_world, object_id);
    if (!source_entity)
    {
        LOG_WARN("Cannot move missing entity %d between worlds.\n", object_id);
        return INVALID_ENTITY_ID;
    }

    if (source_world == destination_world)
    {
        // Same-world portal transfers keep the existing registry identity and
        // component, so only the entity location and spatial map need work.
        // A teleported body leaves its old neighbours: release whatever rested on it (loud wake) and note it gone.
        Newtonoid_Wake(source_entity);
        ContactPersist_NoteGone(&source_world->contact_persist, source_entity->id);
        source_entity->parent_id = destination_parent_id;
        source_entity->anchor_position = destination_coords;
        Vector2d world_vertices[MAX_SHAPE_VERTICES] = {0};
        Newtonoid_UpdateBounds(source_entity, world_vertices);
        RefreshWorldSpatialMap(source_world);
        return source_entity->id;
    }

    EntityId original_parent_id = source_entity->parent_id;
    Vector2d original_coords_center = source_entity->anchor_position;
    Vector2d original_coords_origin = source_entity->bounds_origin;
    Newtonoid2d moved_entity = *source_entity;
    moved_entity.anchor_position = destination_coords;
    moved_entity.bounds_origin = (Vector2d){
        destination_coords.x - (moved_entity.bounds_size.x * 0.5f),
        destination_coords.y - (moved_entity.bounds_size.y * 0.5f)};
    if (!RemoveRegisteredEntity(source_world, object_id, false))
    {
        return INVALID_ENTITY_ID;
    }

    EntityId destination_id = World2d_AddBody(destination_world, &moved_entity, destination_parent_id);
    if (destination_id == INVALID_ENTITY_ID)
    {
        // The source was detached first to prevent both worlds from owning the same entity.
        moved_entity.parent_id = original_parent_id;
        moved_entity.anchor_position = original_coords_center;
        moved_entity.bounds_origin = original_coords_origin;
        // Restore without the presence check: the original position may sit in a cell that
        // has since become absent, and refusing here would drop the entity.
        if (World2d_AddBodyChecked(source_world, &moved_entity, original_parent_id, false, false) == INVALID_ENTITY_ID)
        {
            LOG_ERROR("Failed to restore entity %d after a rejected world transfer.\n", object_id);
        }
        return INVALID_ENTITY_ID;
    }

    RefreshWorldSpatialMap(source_world);
    RefreshWorldSpatialMap(destination_world);
    LOG_INFO("Moved entity %d from world %p to world %p as entity %d.\n",
             object_id, (void *)source_world, (void *)destination_world, destination_id);
    return destination_id;
}

// Move an entity or a 3D body between worlds of either kind (see world.h). It checks the destination's bounds and walls
// first, then hands over to the half that knows the two kinds.
EntityId World_MoveBody(World *source_world, World *destination_world, EntityId object_id,
                        EntityId destination_parent_id, Vector2d destination_coords)
{
    if (!source_world || !destination_world)
    {
        return INVALID_ENTITY_ID;
    }

    if (GetIndexFromCoords(&destination_world->grid_space.space, destination_coords) < 0)
    {
        LOG_WARN("Cannot move entity %d: position (%0.2f,%0.2f) is outside the destination world's internal bounds.\n",
                 object_id, destination_coords.x, destination_coords.y);
        return INVALID_ENTITY_ID;
    }

    // Absent cells are walls: reject BEFORE the source is detached so a refused move
    // cannot lose the entity. This also covers the same-world portal branch below.
    if (!Space_IsPointInPresentCell(&destination_world->grid_space.space, destination_coords))
    {
        LOG_WARN("Cannot move entity %d: position (%0.2f,%0.2f) is in an absent cell of the destination world.\n",
                 object_id, destination_coords.x, destination_coords.y);
        return INVALID_ENTITY_ID;
    }

    // Across kinds, after the same bounds and wall checks as a 2D move: a 3D body moves out (MoveBodyOutOfWorld3d), and
    // an entity moving into a 3D world becomes a body there.
    World3d *source_3d = World_As3d(source_world);
    if (source_3d)
    {
        return MoveBodyOutOfWorld3d(source_3d, destination_world, object_id, destination_parent_id, destination_coords);
    }
    World3d *destination_3d = World_As3d(destination_world);
    if (destination_3d)
    {
        return World_MoveBodyIntoWorld3d((World2d *)source_world, destination_3d, object_id, destination_coords);
    }
    return MoveBodyBetween2dWorlds((World2d *)source_world, (World2d *)destination_world, object_id,
                                   destination_parent_id, destination_coords);
}

void World2d_DeregisterBody(World2d *world, EntityId entity_id)
{
    if (RemoveRegisteredEntity(world, entity_id, true))
    {
        RefreshWorldSpatialMap(world);
        LOG_INFO("Entity %d safely deregistered.\n", entity_id);
    }
}

void World2d_StickBody(World2d *world, Newtonoid2d *child, Newtonoid2d *parent)
{
    if (!child || !parent)
        return;

    child->parent_id = parent->id;
    child->parent_offset.x = child->anchor_position.x - parent->anchor_position.x;
    child->parent_offset.y = child->anchor_position.y - parent->anchor_position.y;
    child->velocity.x = 0;
    child->velocity.y = 0;
}

// The 2D body `entity_id` of `world`, or NULL when the id is invalid or the body belongs to another world.
Newtonoid2d *World2d_GetBody(World2d *world, EntityId entity_id)
{
    if (!world || entity_id == INVALID_ENTITY_ID)
    {
        return NULL;
    }

    if (EntityRegistry_GetEntityWorldId(entity_id) != world->base.grid_space.object.id)
    {
        return NULL;
    }

    return EntityRegistry_GetEntity(entity_id);
}

void ScheduleEntityFlagSet(LArray *scheduled_events, EntityId object_id, int flag_to_set, int initial_frame_delay, int interval_frames, int run_limit)
{
    EnqueueWorldCommand(scheduled_events,
                        CMD_SET_OBJECT_FLAG,
                        object_id,
                        flag_to_set,
                        initial_frame_delay,
                        interval_frames,
                        run_limit);
}

void ScheduleEntityFlagClear(LArray *scheduled_events, EntityId object_id, int flag_to_set, int initial_frame_delay, int interval_frames, int run_limit)
{
    EnqueueWorldCommand(scheduled_events,
                        CMD_CLEAR_OBJECT_FLAG,
                        object_id,
                        flag_to_set,
                        initial_frame_delay,
                        interval_frames,
                        run_limit);
}

void ScheduleEntityDeletion(LArray *scheduled_events, EntityId object_id, int flag_to_set, int initial_frame_delay, int interval_frames, int run_limit)
{
    EnqueueWorldCommand(scheduled_events,
                        CMD_DELETE_OBJECT,
                        object_id,
                        flag_to_set,
                        initial_frame_delay,
                        interval_frames,
                        run_limit);
}

void RunScheduledWorldCmds(LArray *scheduled_cmds, World2d *world)
{
    WorldCommand *cmds = (WorldCommand *)scheduled_cmds->items;
    size_t i = 0;

    while (i < scheduled_cmds->count)
    {
        if (cmds[i].initial_frame_delay > 0)
        {
            cmds[i].initial_frame_delay--;
            i++;
            continue;
        }

        if (cmds[i].frame_count > 0)
        {
            cmds[i].frame_count--;
            i++;
            continue;
        }

        switch (cmds[i].type)
        {
        case CMD_SET_OBJECT_FLAG:
            World2d_SetBodyFlag(world, cmds[i].target_id, cmds[i].payload_value);
            break;
        case CMD_CLEAR_OBJECT_FLAG:
            World2d_ClearBodyFlag(world, cmds[i].target_id, cmds[i].payload_value);
            break;
        case CMD_DELETE_OBJECT:
            World2d_DeregisterBody(world, cmds[i].target_id);
            break;
        default:
            LOG_ERROR("Unknown command type %d\n", cmds[i].type);
            break;
        }

        cmds[i].run_count++;
        if (cmds[i].run_count >= cmds[i].run_limit)
        {
            size_t last_idx = scheduled_cmds->count - 1;
            if (i != last_idx)
            {
                cmds[i] = cmds[last_idx];
            }
            scheduled_cmds->count--;
        }
        else
        {
            cmds[i].frame_count = cmds[i].interval_frames;
            i++;
        }
    }
}
