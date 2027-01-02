/**********************************************************************************************
 *
 * WORLD GAMEPLAY SYSTEM
 *
 * Gameplay input, world selection, entity picking, and screen-level world helpers.
 * Simulation and entity storage remain in the world module under src/engine/world.
 *
 **********************************************************************************************/

#include "system/entities/fluid_system.h" // FluidSystem_UpdateWorld3d (containers' contents mass)
#include "entities/fluid_catalogue.h"      // DisposeFluidCatalogue
#include "entities/substance_catalogue.h"  // DisposeSubstanceCatalogue
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include "raylib.h"
#include "common/common.h"
#include "world/world.h"
#include "system/world_system.h" // Display settings of the world views, ProcessCommandQueue
#include "world/world2d_internal.h"
#include "world/universe.h"
#include "world/target_resolver.h" // Target_PickWorldAtPixel (the world under the pointer)
#include "physics/physics.h"
#include "system/command_system.h"
#include "system/debug_overlay_system.h"
#include "system/job_system.h"
#include "system/systems.h"
#include "system/ui_system.h"
#include "system/ui/toolbar_system.h"   // Toolbar_ApplyNudgeToEntity (post-restore tool action)
#include "system/universe_system.h"     // UniverseSystem_BlastAtPixel (the Blast tool on a selected entity)
#include "system/viewport_system.h"
#include "input/drag_interaction.h"
#include "combat/projectile.h"
#include "combat/launcher.h"
#include "entities/entity_registry.h"
#include "entities/entity_catalogue.h"
#include "resources/texture_registry.h"
#include "resources/mesh_registry.h" // MeshRegistry_Shutdown
#include "system/entities/mesh_animation_system.h" // MeshAnimationSystem_UpdateWorld3d
#include "world/tile_catalogue.h" // DisposeTileCatalogue (data-driven tile palette)
#include "entities/health.h"
#include "persistence/scene_io.h"
#include "system/scene_session.h" // SceneIO_Service, SceneIO_RequestSave (Ctrl+S)
#include "persistence/scene_fragment.h" // SceneFragment_CopyToClipboard (Ctrl+C)
#include "memory/cmemory.h"       // TryAllocateBytes (the copied selection's ids)
#include "editor/undo.h"          // Undo and redo (Ctrl+Z / Ctrl+Y), their service point and edit hooks
#include "system/player_system.h" // Play mode (Ctrl+P)
#include "editor/transform_gizmo.h"   // L: the transform tool's world / local axes
#include "world/world3d.h"        // 3D worlds: World3d_Update, 3D bodies
#include "physics/matter_grid.h"  // The matter grid store: its collection and shutdown
#include "world/matter_body2d.h"  // MatterBody2d_HoldsPoint (clicks fall through a 2D matter entity's holes)
#include "world/entity_gizmos.h"  // Gizmo_UpdateCollisionMarkers3d
#include "system/entities/damage_system.h" // DamageSystem_UpdateWorld3d (3D worlds' hits)
#include "system/entities/matter_system.h" // MatterSystem_ReadHits / UpdateWorld3d (impact damage to matter bodies)
#include "system/entities/launcher_system.h" // LauncherSystem_UpdateWorld3d
#include "system/entities/portal_system.h" // PortalSystem_UpdateWorld3d
#include "system/entities/projectile_system.h" // ProjectileSystem_UpdateWorld3d
#include "system/frame_profiler.h"

// TEMPORARY dev-only sanity check (OFF by default, MUST stay 0 in shipped commits).
// Mirrors the TARGET_RESOLVER_DEBUG_LOCALPOINT guard. When set to 1 it logs, for a
// click that resolved a grid cell, (a) the entity's registered cell indices rebuilt
// via CalcSnappedAABB_Vertices -> GetIndexFromCoords (the broad-phase registration
// span) and (b) the click's resolved cell index from the lookup, then asserts the
// click's cell is contained in the entity's registered set. Under a scaled basis
// (e.g. V=(0,0.5)) this FAILS before the unify fix and PASSES after, because both
// paths now agree on "one raw local unit = one cell". No debug logging ships when 0.
#define UNIFY_CELL_DEBUG 0

#if UNIFY_CELL_DEBUG
#include <assert.h> // assert() for the registration/lookup agreement invariant
#endif

// World-level defaults used by the gameplay screen and debug spawning controls.
bool world_grid_debug_labels_enabled = false;
// World grid display mode (a view/display setting, not a debug flag). The debug-overlay facade's
// DEBUG_WORLD_GRID case delegates to this owner. FULL matches the previous default of grid ON.
WorldGridMode world_grid_mode = WORLD_GRID_MODE_FULL;
// Universe-space grid-label visibility (view/display setting). Default OFF, as before. The
// debug-overlay facade's DEBUG_UNIVERSE_GRID_LABELS case delegates here.
bool universe_grid_labels_enabled = false;
float gravity = 10;
static ColourRgba polygonoid_line_colour = {194, 105, 83, 255};
static float polygonoid_radius_default = 1.0f;
static float polygonoid_mass_default = 1.0f;
static Vector2d polygonoid_velocity_default = {1.0f, 1.0f};
static Vector2d polygonoid_acceleration_default = {0.0f, 0.0f};

typedef struct
{
    Body2d *entity;
    Vector2d velocity;
    Vector2d acceleration;
    Vector2d momentum;
    Vector2d base_anchor;   // Entity's anchor captured at drag start (multi-move base).
    EntityRoleFlags collision_role_mask;
    bool has_snapshot;
} EntityDragMotionSnapshot;

// Drag-motion snapshots for every entity touched by the active drag. A single-entity drag stores
// one entry; a multi-move stores one per in-world ENTITY member of the SelectionSet. Allocated
// lazily on first use and reused thereafter (count reset, capacity retained) so no per-frame
// allocation occurs during a drag.
static LArray g_drag_motion_snapshots = {0};

// True while a multi-move drag is armed (an already-selected entity with more than one in-world
// ENTITY member was dragged without a modifier). Pinned at drag start, cleared on release and on
// any single-select capture, so the per-frame dispatch decision matches drag-start membership.
static bool g_multi_move_active = false;

// Ensure the snapshot store is allocated and empty, ready to receive this drag's entries.
static void DragMotion_Reset(void)
{
    if (!g_drag_motion_snapshots.items)
    {
        // Lazy one-time allocation; 4 is a sensible starting capacity for a small selection.
        g_drag_motion_snapshots = MakeLArray(4, sizeof(EntityDragMotionSnapshot));
    }
    g_drag_motion_snapshots.count = 0;
}

// Drop all in-flight drag state WITHOUT restoring it: clears the snapshot store (capacity kept), the multi-move
// arming and the game drag capture. Used by the scene loader, where the snapshotted entities are about to be
// destroyed. It must never call RestoreDraggedEntitiesMotion, which wakes bodies through stale pointers.
void WorldSystem_ResetTransientState(void)
{
    g_drag_motion_snapshots.count = 0; // Safe on an unallocated store (count is already 0).
    g_multi_move_active = false;
    DragInteraction_ResetContext(DRAG_CONTEXT_GAME);
}

void WorldSystem_ForgetDragSnapshots(void)
{
    g_drag_motion_snapshots.count = 0; // Capacity kept; nothing restored (the entities they name are gone)
    g_multi_move_active = false;
}

// True while an entity drag is captured or any drag snapshot exists. A snapshot holds zeroed collision roles and
// a loud-woken body, so saving in that state would record a transient condition.
bool WorldSystem_IsDragActive(void)
{
    if (g_drag_motion_snapshots.count > 0)
    {
        return true;
    }
    const DragInteractionState *game_drag_ctx = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
    return game_drag_ctx && game_drag_ctx->has_capture;
}

// Record one entity's motion state into the snapshot store and pause its physics for the drag.
// Saves velocity/acceleration/momentum/collision_role_mask plus the entity's current anchor (the
// multi-move base), then zeroes the entity's collision role so it does not collide while dragged.
static void DragMotion_PushEntity(Body2d *entity)
{
    if (!entity)
    {
        return;
    }

    EntityDragMotionSnapshot snapshot = {0};
    snapshot.entity = entity;
    snapshot.velocity = entity->velocity;
    snapshot.acceleration = entity->acceleration;
    snapshot.momentum = entity->momentum;
    snapshot.base_anchor = entity->anchor_position;
    snapshot.collision_role_mask = entity->collision_role_mask;
    snapshot.has_snapshot = true;

    entity->collision_role_mask = ENTITY_ROLE_NONE;
    // Static sleepers: a held body stops colliding, so sleepers resting on it must fall (loud wake: the
    // WOKEN flag lets the wake reach what rests on them). Its pairs also stop being carried and expire.
    Body2d_Wake(entity);
    LArray_Push(&g_drag_motion_snapshots, &snapshot);
}

// Forward declarations keep the input router independent of helper ordering.
void CreateAddBody2d(int vertice_count, float radius, ShapeBuildType build_type,
                        float mass, ColourRgba colour, Vector2d anchor_position,
                        Vector2d velocity, Vector2d acceleration);
void TogglePause(World *world);

// Save motion state for a single dragged entity so manual positioning does not permanently erase
// the simulation state that existed before the drag. Clears the store first, so a single-entity
// drag holds exactly one snapshot (the captured entity). Passing NULL simply empties the store.
static void SnapshotDraggedEntityMotion(Body2d *entity)
{
    DragMotion_Reset();
    if (!entity)
    {
        return;
    }

    DragMotion_PushEntity(entity);
}

// Restore the saved simulation state for every entity recorded in the snapshot store when a drag
// ends. Each member's velocity/acceleration/momentum/collision_role_mask is restored from its
// stored snapshot, then the store is emptied. Safe to call with an empty store.
static void RestoreDraggedEntitiesMotion(void)
{
    EntityDragMotionSnapshot *snapshot = NULL;
    LArray_ForEach(&g_drag_motion_snapshots, EntityDragMotionSnapshot *, snapshot)
    {
        Body2d *entity = snapshot->entity;
        if (!entity || !snapshot->has_snapshot)
        {
            continue;
        }

        entity->velocity = snapshot->velocity;
        entity->acceleration = snapshot->acceleration;
        entity->momentum = snapshot->momentum;
        entity->collision_role_mask = snapshot->collision_role_mask;
        // A body that fell asleep while held must be awake when its mask returns, or it would be released
        // into a sleeping pile without ever being detected against it. Quiet: it is new to the pile.
        Body2d_WakeQuiet(entity);
    }

    g_drag_motion_snapshots.count = 0;
}

// Snapshot every in-world ENTITY member of the SelectionSet for a multi-move drag. The store is
// cleared first, then each ENTITY member is resolved live via Universe_GetBody2d; a member is
// skipped when it is stale (resolves to NULL) or lives in a different world than the dragged entity
// (cross-world multi-move is out of scope). Every snapshot entry records the member's base anchor
// and pauses its physics, mirroring the single-entity SnapshotDraggedEntityMotion for each member.
static void SnapshotSelectionMotion(EntityId source_world_id)
{
    DragMotion_Reset();

    TargetRef *member = NULL;
    LArray_ForEach(&G_UIState.selection_set, TargetRef *, member)
    {
        // ENTITIES ONLY: WORLD/CELL/NONE members never move on an entity drag.
        if (member->kind != TARGET_KIND_ENTITY)
        {
            continue;
        }

        EntityId member_world_id = INVALID_ENTITY_ID;
        Body2d *entity = Universe_GetBody2d(&G_Universe, member->as.entity,
                                                     &member_world_id);

        // Skip stale ids and out-of-world members (intra-world scope only).
        if (!entity || member_world_id != source_world_id)
        {
            continue;
        }

        DragMotion_PushEntity(entity);
    }
}

// Append diagnostic text without writing beyond the caller's fixed buffer.
static void AppendLogLine(char *buffer, size_t buffer_size, int *offset,
                          const char *fmt, ...)
{
    if (!buffer || !offset || !fmt)
    {
        return;
    }

    if (*offset < 0 || (size_t)*offset >= buffer_size)
    {
        return;
    }

    va_list args;
    va_start(args, fmt);
    int written = vsnprintf(buffer + *offset, buffer_size - (size_t)*offset, fmt, args);
    va_end(args);

    if (written > 0)
    {
        *offset += written;
    }
}

// Convert a screen pixel into the supplied world's local coordinates.
Vector2d ResolvePixelToWorldFrame(const World *active_world, Vector2d pixel_coords)
{
    if (!active_world)
    {
        return ZERO_VECTOR_2D;
    }

    // A raised 3D world is read on its own floor plane (the screen ray meets it where it is drawn); a world on the
    // ground, a flat or 2D view, or a failed ray keeps the ground-plane inverse.
    const float floor_z = ResolveWorldFloorHeight(active_world, &G_Universe.camera);
    Vector2d root_point;
    if (floor_z != 0.0f && Camera_PixelToPlanePoint(&G_Universe.camera, pixel_coords,
                                                    game_viewport.tunnel.dest_to_source_mtx, floor_z, &root_point))
    {
        return TransformCoordinates(active_world->tunnel.dest_to_source_mtx, root_point);
    }
    return TransformCoordinates(ResolvePixelToWorldMatrix(active_world, &G_Universe.camera), pixel_coords);
}
// The root point under a pixel on the world's own floor plane (see world_internal.h).
Vector2d ResolvePixelToRootOnWorldPlane(const World *world, Vector2d pixel_coords)
{
    const float floor_z = ResolveWorldFloorHeight(world, &G_Universe.camera);
    Vector2d root_point;
    if (floor_z != 0.0f && Camera_PixelToPlanePoint(&G_Universe.camera, pixel_coords,
                                                    game_viewport.tunnel.dest_to_source_mtx, floor_z, &root_point))
    {
        return root_point;
    }
    return ResolvePixelToWorldFrame(&G_Universe.root_world.base, pixel_coords);
}

// Resolve a local point to its containing grid cell before inspecting entities.
static bool TryGetClickedSpaceCell(Space2d *space, Vector2d click_local_coords, int *out_cell_index, Cell **out_cell)
{
    if (!space || !out_cell_index || !out_cell)
    {
        return false;
    }

    int cell_index = GetIndexFromCoords(space, click_local_coords);
    if (cell_index < 0)
    {
        return false;
    }

    Cell *cells = space->cells.items;
    if (!cells)
    {
        return false;
    }

    *out_cell_index = cell_index;
    *out_cell = &cells[cell_index];
    return true;
}

// Select the nearest entity whose polygon contains the click point. The cell is
// only a broad-phase candidate list; the polygon test provides the confirmation.
// `occupants` is the cell's list from the occupancy store; it is copied locally first (snapshot rule:
// World2d_GetBody and logging run below, and no store pointer is held across calls).
static Body2d *FindClosestBodyInCell(World2d *world, OccupancyList occupants, Vector2d click_local_coords, Vector2d max_distance, char *log,
                                            size_t log_size, int *log_offset)
{
    if (!occupants.ids || occupants.count < 1)
    {
        return NULL;
    }

    EntityId ids[MAX_CELL_OCCUPANCY];
    int occupant_count = occupants.count < MAX_CELL_OCCUPANCY ? occupants.count : MAX_CELL_OCCUPANCY;
    for (int k = 0; k < occupant_count; k++)
        ids[k] = occupants.ids[k];

    float shortest_dist_squared = VectorDistanceSquared_2d(ZERO_VECTOR_2D, max_distance);
    Body2d *closest = NULL;

    for (int i = 0; i < occupant_count; i++)
    {
        int cell_id = ids[i];
        if (cell_id == 0)
        {
            continue;
        }

        if (cell_id < 0)
        {
            LOG_ERROR("Object Id stored in Cell is < 0 (%d)\n", cell_id);
            continue;
        }

        Body2d *obj = World2d_GetBody(world, cell_id);
        if (!obj)
        {
            continue;
        }

        // Entities cleared of SELECTABLE do not take clicks: skip them so the click falls through to whatever
        // lies behind (another entity, the cell or the world).
        if (!(obj->status_flags & ENTITY_STATUS_FLAG_SELECTABLE))
        {
            continue;
        }

        EntityId obj_id = obj->id;
        if (obj_id != cell_id)
        {
            LOG_ERROR("Object Id stored in Cell doesn't match the Id in the object OR the array index-object Id no longer match. ID in CELL = %d. ID in ENTITY = %d.\n", cell_id, obj_id);
            continue;
        }

        Surface2d surface = obj->surface;
        Vector2d vertice_offset = obj->anchor_position;
        bool click_in_object = IsPointInPolygon(click_local_coords,
                                                (Vector2d *)surface.surface_vectors.items,
                                                vertice_offset,
                                                surface.surface_vectors.count) &&
                               MatterBody2d_HoldsPoint(obj, click_local_coords); // A matter hole takes no click

        float click_to_obj_dist_squared = VectorDistanceSquared_2d(click_local_coords, obj->anchor_position);
        if (click_to_obj_dist_squared < shortest_dist_squared && click_in_object)
        {
            shortest_dist_squared = click_to_obj_dist_squared;
            closest = obj;
        }

        AppendLogLine(log, log_size, log_offset, "[#%d ID:%d POS:%.1f,%.1f] ", i + 1, obj_id, obj->anchor_position.x, obj->anchor_position.y);
    }

    return closest;
}

// Resolve a click to the closest entity in the click's world-local grid cell.
Body2d *World_PickBody(World *active_world, Vector2d click_local_coords,
                                    Cell **out_cell, int *out_cell_index,
                                    char *log, size_t log_size, int *log_offset)
{
    if (!active_world)
    {
        return NULL;
    }

    Cell *cell_ptr = NULL;
    int cell_index = -1;
    if (!TryGetClickedSpaceCell(&active_world->grid_space.space, click_local_coords, &cell_index, &cell_ptr))
    {
        return NULL;
    }

    if (out_cell)
    {
        *out_cell = cell_ptr;
    }

    if (out_cell_index)
    {
        *out_cell_index = cell_index;
    }

    // Copy the cell's authored value; the entity list comes from the occupancy store (one lookup).
    Cell cell = *cell_ptr;
    // Only a 2D world tracks entities by cell; a 3D world answers the cell alone (no entities).
    World2d *active_world_2d = World_As2d(active_world);
    OccupancyList occupants = active_world_2d ? CellOccupancy_Get(&active_world_2d->cell_occupancy, cell_index) : (OccupancyList){0};
    Vector2d cell_origin = Space_CellLocalOrigin(&active_world->grid_space.space, cell_index); // Derived: Cell no longer stores it.
    if (log && log_offset)
    {
        AppendLogLine(log, log_size, log_offset,
                      "CELL %d(%.0f,%.0f) Occ:%d Val:%.1f --> ENTITIES ",
                      cell_index, cell_origin.x, cell_origin.y,
                      occupants.count, cell.value);
    }

    Vector2d max_click_distance = {(float)active_world->grid_space.space.columns,
                                   (float)active_world->grid_space.space.rows};
    Body2d *picked = active_world_2d ? FindClosestBodyInCell(active_world_2d, occupants, click_local_coords,
                                                                max_click_distance, log, log_size, log_offset)
                                       : NULL;

#if UNIFY_CELL_DEBUG
    // TEMPORARY: prove the registration span and the click lookup now agree on the
    // canonical "one raw local unit = one cell" convention under a scaled basis.
    if (picked)
    {
        Space2d *dbg_space = &active_world->grid_space.space;

        // (a) Rebuild the picked entity's registered cell indices exactly as the
        // broad phase does: snapped AABB corners (absolute local units) -> tight box
        // -> walk the span and floor each cell coordinate via GetIndexFromCoords.
        Matrix2x2 dbg_box = Body2d_SnappedWorldExtent(picked);

        // (b) The click's resolved cell index from the lookup path.
        int dbg_click_cell = cell_index;

        bool click_cell_registered = false;
        float dbg_w = dbg_box.col2.x - dbg_box.col1.x;
        float dbg_h = dbg_box.col2.y - dbg_box.col1.y;
        LOG_INFO(
                 "[unify-cell] entity %d registered span x[%.1f..%.1f] y[%.1f..%.1f]; click cell=%d (basis u=(%.2f,%.2f) v=(%.2f,%.2f))",
                 picked->id, (double)dbg_box.col1.x, (double)dbg_box.col2.x,
                 (double)dbg_box.col1.y, (double)dbg_box.col2.y, dbg_click_cell,
                 (double)dbg_space->frame.basis.u.x, (double)dbg_space->frame.basis.u.y,
                 (double)dbg_space->frame.basis.v.x, (double)dbg_space->frame.basis.v.y);
        for (float yy = 0; yy < dbg_h; yy++)
        {
            for (float xx = 0; xx < dbg_w; xx++)
            {
                Vector2d dbg_cc = {dbg_box.col1.x + xx, dbg_box.col1.y + yy};
                int dbg_idx = GetIndexFromCoords(dbg_space, dbg_cc);
                LOG_INFO( "[unify-cell]   registered cell idx=%d", dbg_idx);
                if (dbg_idx == dbg_click_cell)
                {
                    click_cell_registered = true;
                }
            }
        }
        // The core invariant: the clicked cell must be one of the entity's
        // registered cells, so selection can find the entity ID in that cell.
        assert(click_cell_registered &&
               "UNIFY_CELL_DEBUG: click cell not in picked entity's registered cell set");
    }
#endif

    return picked;
}

// Initialise gameplay-wide world state and the command queue used by its UI.
void InitWorldSystem(void)
{
    UIState_SetSelection(NULL, NULL, -1);
    if (G_UIState.entity_create_params)
    {
        Deallocate((void **)&G_UIState.entity_create_params,
                   sizeof(*G_UIState.entity_create_params));
    }
    G_UIState.entity_create_params = AllocateBytes(sizeof(EntityCreateParams));
    if (G_UIState.entity_create_params)
    {
        // Seed sane physics defaults so any consumer (the popup create menu, a
        // programmatic spawn) produces a valid entity even before any create form
        // has been touched. The struct is otherwise zero-initialised, which would make
        // width/height 0 and fail Entity_ValidateDimensions. These are the defaults the popup create menu uses.
        Body2dParams *physics = &G_UIState.entity_create_params->physics;
        physics->width = 1.0f;
        physics->height = 1.0f;
        physics->mass = 1.0f;
        physics->restitution = 0.9f;
        physics->friction = 0.5f;
        physics->vertice_count = 4;
    }

    extern void InitCommandSystem(void);
    InitCommandSystem();
}

// Advance every running world, or advance each paused world once when a debug
// step was requested, then refresh selected-entity state after array changes.
static void UpdateWorldSimulation(bool step_requested)
{
    // Everything in here is the simulation's own work (and the drain of commands whose steps were taken when they were
    // queued), so nothing in here takes an undo step.
    Undo_Suspend();

    PROFILE_BEGIN(PROF_CMDS);
    ProcessCommandQueue();
    PROFILE_END(PROF_CMDS);

    // Scene save/load service point: after the command drain and before any world updates, so no world is
    // mid-update while the scene is read. Undo and redo restore the scene at the same point.
    SceneIO_Service();
    Undo_Service();
    // Every 3D world's volume follows its grid now that this frame's cell edits, loads and undos are done, so the frame's
    // drawing and picking see them even in a paused world (World3d_Update follows it too).
    for (int i = 0; i < G_Universe.world_count; i++)
    {
        World3d_SyncVolume(World_As3d(&G_Universe.worlds[i].base));
    }
    // Free the shared convex solids no body uses any more (edits and loads leave old ones behind), and the matter grids
    // no matter component holds. Only with the queue empty: a queued body's params would hold ids the collection
    // cannot see.
    if (CommandSystem_PendingCount() == 0)
    {
        World3d_CollectConvexSolids(&G_Universe);
        if (MatterGrid_WantsCollect())
        {
            MatterGrid_BeginCollect();
            EntityRegistry_MarkMatterGrids();
            // The removed matter of breaks waiting to be cut into debris (no component holds those grids).
            for (int i = 0; i < G_Universe.world_count; i++)
            {
                const World *each = &G_Universe.worlds[i].base;
                MatterDebris_MarkPending(MatterDebris_ForWorld((World *)each, false)); // A 3D world's store, or a 2D world's
                const World3d *each_3d = World_AsConst3d(each);
                if (each_3d)
                {
                    MatterGrid_Mark(each_3d->volume); // The world's volume (no component holds it either)
                }
            }
            MatterGrid_EndCollect();
        }
    }

    for (int world_index = 0; world_index < G_Universe.world_count; world_index++)
    {
        World *world = &G_Universe.worlds[world_index].base;
        World3d *world_3d = World_As3d(world);
        // Earlier frames' breaks get their debris and particles first, paused or not (a break leaves them for the next
        // frame, which would otherwise be whenever the world runs again).
        MatterSystem_FinishBreaks(world);
        // N5: a world is simulated only while it and every non-root ancestor are unpaused.
        bool paused = Universe_IsWorldPaused(&G_Universe, world);
        if (!paused || step_requested)
        {
            if (world_3d)
            {
                // The 3D engine runs fixed steps from the frame's time (it keeps what is left over); a debug step
                // of a paused world advances it by exactly one.
                float world_dt = paused ? WORLD3D_FIXED_STEP : frame_counter.delta_time;
                FluidSystem_UpdateWorld3d(world_3d, world_dt); // Containers' leaks, and their contents' mass, before the step
                PROFILE_BEGIN(PROF_PHYSICS3D);
                World3d_Update(world_3d, world_dt);
                PROFILE_END(PROF_PHYSICS3D);
                // The last step's contacts, and those that were warm started (a low share means contact churn).
                PROFILE_COUNT_ADD(PROFC_CONTACTS_3D, world_3d->contacts.count);
                PROFILE_COUNT_ADD(PROFC_WARM_HITS_3D, world_3d->warm_hits);
                Gizmo_UpdateCollisionMarkers3d(world_3d); // The collision markers' touches of this update (a toolbar toggle)
                MatterSystem_ReadHits(world_3d); // Matter bodies' impacts, read while the event indices are valid (before removals)
                PortalSystem_UpdateWorld3d(world_3d); // Before damage: its removals renumber the event indices
                DamageSystem_UpdateWorld3d(world_3d); // Its touches through the shared damage rules
                LauncherSystem_UpdateWorld3d(world_3d, world_dt);   // Launcher cooldowns of its bodies
                ProjectileSystem_UpdateWorld3d(world_3d, world_dt); // Its shots' lifetimes
                PROFILE_BEGIN(PROF_MATTER);
                MatterSystem_UpdateWorld3d(world_3d, world_dt);     // Matter bodies break by the stored impacts; debris moves on
                PROFILE_END(PROF_MATTER);
                MeshAnimationSystem_UpdateWorld3d(world_3d, world_dt); // Its bodies' playing mesh clips
                MeshAnimationSystem_PlaceWorld3d(world_3d);            // Their segment-following pieces at the new pose
                continue;
            }
            // Clamp the step so a slow frame cannot launch entities through one-cell walls.
            World2d *world_2d = World_As2d(world);
            const float step = fminf(frame_counter.delta_time, MAX_PHYSICS_DELTA_TIME);
            Gizmo_AgeCollisionMarkers(world->grid_space.object.id, 1); // One step older, before this update records new ones
            World2d_Update(world_2d, step);
            MatterSystem_UpdateWorld2d(world_2d, step); // Matter entities break by the hits read in the update; debris moves on
        }
        else if (world_3d)
        {
            // Paused: nothing moves on, but a clip chosen or a time typed in still moves the pieces that follow it.
            MeshAnimationSystem_PlaceWorld3d(world_3d);
        }
    }

    UIState_ValidateSelection();
    // Prune stale members from the central selection set once per frame (purges ids dropped by
    // deletes/moves that went through the existing single paths).
    UIState_ValidateSelectionSet();
    Undo_Resume();
}

// Advance the simulation one frame with no input: the same work UpdateWorldSystem does each frame, minus the debug
// step key (a modal dialog must not let Right Arrow step a paused world).
void WorldSystem_TickSimulation(void)
{
    UpdateWorldSimulation(false);
}

// Apply debug keyboard actions that directly manipulate the context world.
static void HandleWorldDebugHotkeys(World *active_world, Vector2d click_world_coords)
{
    if (!active_world)
    {
        return;
    }

    // Default debug spawn values used by the keyboard test controls.
    float radius = GetRandomFloat(0.1, polygonoid_radius_default * 0.8f);
    float mass = radius * polygonoid_mass_default;
    int vertice_count = 7;
    Vector2d velocity = {
        .x = GetRandomFloat(polygonoid_velocity_default.x * -8, polygonoid_velocity_default.x * 8),
        .y = GetRandomFloat(polygonoid_velocity_default.y * 8, polygonoid_velocity_default.y * -8)};
    Vector2d acceleration = polygonoid_acceleration_default;
    ColourRgba colour = polygonoid_line_colour;

    if (IsKeyPressed(KEY_SPACE))
    {
        TogglePause(active_world);
    }

    if (IsKeyPressed(KEY_ONE))
    {
        Undo_NoteEdit(); // A debug spawn is undoable like any other add
        CreateAddBody2d(vertice_count, radius, SHAPE_BUILD_IRREGULAR,
                           mass, colour, click_world_coords,
                           velocity, acceleration);
        World2d *active_world_2d = World_As2d(active_world); // A 3D world has no 2D step to run here
        if (active_world_2d)
        {
            World2d_Update(active_world_2d, frame_counter.delta_time);
        }
    }
}

// Upper bound on selected entities considered per F press. The selection set is a growable array
// with no fixed capacity, so the snapshot uses a fixed stack bound instead of a heap allocation.
#define FIRE_SNAPSHOT_MAX 256

// Fire every selected entity that holds a Launcher while F is down, when input routing has not already been
// claimed. F's pressed and held states go to each launcher, whose fire mode decides what they ask for (one shot per
// press, or repeating while held), as play mode's trigger does. Shooters fire in selection-set order, each in its own
// world (any world, not just the active one) and with its own aim, template, cooldown and recoil. Selected entities
// without a Launcher are skipped; the hint is logged on a press only when none of the selection has one.
//
// Friendly fire: the damage rules are unchanged, so a bolt from one co-firing shooter may hit
// another. A team/faction component is the intended future fix.
static InputRouteResult TryHandleFireProjectile(const InputFrame *input, InputRouteResult prior_result)
{
    // Kept gates: valid input, input not already claimed by another handler, and F down (a launcher's fire mode decides
    // whether the pull or the hold asks for a shot). The old active-world-only gate is gone: it filtered by world, which
    // firing no longer does.
    const LauncherTrigger trigger = {.pressed = IsKeyPressed(KEY_F), .held = IsKeyDown(KEY_F)};
    if (!input || prior_result != INPUT_ROUTE_IGNORED || !(trigger.pressed || trigger.held))
    {
        return prior_result;
    }

    // Snapshot the selected entity ids first. Firing spawns projectiles, which can reallocate
    // world->bodies (invalidating any Body2d*) and must never be added to the selection, so
    // nothing live is held across a Launcher_Fire call.
    EntityId shooter_ids[FIRE_SNAPSHOT_MAX];
    int shooter_count = 0;
    const int selected_count = SelectionSet_Count();
    for (int index = 0; index < selected_count; index++)
    {
        TargetRef ref;
        if (!SelectionSet_Get(index, &ref) || ref.kind != TARGET_KIND_ENTITY)
        {
            continue;
        }
        if (shooter_count >= FIRE_SNAPSHOT_MAX)
        {
            LOG_WARN("Fire: more than %d entities selected; the rest do not fire.\n", FIRE_SNAPSHOT_MAX);
            break;
        }
        shooter_ids[shooter_count++] = ref.as.entity;
    }

    bool any_launcher = false;
    bool any_fired = false;
    for (int index = 0; index < shooter_count; index++)
    {
        // Each shooter fires through the one entry point (a 3D body or a 2D entity, in its own world, aimed with the
        // user's pointer there); a shooter that is idle or refused (cooling down, no direction) still counts as one.
        const LauncherFireResult result = Launcher_FireEntity(shooter_ids[index], trigger);
        any_launcher = any_launcher || result != LAUNCHER_FIRE_NOT_A_SHOOTER;
        any_fired = any_fired || result == LAUNCHER_FIRE_FIRED;
    }
    // A non-empty selection with no Launcher anywhere: tell the user why nothing happened (once per press, not per frame).
    if (trigger.pressed && shooter_count > 0 && !any_launcher)
    {
        LOG_INFO("Selected entities have no Launcher; add one in COMP to fire.\n");
    }

    return any_fired ? INPUT_ROUTE_HANDLED : prior_result;
}

// Arm an entity drag by universal id, beginning a DRAG_CONTEXT_GAME capture on that entity. This
// is the sole surviving per-type leaf arm for entities: the universe stage's generic press
// classifier calls it when the drag-target escalation lands on a movable, already-selected ENTITY.
// It performs NO selection mutation (the entity is already in the set) and NO modifier handling
// (`modified` is reserved for signature symmetry with a future toggle-arm and is currently always
// false from the generic caller). The entity + its owning world are resolved via
// Universe_GetBody2d; a stale id resolves to NULL and arms nothing. The single-vs-multi-move
// decision mirrors the former TrySelectAndCaptureEntity plain branch exactly (an in-set entity
// with >= 2 in-world ENTITY members arms multi-move; otherwise single), preserving the statement
// order sync primary -> set multi flag -> snapshot -> begin capture. Returns true iff a capture
// was armed.
bool WorldSystem_ArmEntityDragById(EntityId id, bool modified)
{
    (void)modified; // reserved for symmetry; the generic caller never passes a modified arm

    DragInteractionState *game_drag_ctx = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
    if (!game_drag_ctx)
    {
        return false;
    }

    EntityId dragged_world_id = INVALID_ENTITY_ID;
    Body2d *entity = Universe_GetBody2d(&G_Universe, id, &dragged_world_id);
    if (!entity)
    {
        return false; // stale id -> nothing to arm
    }

    // Decide single-vs-multi exactly as the former plain branch: an already-selected entity with
    // more than one in-world ENTITY member moves the whole in-world selection; otherwise single.
    g_multi_move_active = false;

    TargetRef dragged_ref = { .kind = TARGET_KIND_ENTITY, .as.entity = id };
    if (SelectionSet_Contains(dragged_ref))
    {
        // Count the ENTITY members that live in the dragged entity's world; a multi-move needs at
        // least two (the dragged entity plus one more) to be meaningful.
        int in_world_entity_members = 0;
        TargetRef *member = NULL;
        LArray_ForEach(&G_UIState.selection_set, TargetRef *, member)
        {
            if (member->kind != TARGET_KIND_ENTITY)
            {
                continue;
            }
            EntityId member_world_id = INVALID_ENTITY_ID;
            if (Universe_GetBody2d(&G_Universe, member->as.entity, &member_world_id) &&
                member_world_id == dragged_world_id)
            {
                in_world_entity_members++;
            }
        }

        if (in_world_entity_members > 1)
        {
            // Multi-move: keep the dragged entity as the primary single-fields, pin the multi flag,
            // snapshot every in-world member and capture on the dragged entity.
            UIState_SyncPrimaryFieldsFromSet();
            g_multi_move_active = true;
            SnapshotSelectionMotion(dragged_world_id);
            DragInteraction_BeginCapture(game_drag_ctx, DRAG_TARGET_WORLD_ENTITY, entity,
                                         entity->anchor_position);
            return true;
        }
    }

    // Single-move: snapshot just this entity and capture on it.
    SnapshotDraggedEntityMotion(entity);
    DragInteraction_BeginCapture(game_drag_ctx, DRAG_TARGET_WORLD_ENTITY, entity,
                                 entity->anchor_position);
    return true;
}

// Apply one world-space drag delta to a single entity from a fixed base anchor, reusing the
// existing snapped-AABB + clamp + RemapEntityInASpace pipeline. `base_anchor` is the entity's
// anchor captured at drag start; `new_center = base_anchor + drag_delta_world` (clamped to the
// grid). This is the exact per-entity transform lifted out of the former HandleIntraWorldEntityDrag
// body, so both the single and multi-move paths share identical maths.
static void MoveEntityByDragDelta(Body2d *entity,
                                  World2d *world,
                                  Vector2d base_anchor,
                                  Vector2d drag_delta_world)
{
    Undo_NoteEdit(); // The drag's step (its press snapshot) is taken by its first move
    Matrix2x2 previous_snapped_aabb_box = Body2d_SnappedWorldExtent(entity); // Outline and collider pieces, snapped outward to whole cells

    Vector2d new_center = VectorSum_2d(base_anchor, drag_delta_world);

    Space2d *space = &world->base.grid_space.space;
    Vector2d min_bound = space->grid_origin;
    Vector2d max_bound = {
        min_bound.x + (float)space->columns - 0.001f,
        min_bound.y + (float)space->rows - 0.001f};

    new_center.x = ClampFloat(new_center.x, min_bound.x, max_bound.x);
    new_center.y = ClampFloat(new_center.y, min_bound.y, max_bound.y);

    entity->anchor_position = new_center;
    entity->bounds_origin = (Vector2d){
        new_center.x - (entity->bounds_size.x * 0.5f),
        new_center.y - (entity->bounds_size.y * 0.5f)};
    entity->velocity = ZERO_VECTOR_2D;
    entity->acceleration = ZERO_VECTOR_2D;
    entity->momentum = ZERO_VECTOR_2D;

    RemapEntityInASpace(&world->base.grid_space.space,
                        entity,
                        previous_snapped_aabb_box,
                        &world->cell_occupancy);
}

void WorldSystem_PlaceEntity(Body2d *entity, World2d *world, Vector2d anchor)
{
    if (entity && world)
    {
        MoveEntityByDragDelta(entity, world, anchor, ZERO_VECTOR_2D);
    }
}

// Compute the world-space drag delta for an intra-world entity drag from the pointer's start/now
// positions resolved into the given world's frame.
static Vector2d ComputeIntraWorldDragDelta(World *source_world,
                                           DragInteractionState *game_drag_ctx)
{
    Vector2d initial_world_coords = ResolvePixelToWorldFrame(
        source_world, game_drag_ctx->pointer_state.initial_pos);
    Vector2d current_world_coords = ResolvePixelToWorldFrame(
        source_world, game_drag_ctx->pointer_state.current_pos);
    return VectorDiff_2d(current_world_coords, initial_world_coords);
}

// Move a single dragged entity inside its current world and keep its space map in sync. Thin
// wrapper over MoveEntityByDragDelta using the captured target anchor as the base; behaviour is
// identical to the former inline implementation.
static void HandleIntraWorldEntityDrag(Body2d *dragged,
                                       World *source_world,
                                       DragInteractionState *game_drag_ctx)
{
    Vector2d drag_delta_world = ComputeIntraWorldDragDelta(source_world, game_drag_ctx);
    MoveEntityByDragDelta(dragged, World_As2d(source_world), game_drag_ctx->target_anchor,
                          drag_delta_world);
}

// Apply one world-space drag delta to every selected entity captured at drag start (multi-move).
// The snapshot store (populated by SnapshotSelectionMotion) already holds exactly the in-world
// ENTITY members with their base anchors, so iterating it both supplies each member's base and
// acts as the stale-member guard: the id is re-resolved each frame via Universe_GetBody2d and
// skipped if it no longer resolves. The dragged entity is one of those members and so is moved
// exactly once here; the single-entity HandleIntraWorldEntityDrag is NOT also called, which is the
// double-move guard.
static void HandleIntraWorldMultiEntityDrag(DragInteractionState *game_drag_ctx,
                                            World *source_world,
                                            EntityId source_world_id)
{
    Vector2d drag_delta_world = ComputeIntraWorldDragDelta(source_world, game_drag_ctx);

    EntityDragMotionSnapshot *snapshot = NULL;
    LArray_ForEach(&g_drag_motion_snapshots, EntityDragMotionSnapshot *, snapshot)
    {
        // Re-resolve the id live so a member deleted mid-drag is silently skipped (stale guard).
        EntityId member_world_id = INVALID_ENTITY_ID;
        Body2d *entity = Universe_GetBody2d(&G_Universe, snapshot->entity->id,
                                                     &member_world_id);
        if (!entity || member_world_id != source_world_id)
        {
            continue;
        }

        MoveEntityByDragDelta(entity, World_As2d(source_world), snapshot->base_anchor, drag_delta_world);
    }
}

// Queue transfer when a dragged entity crosses into a different world.
static void HandleInterWorldEntityDrag(Body2d *dragged,
                                       World *destination_world,
                                       EntityId source_world_id,
                                       EntityId destination_world_id,
                                       Vector2d uni_coords,
                                       DragInteractionState *game_drag_ctx)
{
    Vector2d current_world_coords = ResolvePixelToWorldFrame(
        destination_world, game_drag_ctx->pointer_state.current_pos);

    // Re-seed the drag origin after a world transfer so the destination
    // world uses the current pointer position.
    game_drag_ctx->pointer_state.initial_pos = game_drag_ctx->pointer_state.current_pos;
    game_drag_ctx->pointer_state.previous_pos = game_drag_ctx->pointer_state.current_pos;

    Vector2d pointer_px = game_drag_ctx->pointer_state.current_pos;
    LOG_INFO("DRAG_TRANSFER enqueue: entity=%d src_world=#%u dst_world=#%u pointer_px=(%.2f,%.2f) uni=(%.2f,%.2f)\n",
             dragged->id,
             (unsigned)EntityId_GetSlotIndex(source_world_id),
             (unsigned)EntityId_GetSlotIndex(destination_world_id),
             pointer_px.x,
             pointer_px.y,
             uni_coords.x,
             uni_coords.y);

    // Recover the dragged entity's pre-drag collision role from its snapshot (the single-entity
    // cross-world path holds exactly one snapshot entry: the dragged entity).
    EntityRoleFlags dragged_role_mask = ENTITY_ROLE_NONE;
    EntityDragMotionSnapshot *dragged_snapshot =
        (EntityDragMotionSnapshot *)LArray_Get(&g_drag_motion_snapshots, 0);
    if (dragged_snapshot && dragged_snapshot->has_snapshot)
    {
        dragged_role_mask = dragged_snapshot->collision_role_mask;
    }

    EnqueueMoveBody2d(dragged->id,
                      source_world_id,
                      destination_world_id,
                      destination_world->grid_space.object.id,
                      current_world_coords,
                      dragged_role_mask,
                      true); // User drag: the moved entity stays selected.
}

// The world a dragged entity or 3D body held at window pixel `pixel` belongs in: the deepest world under it, else the
// root world.
EntityId WorldSystem_ResolveDropWorld(Vector2d pixel)
{
    Vector2d uni_coords = ResolvePixelToWorldFrame(&G_Universe.root_world.base, pixel);

    // The shared pick names the world under the pointer (a raised 3D world where it is drawn); the root world means
    // the destination is the root world.
    PointerPick pick;
    Target_PickWorldAtPixel(&G_Universe, uni_coords, pixel, &pick);
    EntityId destination_world_id = pick.world_id;
    if (destination_world_id == INVALID_ENTITY_ID || Universe_IsRootWorldId(&G_Universe, destination_world_id))
    {
        return Universe_GetRootWorldId(&G_Universe);
    }
    // An absent cell is "given back to the root world": if the pointer sits over an absent
    // cell of the candidate nested world, demote the destination to the root so the drag
    // takes the same cross-world path as dragging out of the world's rectangle. The cell is
    // sampled with the same pointer-to-world-frame conversion the transfer itself uses.
    // (Universe_FindWorldAt is left untouched so picking and painting still reach holes.)
    // With nesting the walk climbs one ancestor at a time: a hole in a hosted world hands the drop to
    // its parent, and so on until a world with a present cell under the pointer (or the root) is found.
    while (!Universe_IsRootWorldId(&G_Universe, destination_world_id))
    {
        World *candidate_world = Universe_GetWorldById(&G_Universe, destination_world_id);
        if (!candidate_world)
        {
            return Universe_GetRootWorldId(&G_Universe);
        }
        // The picked world's cell comes from the pick (a block's top names that block); ancestors are read at the pointer.
        const bool present_under_pointer =
            (destination_world_id == pick.world_id)
                ? pick.cell_present
                : Space_IsPointInPresentCell(&candidate_world->grid_space.space,
                                             ResolvePixelToWorldFrame(candidate_world, pixel));
        if (present_under_pointer)
        {
            break;
        }
        EntityId parent_world_id = Universe_GetWorldParentId(&G_Universe, destination_world_id);
        destination_world_id = (parent_world_id != INVALID_ENTITY_ID) ? parent_world_id
                                                                      : Universe_GetRootWorldId(&G_Universe);
    }
    return destination_world_id;
}

// Entry rules for a drag across worlds (see systems.h).
bool WorldSystem_DropAllowed(EntityId source_world_id, EntityId destination_world_id)
{
    const char *reason = NULL;
    if (World_AllowsMoveBetween(Universe_GetWorldById(&G_Universe, source_world_id),
                                Universe_GetWorldById(&G_Universe, destination_world_id), &reason))
    {
        return true;
    }
    SceneIO_SetStatus(reason);
    return false;
}
// Process pointer drag updates for a captured world entity.
static void HandleCapturedEntityDrag(DragInteractionState *game_drag_ctx)
{
    if (!game_drag_ctx || !game_drag_ctx->has_capture ||
        game_drag_ctx->target_kind != DRAG_TARGET_WORLD_ENTITY ||
        !DragInteraction_IsDragActive(game_drag_ctx, INPUT_DRAG_THRESHOLD_PIXELS))
    {
        return;
    }

    Body2d *dragged = (Body2d *)game_drag_ctx->target;
    EntityId source_world_id = INVALID_ENTITY_ID;
    if (dragged)
    {
        Universe_GetBody2d(&G_Universe, dragged->id, &source_world_id);
    }

    World *source_world = Universe_GetWorldById(&G_Universe, source_world_id);
    Vector2d uni_coords = ResolvePixelToWorldFrame(&G_Universe.root_world.base,
                                                    game_drag_ctx->pointer_state.current_pos);
    EntityId destination_world_id = WorldSystem_ResolveDropWorld(game_drag_ctx->pointer_state.current_pos);

    World *destination_world = Universe_GetWorldById(&G_Universe, destination_world_id);
    if (!dragged || !source_world || !destination_world)
    {
        return;
    }

    if (source_world_id == destination_world_id)
    {
        // Multi-move applies the same delta to every selected in-world entity; the single path
        // moves only the dragged entity. Both share MoveEntityByDragDelta, so the maths is identical.
        if (g_multi_move_active)
        {
            HandleIntraWorldMultiEntityDrag(game_drag_ctx, source_world, source_world_id);
        }
        else
        {
            HandleIntraWorldEntityDrag(dragged, source_world, game_drag_ctx);
        }
    }
    else if (WorldSystem_DropAllowed(source_world_id, destination_world_id)) // Else it waits at its last place
    {
        // DOCUMENTED LIMITATION: cross-world multi-move is out of scope. When the dragged entity
        // crosses into a different world only IT is transferred (existing single-entity path);
        // other selected members (and any member living in another world) are not moved.
        HandleInterWorldEntityDrag(dragged,
                                   destination_world,
                                   source_world_id,
                                   destination_world_id,
                                   uni_coords,
                                   game_drag_ctx);
    }
}

// Finish drag capture and restore the entity's physics state on mouse release.
static InputRouteResult TryHandleEntityDragRelease(const InputFrame *input,
                                                   DragInteractionState *game_drag_ctx,
                                                   InputRouteResult prior_result)
{
    if (!input || !game_drag_ctx || !input->left_released ||
        game_drag_ctx->pointer_state.left_button_hold_ticks <= 0)
    {
        return prior_result;
    }

    if (game_drag_ctx->has_capture &&
        game_drag_ctx->target_kind == DRAG_TARGET_WORLD_ENTITY)
    {
        // Capture the target entity BEFORE the restore clears the snapshot store.
        Body2d *captured = (Body2d *)game_drag_ctx->target;

        // Restore every moved member's physics (single or multi) and clear the multi-move arming.
        RestoreDraggedEntitiesMotion();
        g_multi_move_active = false;

        // TOOL ACTION (additive), applied AFTER the restore so it survives. An already-selected
        // entity arms this capture on press and snapshots its pre-press velocity; the restore
        // above writes that snapshot back, which would wipe a nudge applied earlier in the frame
        // (the universe stage runs before this one). So the captured-click nudge belongs HERE,
        // after the restore. Gate on a genuine click (not a real drag): a release whose gesture
        // crossed the drag threshold is a move, not a tool click, and must not nudge.
        if (captured && UIState_GetActiveTool() == TOOL_NUDGE &&
            DragInteraction_IsClick(game_drag_ctx, INPUT_CLICK_MAX_HOLD_TICKS,
                                    INPUT_DRAG_THRESHOLD_PIXELS))
        {
            Toolbar_ApplyNudgeToEntity(captured->id);
        }
        // The Blast tool on an already-selected entity, for the same reason (a blast throws what it hits).
        if (captured && UIState_GetActiveTool() == TOOL_BLAST &&
            DragInteraction_IsClick(game_drag_ctx, INPUT_CLICK_MAX_HOLD_TICKS, INPUT_DRAG_THRESHOLD_PIXELS))
        {
            UniverseSystem_BlastAtPixel(game_drag_ctx->pointer_state.current_pos);
        }

        // Cell paint is handled at the universe no-capture commit site (Site A), not here: a cell
        // press never arms a DRAG_TARGET_WORLD_ENTITY capture (it escalates to a container drag or
        // arms nothing), so this release site only ever carries an entity. No cell action here.

        return INPUT_ROUTE_HANDLED;
    }

    return prior_result;
}

// The screen quadrilateral a world's universe-space bounds (its footprint, as the selection outline draws it) project to
// when the world is drawn at root height `floor_z`: the four bounds corners through the camera, in order round the box.
// False when a corner is on or behind the camera, so the world has no usable outline this frame.
static bool WorldFootprintPixels(const World *world, float floor_z, Vector2d out[4])
{
    const Vector2d low = world->bounds.col1;
    const Vector2d high = world->bounds.col2;
    const Vector2d corners[4] = {low, {high.x, low.y}, high, {low.x, high.y}};
    for (int i = 0; i < 4; i++)
    {
        bool in_front = false;
        out[i] = Camera_ProjectPoint3d(&G_Universe.camera, (Vector3d){corners[i].x, corners[i].y, floor_z},
                                       game_viewport.tunnel.source_to_dest_mtx, &in_front);
        if (!in_front)
        {
            return false;
        }
    }
    return true;
}

// Whether a convex quadrilateral `quad` (four screen points in order, either winding) overlaps the axis-aligned
// rectangle [low, high]. Separating-axis test: the quadrilateral and the rectangle overlap unless some axis (one of the
// rectangle's two, or the normal of one of the quadrilateral's edges) puts their shadows apart.
static bool QuadOverlapsRect(const Vector2d quad[4], Vector2d low, Vector2d high)
{
    const Vector2d rect[4] = {low, {high.x, low.y}, high, {low.x, high.y}};
    Vector2d axes[6] = {{1.0f, 0.0f}, {0.0f, 1.0f}};
    for (int i = 0; i < 4; i++)
    {
        const Vector2d edge = {quad[(i + 1) % 4].x - quad[i].x, quad[(i + 1) % 4].y - quad[i].y};
        axes[2 + i] = (Vector2d){-edge.y, edge.x}; // The edge's normal (its length does not matter for an overlap test)
    }
    for (int a = 0; a < 6; a++)
    {
        float quad_min = INFINITY, quad_max = -INFINITY, rect_min = INFINITY, rect_max = -INFINITY;
        for (int i = 0; i < 4; i++)
        {
            const float q = (quad[i].x * axes[a].x) + (quad[i].y * axes[a].y);
            const float r = (rect[i].x * axes[a].x) + (rect[i].y * axes[a].y);
            quad_min = fminf(quad_min, q);
            quad_max = fmaxf(quad_max, q);
            rect_min = fminf(rect_min, r);
            rect_max = fmaxf(rect_max, r);
        }
        if (quad_max < rect_min || rect_max < quad_min)
        {
            return false; // A gap on this axis: no overlap
        }
    }
    return true;
}

// Whether `point` lies inside (or on) the convex quadrilateral `quad` (four screen points in order, either winding): on
// the same side of every edge, whichever way the quadrilateral winds.
static bool PointInQuad(Vector2d point, const Vector2d quad[4])
{
    bool any_positive = false;
    bool any_negative = false;
    for (int i = 0; i < 4; i++)
    {
        const Vector2d from = quad[i];
        const Vector2d to = quad[(i + 1) % 4];
        const float side = ((to.x - from.x) * (point.y - from.y)) - ((to.y - from.y) * (point.x - from.x));
        any_positive = any_positive || side > 0.0f;
        any_negative = any_negative || side < 0.0f;
    }
    return !(any_positive && any_negative);
}

// Add every 3D body of the 3D world `world` that the marquee overlaps as drawn: a body is hit when the pixel box round its
// projected bounds (Target_Body3dPixelBounds) overlaps the marquee rectangle, the same overlap rule the 2D bodies use
// against their bounds (not containment). Only live, selectable bodies count, as in World3d_RayCast. A body is
// selected by its entity id (TARGET_KIND_ENTITY), like a 2D one.
static void AddMarqueeBodies3d(const World *world, Vector2d pixel_low, Vector2d pixel_high)
{
    const World3d *world3d = World_AsConst3d(world);
    if (!world3d)
    {
        return; // A 2D world holds no 3D bodies
    }
    const EntityStatusFlags required = ENTITY_STATUS_FLAG_ALIVE | ENTITY_STATUS_FLAG_SELECTABLE;
    const int body_count = World3d_BodyCount(world3d);
    for (int i = 0; i < body_count; i++)
    {
        const Body3d *body = &World3d_Bodies(world3d)[i];
        Vector2d body_low, body_high;
        if ((body->flags.status_flags & required) != required ||
            !Target_Body3dPixelBounds(&G_Universe, world, body, &body_low, &body_high))
        {
            continue;
        }
        // Two boxes overlap unless one is wholly to one side of the other.
        if (body_low.x <= pixel_high.x && body_high.x >= pixel_low.x &&
            body_low.y <= pixel_high.y && body_high.y >= pixel_low.y)
        {
            SelectionSet_Add((TargetRef){ .kind = TARGET_KIND_ENTITY, .as.entity = body->id });
        }
    }
}

// Whether the marquee ENCLOSES world `w` (its bounds, or on screen the outline a raised world is drawn with, lie wholly
// inside it), and through *out_overlaps whether it merely overlaps it. `uni_rect` is the marquee in universe space,
// `pixel_low` / `pixel_high` the marquee as drawn. A world without valid bounds is neither.
static bool MarqueeEnclosesWorld(const World *w, Matrix2x2 uni_rect, Vector2d pixel_low, Vector2d pixel_high,
                                 bool *out_overlaps)
{
    bool encloses = false;
    bool overlaps = false;
    if (w && w->bounds_valid)
    {
        const float floor_z = ResolveWorldFloorHeight(w, &G_Universe.camera);
        if (floor_z != 0.0f)
        {
            // A raised world is hit where it is drawn: its outline on screen against the marquee in pixels.
            Vector2d outline[4];
            if (WorldFootprintPixels(w, floor_z, outline))
            {
                overlaps = QuadOverlapsRect(outline, pixel_low, pixel_high);
                encloses = true;
                for (int c = 0; c < 4; c++)
                {
                    encloses = encloses && outline[c].x >= pixel_low.x && outline[c].x <= pixel_high.x &&
                               outline[c].y >= pixel_low.y && outline[c].y <= pixel_high.y;
                }
            }
        }
        else
        {
            overlaps = AABB2d_Overlaps(uni_rect, w->bounds);
            encloses = AABB2d_Contains(uni_rect, w->bounds);
        }
    }
    if (out_overlaps)
    {
        *out_overlaps = overlaps;
    }
    return encloses;
}
// Whether world `world_id`, or (with `include_self` false) only one of its ancestors, is in `enclosed` (the worlds a
// marquee encloses whole). Walks the parent chain up to the root world.
static bool HasEnclosingWorld(EntityId world_id, bool include_self, const EntityId *enclosed, int enclosed_count)
{
    EntityId id = include_self ? world_id : Universe_GetWorldParentId(&G_Universe, world_id);
    while (id != INVALID_ENTITY_ID && !Universe_IsRootWorldId(&G_Universe, id))
    {
        for (int i = 0; i < enclosed_count; i++)
        {
            if (enclosed[i] == id)
            {
                return true;
            }
        }
        id = Universe_GetWorldParentId(&G_Universe, id);
    }
    return false;
}
// Commit a marquee box selection into the central Stage 1 SelectionSet. The marquee is captured
// in screen pixels; both corners are converted through the existing camera matrices to the
// relevant world/universe frame (dual-space, mirroring Target_ResolveAtPoint / HandleCapturedEntityDrag).
// `additive` unions with the current selection (Ctrl/Shift held); otherwise the selection is
// replaced (cleared first). Objects are selected by overlap; a world only when the box encloses it. The hit-test is a simple linear AABB overlap over existing LArrays —
// the cell-scoped broad-phase optimisation is deliberately deferred (documented limitation).
static void CommitMarqueeSelection(const DragInteractionState *ctx, bool additive)
{
    if (!ctx)
    {
        return;
    }

    // No modifier replaces the whole selection; a held modifier unions with it.
    if (!additive)
    {
        SelectionSet_Clear();
    }

    // Universe-space rectangle: convert both pixel corners through the root world's frame. The
    // camera matrix bakes in rotation/zoom, so AABB2d_FromPoints (min/max over the transformed
    // corners) is used rather than assuming axis-alignment survives the transform.
    Vector2d uni_corners[2] = {
        ResolvePixelToWorldFrame(&G_Universe.root_world.base, ctx->pointer_state.initial_pos),
        ResolvePixelToWorldFrame(&G_Universe.root_world.base, ctx->pointer_state.current_pos)};
    Matrix2x2 uni_rect = AABB2d_FromPoints(uni_corners, 2);

    // Root-owned entities are placed in universe space: test them against the universe rect.
    {
        Body2d *e = NULL;
        LArray_ForEach(&G_Universe.root_world.bodies, Body2d*, e)
        {
            if ((e->status_flags & ENTITY_STATUS_FLAG_SELECTABLE) &&
                AABB2d_Overlaps(uni_rect, AABB2d_FromOriginDimensions(e->bounds_origin, e->bounds_size)))
            {
                SelectionSet_Add((TargetRef){ .kind = TARGET_KIND_ENTITY, .as.entity = e->id });
            }
        }
    }

    // Worlds (universe-space bounds) plus, for each overlapped world, its own entities in that
    // world's local frame. A single pass does the world-bounds test, adds the world ref, and
    // immediately scans that world's entities — no remembered list or temporary allocation.
    int world_count = Universe_GetWorldCount(&G_Universe);

    // A marquee wholly inside a world's grid selects only the DEEPEST such world (ties go to the later array index, the
    // one drawn on top, as the pick does). The rectangle is an AABB and a grid is a parallelogram (convex), so holding
    // all four corners means holding the whole rectangle.
    Vector2d rect_corners[4] = {uni_rect.col1, uni_rect.col2, {uni_rect.col1.x, uni_rect.col2.y},
                                {uni_rect.col2.x, uni_rect.col1.y}};
    // The marquee as drawn, in screen pixels: a raised 3D world (drawn lifted in the tilted 3D view) is tested here, on
    // the outline it is drawn with, not on the ground under its footprint, which is somewhere else on screen.
    const Vector2d pixel_a = ctx->pointer_state.initial_pos;
    const Vector2d pixel_b = ctx->pointer_state.current_pos;
    const Vector2d pixel_low = VectorMin_2d(pixel_a, pixel_b);
    const Vector2d pixel_high = VectorMax_2d(pixel_a, pixel_b);
    const Vector2d pixel_corners[4] = {pixel_low, {pixel_high.x, pixel_low.y}, pixel_high, {pixel_low.x, pixel_high.y}};
    EntityId inner_id = INVALID_ENTITY_ID;
    int inner_depth = 1; // Nested worlds are depth 1 or more; a broken chain (-1) never wins.
    for (int i = 0; i < world_count; i++)
    {
        World *w = Universe_GetWorld(&G_Universe, i);
        bool contains_all = w != NULL;
        const float floor_z = w ? ResolveWorldFloorHeight(w, &G_Universe.camera) : 0.0f;
        if (contains_all && floor_z != 0.0f)
        {
            // A raised world: all four marquee corners inside its drawn outline.
            Vector2d outline[4];
            contains_all = w->bounds_valid && WorldFootprintPixels(w, floor_z, outline);
            for (int c = 0; contains_all && c < 4; c++)
            {
                contains_all = PointInQuad(pixel_corners[c], outline);
            }
        }
        else
        {
            for (int c = 0; contains_all && c < 4; c++)
            {
                contains_all = Universe_WorldContainsRootPoint(w, rect_corners[c], NULL);
            }
        }
        int depth = contains_all ? Universe_GetDepth(&G_Universe, w->grid_space.object.id) : -1;
        if (contains_all && depth >= inner_depth)
        {
            inner_depth = depth;
            inner_id = w->grid_space.object.id;
        }
    }

    // The worlds the marquee encloses whole. Each stands for everything in it (a world's drag moves its bodies and nested
    // worlds, its delete deletes them), so the marquee selects the OUTERMOST enclosed world and nothing inside it: its
    // bodies and nested worlds are left out. A marquee over part of a world, or inside one, still selects the bodies it
    // touches. A world's id is its stable id, so the list needs no array indices.
    EntityId enclosed[UNIVERSE_MAX_WORLDS];
    int enclosed_count = 0;
    for (int i = 0; i < world_count && enclosed_count < UNIVERSE_MAX_WORLDS; i++)
    {
        const World *w = Universe_GetWorld(&G_Universe, i);
        if (w && MarqueeEnclosesWorld(w, uni_rect, pixel_low, pixel_high, NULL))
        {
            enclosed[enclosed_count++] = w->grid_space.object.id;
        }
    }

    for (int i = 0; i < world_count; i++)
    {
        World *w = Universe_GetWorld(&G_Universe, i);
        if (!w)
        {
            continue;
        }
        const EntityId world_id = w->grid_space.object.id;
        // Inside an enclosed world (this one or an ancestor): its contents come with that world, so none is selected.
        const bool inside_enclosed = HasEnclosingWorld(world_id, true, enclosed, enclosed_count);
        // The 3D bodies are tested wherever they are drawn, before any world filter below: a tall body stands above its
        // floor outline, a raised or tilted world's footprint is somewhere else on screen, and the "marquee wholly inside
        // a world" rule works on ground footprints, which say nothing about what is drawn under the marquee.
        if (!inside_enclosed)
        {
            AddMarqueeBodies3d(w, pixel_low, pixel_high);
        }
        bool overlaps = false;
        const bool encloses = MarqueeEnclosesWorld(w, uni_rect, pixel_low, pixel_high, &overlaps);
        if (!overlaps)
        {
            continue;
        }
        // A marquee wholly inside a world scans only that world's entities, unless it also encloses another world whole.
        if (inner_id != INVALID_ENTITY_ID && world_id != inner_id && !encloses)
        {
            continue;
        }

        // A world is selected only when the marquee encloses it (as a box round any object selects the object), and only
        // when no world round it is enclosed too (the outermost one stands for it).
        if (encloses && !HasEnclosingWorld(world_id, false, enclosed, enclosed_count))
        {
            SelectionSet_Add((TargetRef){ .kind = TARGET_KIND_WORLD, .as.world_id = world_id });
        }
        if (inside_enclosed)
        {
            continue; // Its entities come with the enclosed world
        }

        // Convert the pixel corners into this world's local frame and test its entities there.
        Vector2d loc_corners[2] = {
            ResolvePixelToWorldFrame(w, ctx->pointer_state.initial_pos),
            ResolvePixelToWorldFrame(w, ctx->pointer_state.current_pos)};
        Matrix2x2 loc_rect = AABB2d_FromPoints(loc_corners, 2);

        Body2d *e = NULL;
        LArray_ForEach((LArray *)World_Entities2d(w), Body2d*, e)
        {
            if ((e->status_flags & ENTITY_STATUS_FLAG_SELECTABLE) &&
                AABB2d_Overlaps(loc_rect, AABB2d_FromOriginDimensions(e->bounds_origin, e->bounds_size)))
            {
                SelectionSet_Add((TargetRef){ .kind = TARGET_KIND_ENTITY, .as.entity = e->id });
            }
        }
    }

    // Re-sync the back-compat single-valued primary fields from the new set contents.
    UIState_SyncPrimaryFieldsFromSet();
}

// Finish a marquee drag on mouse release: commit the enclosed entities/worlds into the selection
// set (replace when no modifier, union when Ctrl/Shift is held) and clear the drag capture.
// Returns INPUT_ROUTE_HANDLED when it consumed a marquee release; otherwise the prior result.
static InputRouteResult TryHandleMarqueeRelease(const InputFrame *input,
                                                DragInteractionState *game_drag_ctx,
                                                InputRouteResult prior_result)
{
    if (!input || !game_drag_ctx || !input->left_released ||
        !game_drag_ctx->has_capture ||
        game_drag_ctx->target_kind != DRAG_TARGET_MARQUEE)
    {
        return prior_result;
    }

    bool additive = input->ctrl_down || input->shift_down;
    CommitMarqueeSelection(game_drag_ctx, additive);
    DragInteraction_ClearCapture(game_drag_ctx);
    return INPUT_ROUTE_HANDLED;
}

// The world a pixel belongs to, and the pixel's point in that world's own frame (see systems.h). Uses the shared
// resolver's answer (the same decision selection makes): the world that owns the body the pixel hits (2D or 3D, at any
// nesting depth), else the world the pick names (the root world when none). Clicks, paste, the spawn tool and the create
// menu all place things by it.
World *WorldSystem_ResolveWorldAtPixel(Vector2d pixel, Vector2d *out_local_point)
{
    PointerPick pick;
    Target_PickWorldAtPixel(&G_Universe, ResolvePixelToWorldFrame(&G_Universe.root_world.base, pixel), pixel, &pick);
    const TargetRef resolved = Target_ResolveAtPick(&G_Universe, pixel, &pick);
    EntityId owner_id = pick.world_id;
    if (resolved.kind == TARGET_KIND_ENTITY)
    {
        // A body hit names its own world (it may be an ancestor of the pick's world, drawn over it).
        Universe_FindEntity(&G_Universe, resolved.as.entity, &owner_id);
    }
    World *owner = Universe_GetWorldById(&G_Universe, owner_id);
    if (!owner)
    {
        owner_id = Universe_GetRootWorldId(&G_Universe);
        owner = &G_Universe.root_world.base;
    }
    // The pick's local point is already in its own world's frame (and honours a raised 3D world); any other world
    // takes the true affine inverse of the pixel.
    *out_local_point = (owner_id == pick.world_id) ? pick.local_point : ResolvePixelToWorldFrame(owner, pixel);
    return owner;
}
// Ctrl+C: copy the selected bodies (2D entities and 3D bodies) to the clipboard (persistence/scene_fragment.h).
static void CopySelectionToClipboard(void)
{
    const int member_count = SelectionSet_Count();
    EntityId *ids = (EntityId *)TryAllocateBytes(sizeof(EntityId) * (size_t)(member_count > 0 ? member_count : 1));
    int id_count = 0;
    for (int i = 0; ids && i < member_count; i++)
    {
        TargetRef ref;
        if (SelectionSet_Get(i, &ref) && ref.kind == TARGET_KIND_ENTITY)
        {
            ids[id_count++] = ref.as.entity;
        }
    }
    const int copied = SceneFragment_CopyToClipboard(ids, id_count);
    Deallocate((void **)&ids, sizeof(EntityId) * (size_t)(member_count > 0 ? member_count : 1));
    if (copied > 0)
    {
        char status[48];
        snprintf(status, sizeof status, copied == 1 ? "Copied %d body" : "Copied %d bodies", copied);
        SceneIO_SetStatus(status);
    }
    else
    {
        SceneIO_SetStatus("Nothing to copy: select a body first");
    }
}
// Ctrl+V: queue pasting the clipboard's copy into the world under the pointer, its anchor at the pointer.
static void PasteClipboardAtPointer(const InputFrame *input)
{
    if (!ViewportRegion_ContainsPixel(&game_viewport, input->pointer_position))
    {
        SceneIO_SetStatus("Move the pointer over the world to paste");
        return;
    }
    Vector2d local_point;
    World *world = WorldSystem_ResolveWorldAtPixel(input->pointer_position, &local_point);
    EnqueuePasteEntities(world->grid_space.object.id, local_point);
}
// Route gameplay input for simulation, world-entity selection, dragging, and firing.
InputRouteResult UpdateWorldSystem(const InputFrame *input, InputRouteResult prior_result)
{
    if (!input)
    {
        return prior_result;
    }

    // Ctrl+S queues a save of the current slot (SceneIO_CurrentSlot; serviced in UpdateWorldSimulation below). Skipped while a text box has focus so
    // typing is never hijacked.
    if (input->ctrl_down && IsKeyPressed(KEY_S) && !UIState_TextFieldHasFocus())
    {
        SceneIO_RequestSave(SceneIO_CurrentSlot());
    }
    // Ctrl+O asks to load the current slot: the confirmation dialog opens first, and only its LOAD button queues the
    // load (serviced at the same point). Same focus guard.
    if (input->ctrl_down && IsKeyPressed(KEY_O) && !UIState_TextFieldHasFocus())
    {
        ScenePrompt_Load(SceneIO_CurrentSlot());
    }
    // Ctrl+Alt+R queues the save -> load -> save round-trip self-check (a debug aid; same focus guard).
    if (input->ctrl_down && IsKeyDown(KEY_LEFT_ALT) && IsKeyPressed(KEY_R) && !UIState_TextFieldHasFocus())
    {
        SceneIO_RequestSelfCheck();
    }
    // L switches the transform tool between world and local axes while it is on (same focus guard).
    if (!input->ctrl_down && IsKeyPressed(KEY_L) && !UIState_TextFieldHasFocus() &&
        TransformGizmo_GetMode() != TRANSFORM_GIZMO_OFF)
    {
        TransformGizmo_ToggleSpace();
        SceneIO_SetStatus(TransformGizmo_IsLocal() ? "Transform: local axes" : "Transform: world axes");
    }
    // Ctrl+P enters play mode on the selected body (3D or 2D) (system/player_system.h; it leaves with Esc or Ctrl+P, handled
    // there, since play mode skips this stage). Same focus guard.
    if (input->ctrl_down && IsKeyPressed(KEY_P) && !UIState_TextFieldHasFocus())
    {
        PlayerSystem_Toggle();
    }
    // Ctrl+Z undoes the last edit; Ctrl+Y or Ctrl+Shift+Z redoes it (serviced at the same point; same focus guard, so a
    // text box keeps its own keys, but a clicked button does not block them).
    if (input->ctrl_down && !UIState_TextFieldHasFocus())
    {
        if (IsKeyPressed(KEY_Z) && !input->shift_down)
        {
            Undo_RequestUndo();
        }
        else if (IsKeyPressed(KEY_Y) || (IsKeyPressed(KEY_Z) && input->shift_down))
        {
            Undo_RequestRedo();
        }
        // Ctrl+C copies the selected bodies; Ctrl+V pastes them under the pointer (same focus guard, so a text box
        // keeps its own copy and paste).
        else if (IsKeyPressed(KEY_C))
        {
            CopySelectionToClipboard();
        }
        else if (IsKeyPressed(KEY_V))
        {
            PasteClipboardAtPointer(input);
        }
    }

    // Right Arrow advances every paused world through the normal simulation
    // path exactly once for this input frame.
    UpdateWorldSimulation(IsKeyPressed(KEY_RIGHT));

    bool cursor_in_game_viewport = ViewportRegion_ContainsPixel(&game_viewport, input->pointer_position);

    // The context world is derived from the selection and is the root world when nothing resolves,
    // so unworlded entities remain selectable.
    World *active_world = UIState_GetContextWorld();
    Vector2d click_pixel_coords = input->pointer_position;
    Vector2d click_world_coords = ResolvePixelToWorldFrame(active_world, click_pixel_coords);

    // A click re-targets the world stage with the shared resolver's answer (the same decision selection makes): the
    // world that owns the body it hits (2D or 3D, at any nesting depth), else the world the pick names (the root world
    // when none). The click point is then read in that world's own frame.
    if (prior_result == INPUT_ROUTE_IGNORED && cursor_in_game_viewport && input->left_down)
    {
        active_world = WorldSystem_ResolveWorldAtPixel(click_pixel_coords, &click_world_coords);
    }
    DragInteractionState *game_drag_ctx = DragInteraction_GetContext(DRAG_CONTEXT_GAME);

    if (active_world)
    {
        HandleWorldDebugHotkeys(active_world, click_world_coords);
        Undo_Suspend(); // Firing is play, not editing: its shots take no undo step
        prior_result = TryHandleFireProjectile(input, prior_result);
        Undo_Resume();

        if (input->left_down)
        {
            // The world stage is now a leaf executor: selection, world-drag arming, and the
            // marquee begin all live in the universe stage's generic classifier. The only drag
            // work left here is driving an already-armed ENTITY capture each down frame. The
            // universe stage returns IGNORED for entity captures (CAPTURED only for world
            // containers), so this call runs for entity moves; HandleCapturedEntityDrag itself
            // no-ops unless an entity capture is active and past the 5px threshold.
            HandleCapturedEntityDrag(game_drag_ctx);
        }
        else
        {
            // Marquee and entity releases are mutually exclusive target kinds; attempt the marquee
            // release first and fall through to the entity release when it did not consume it.
            prior_result = TryHandleMarqueeRelease(input, game_drag_ctx, prior_result);
            prior_result = TryHandleEntityDragRelease(input, game_drag_ctx,
                                                      prior_result);
        }
    }

    return prior_result;
}

// Create and add a debug Body2d using the requested regular or irregular shape.
void CreateAddBody2d(int vertice_count, float radius, ShapeBuildType build_type,
                        float mass, ColourRgba colour, Vector2d anchor_position,
                        Vector2d velocity, Vector2d acceleration)
{
    // Spawn into the context world (the root world when nothing is selected).
    World *active_world = UIState_GetContextWorld();

    Body2d new_body = {0};

    switch (build_type)
    {
    case SHAPE_BUILD_REGULAR:
        new_body = Body2d_MakeSymmetric(vertice_count, radius, colour, mass, anchor_position, velocity, acceleration);
        break;
    case SHAPE_BUILD_IRREGULAR:
        float min_radius = GetRandomFloat(0, radius);
        new_body = Body2d_MakeIrregular(vertice_count, min_radius, radius, colour, mass, anchor_position, velocity, acceleration);
        break;
    default:
        break;
    }

    if (new_body.radius > 0.0f)
    {
        Body2d_ConfigureMetadata(&new_body, ENTITY_ROLE_BODY,
                 ENTITY_DEFAULT_COLLISION_ROLE_MASK, ENTITY_CAPABILITY_NONE, ENTITY_CONSTRAINT_NONE,
                         ENTITY_STATUS_FLAG_ALIVE, COLOUR_GAME_INK_RGBA, colour);

        // Allocate the id and attach default health in one step; unwind if the add fails.
        // A 3D world simulates 3D bodies only: a 2D body would sit there unsimulated, so the add is refused.
        World2d *active_world_2d = World_As2d(active_world);
        if (!active_world_2d)
        {
            LOG_WARN("Cannot add a 2D body to a 3D world.\n");
        }
        if (EntityRegistry_AssignIdWithDefaultHealth(&new_body) &&
            (!active_world_2d ||
             World2d_AddBody(active_world_2d, &new_body, active_world->grid_space.object.id) == INVALID_ENTITY_ID))
        {
            EntityRegistry_ReleaseId(new_body.id);
        }
    }
}

// Toggle the simulation state of a world without changing editing state.
void TogglePause(World *world)
{
    if (world->mode == RUNNING || world->mode == PAUSED)
    {
        world->mode = (world->mode == RUNNING) ? PAUSED : RUNNING;
    }
}

// Release the shared job-system resources and entity registry when the gameplay screen unloads.
void UnloadGameplayScreen(void)
{
    ShutdownJobSystem();
    EntityRegistry_Shutdown();
    // Unload every registered GPU texture here (before CloseWindow in main) so the GL context is
    // still live; the registry is the sole UnloadTexture owner, beside the entity-registry teardown.
    // Release the tile catalogue before the texture registry: the catalogue only holds TextureId
    // handles (it does not own the textures), so disposing the consumer before the owner is the
    // conventional, safe ordering.
    DisposeTileCatalogue();
    DisposeFluidCatalogue();
    DisposeSubstanceCatalogue();
    Undo_Shutdown();         // The undo and redo snapshots
    MeshRegistry_Shutdown(); // The meshes' memory (their textures are the texture registry's, released next)
    TextureRegistry_Shutdown();
    // Release the prefab catalogue populated in InitGameplayScreen (symmetry with the other
    // boot-time inits torn down here).
    DisposeEntityCatalogue();
    Projectile_DisposeTemplates(); // After the catalogue: its launcher params hold template ids
    Body3dConvex_Shutdown();       // The shared convex solids (nothing draws or steps a body after this)
    MatterGrid_Shutdown();         // The matter grids (the bodies that held them are gone too)
}
