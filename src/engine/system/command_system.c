#include "system/command_system.h"
#include "editor/transform_gizmo.h" // TransformGizmo_CycleMode (CMD_TOGGLE_TRANSFORM)
#include "editor/undo.h"            // Undo_NoteEdit (edit commands take an undo step)
#include "system/player_system.h"   // PlayerSystem_Toggle (CMD_TOGGLE_PLAY)
#include <string.h>
#include "world/world3d.h" // 3D bodies: create, move, delete
#include "entities/entity_factory.h"
#include "entities/entity_registry.h"
#include "system/systems.h"
#include "system/universe_system.h"
#include "world/world2d_internal.h"
#include "world/world_growth.h"
#include "input/drag_interaction.h"
#include "persistence/scene_io.h"
#include "system/scene_session.h"
#include "world/world_spawn.h"             // WorldSpawn_Body2d / WorldSpawn_Prefab (CMD_CREATE_ENTITY, CMD_SPAWN_PREFAB)
#include "persistence/scene_fragment.h"    // SceneFragment_PasteFromClipboard (CMD_PASTE_ENTITIES)
#include "entities/entity_catalogue.h"     // Catalogue_FindId (CMD_SPAWN_PREFAB)
#include "common/common.h"
#include "system/ui_system.h"
#include "system/ui/state_manager_system.h"
#include "system/debug_overlay_system.h"

// Forward declaration for internal command execution logic
static void ExecuteCommandInternal(Command *c);

// Behaviour bits a tile TYPE owns and may therefore re-derive on repaint. Deliberately excludes
// CELL_FLAG_PRESENT (occupancy) and CELL_FLAG_SPAWNABLE (not type-driven in Phase 1), so a repaint
// never disturbs presence or any non-behaviour bit.
#define CELL_TYPE_BEHAVIOUR_MASK (CELL_FLAG_SOLID | CELL_FLAG_WALKABLE | CELL_FLAG_HAZARDOUS)

// Simple circular buffer queue
#define COMMAND_QUEUE_CAPACITY 128
static Command queue[COMMAND_QUEUE_CAPACITY];
static int q_head = 0;
static int q_tail = 0;
static int q_count = 0;

static bool EnqueueCommand(CommandType type, const void *payload, size_t payload_size)
{
    if (q_count >= COMMAND_QUEUE_CAPACITY || payload_size > sizeof(queue[q_tail].data))
    {
        return false;
    }

    // A scene edit takes an undo step now, while the scene is still as it was (the command runs at the next drain).
    // The simulation's own commands (portals, deaths) arrive while undo is suspended and take none.
    switch (type)
    {
    case CMD_CREATE_ENTITY:
    case CMD_DELETE_ENTITY:
    case CMD_CREATE_WORLD:
    case CMD_MOVE_ENTITY:
    case CMD_DELETE_WORLD:
    case CMD_ATTACH_COMPONENT:
    case CMD_REMOVE_COMPONENT:
    case CMD_ADD_CELL:
    case CMD_DELETE_CELL:
    case CMD_SET_VOLUME_CELL:
    case CMD_REPARENT_WORLD:
    case CMD_MOVE_BODY3D:
    case CMD_SPAWN_PREFAB:
    case CMD_PASTE_ENTITIES:
        Undo_NoteEdit();
        break;
    default:
        break;
    }

    Command *command = &queue[q_tail];
    MemorySet(&command->data, 0, sizeof(command->data));
    command->type = type;
    if (payload && payload_size > 0)
    {
        memcpy(&command->data, payload, payload_size);
    }

    q_tail = (q_tail + 1) % COMMAND_QUEUE_CAPACITY;
    q_count++;
    return true;
}

int CommandSystem_PendingCount(void)
{
    return q_count;
}

static bool EnqueueCommandWithQueueLog(CommandType type, const void *payload,
                                       size_t payload_size, const char *command_name)
{
    if (!EnqueueCommand(type, payload, payload_size))
    {
        return false;
    }

    if (command_name)
    {
        LOG_INFO("Enqueued %s (queue_count=%d)\n", command_name, q_count);
    }

    return true;
}

// ============================================================================
// Initialisation
// ============================================================================

void InitCommandSystem(void)
{
    MemorySet(queue, 0, sizeof(queue));
    q_head = q_tail = q_count = 0;
}

// ============================================================================
// Command String Resolution
// ============================================================================

/**
 * Resolve command name strings to CommandType codes.
 * Maps game-specific action names (from XML/config) to CommandType codes.
 * Returns 0 (CMD_NONE) if command string is not recognised.
 */
int CommandSystem_ResolveString(const char *cmd_string)
{
    if (!cmd_string)
        return 0;  // Unresolved
    
    // Standard entity/world actions
    if (!strcmp(cmd_string, "create-entity"))
        return CMD_CREATE_ENTITY;
    else if (!strcmp(cmd_string, "delete-entity"))
        return CMD_DELETE_ENTITY;
    else if (!strcmp(cmd_string, "create-world"))
        return CMD_CREATE_WORLD;
    // Debug toggle actions
    else if (!strcmp(cmd_string, "toggle-debug-dashboard"))
        return CMD_TOGGLE_DEBUG_DASHBOARD;
    else if (!strcmp(cmd_string, "toggle-viewport-grid"))
        return CMD_TOGGLE_VIEWPORT_GRID;
    else if (!strcmp(cmd_string, "toggle-world-grid"))
        return CMD_TOGGLE_WORLD_GRID;
    else if (!strcmp(cmd_string, "toggle-world-grid-labels"))
        return CMD_TOGGLE_WORLD_GRID_LABELS;
    else if (!strcmp(cmd_string, "toggle-universe-grid-labels"))
        return CMD_TOGGLE_UNIVERSE_GRID_LABELS;
    else if (!strcmp(cmd_string, "toggle-ui-borders"))
        return CMD_TOGGLE_UI_BORDERS;
    else if (!strcmp(cmd_string, "toggle-object-axes"))
        return CMD_TOGGLE_ENTITY_AXES;
    else if (!strcmp(cmd_string, "toggle-object-hull"))
        return CMD_TOGGLE_ENTITY_HULL;
    else if (!strcmp(cmd_string, "toggle-object-aabb"))
        return CMD_TOGGLE_ENTITY_AABB;
    else if (!strcmp(cmd_string, "toggle-object-cells"))
        return CMD_TOGGLE_ENTITY_CELLS;
    else if (!strcmp(cmd_string, "toggle-collisions"))
        return CMD_TOGGLE_COLLISIONS;
    else if (!strcmp(cmd_string, "toggle-object-names"))
        return CMD_TOGGLE_ENTITY_NAMES;
    // Tool-toolbar actions
    else if (!strcmp(cmd_string, "tool-nudge"))
        return CMD_TOOL_NUDGE;
    else if (!strcmp(cmd_string, "tool-cell-paint"))
        return CMD_TOOL_CELL_PAINT;
    else if (!strcmp(cmd_string, "tool-spawn"))
        return CMD_TOOL_SPAWN;
    else if (!strcmp(cmd_string, "tool-blast"))
        return CMD_TOOL_BLAST;
    else if (!strcmp(cmd_string, "tool-matter-paint"))
        return CMD_TOOL_MATTER_PAINT;
    else if (!strcmp(cmd_string, "toggle-geometry-edit"))
        return CMD_TOGGLE_GEOMETRY_EDIT;
    else if (!strcmp(cmd_string, "toggle-transform"))
        return CMD_TOGGLE_TRANSFORM;
    else if (!strcmp(cmd_string, "toggle-play"))
        return CMD_TOGGLE_PLAY;
    // Scene persistence (the current slot)
    else if (!strcmp(cmd_string, "save-scene"))
        return CMD_SAVE_SCENE;
    else if (!strcmp(cmd_string, "load-scene"))
        return CMD_LOAD_SCENE;
    
    return 0;  // Unresolved
}

// ============================================================================
// Deferred Command Enqueue
// ============================================================================

bool EnqueueCreateBody2d(EntityId world_id, const EntityCreateParams *params)
{
    if (!params)
    {
        return false;
    }
    CreateBodyCommand payload = {.world_id = world_id, .params = *params};
    return EnqueueCommandWithQueueLog(CMD_CREATE_ENTITY, &payload, sizeof(payload), "CMD_CREATE_ENTITY");
}

bool EnqueueDeleteEntity(EntityId entity_id)
{
    if (entity_id == INVALID_ENTITY_ID)
    {
        return false;
    }

    return EnqueueCommandWithQueueLog(CMD_DELETE_ENTITY, &entity_id, sizeof(entity_id), "CMD_DELETE_ENTITY");
}

// Enqueue creating a root-level world (no payload: the universe creation params decide everything).
bool EnqueueCreateWorld(void)
{
    return EnqueueCommandWithQueueLog(CMD_CREATE_WORLD, NULL, 0, "CMD_CREATE_WORLD");
}

// Enqueue deleting a nested world by id. The root world (and INVALID_ENTITY_ID) are refused before queueing.
bool EnqueueDeleteWorld(EntityId world_id)
{
    if (world_id == INVALID_ENTITY_ID || Universe_IsRootWorldId(&G_Universe, world_id))
    {
        return false;
    }

    return EnqueueCommandWithQueueLog(CMD_DELETE_WORLD, &world_id,
                                      sizeof(world_id), "CMD_DELETE_WORLD");
}

// Enqueue moving a nested world under a new parent (ids resolved at drain time). The root world is never moved.
bool EnqueueReparentWorld(EntityId world_id, EntityId new_parent_id, Matrix3x3 world_to_root)
{
    if (world_id == INVALID_ENTITY_ID || new_parent_id == INVALID_ENTITY_ID ||
        Universe_IsRootWorldId(&G_Universe, world_id))
    {
        return false;
    }

    ReparentWorldCommand reparent = {.world_id = world_id, .new_parent_id = new_parent_id, .world_to_root = world_to_root};
    return EnqueueCommandWithQueueLog(CMD_REPARENT_WORLD, &reparent, sizeof(reparent), "CMD_REPARENT_WORLD");
}

// Enqueue moving an entity from one world to another (both by id); the handler resolves the ids at drain time.
bool EnqueueMoveBody2d(EntityId entity_id, EntityId source_world_id,
                       EntityId destination_world_id, EntityId destination_parent_id,
                       Vector2d destination_coords, EntityRoleFlags original_collision_role_mask,
                       bool follow_selection)
{
    if (entity_id == INVALID_ENTITY_ID || q_count >= COMMAND_QUEUE_CAPACITY)
    {
        return false;
    }

    MoveEntityCommand move = {
        .entity_id = entity_id,
        .source_world_id = source_world_id,
        .destination_world_id = destination_world_id,
        .destination_parent_id = destination_parent_id,
        .destination_coords = destination_coords,
        .original_collision_role_mask = original_collision_role_mask,
        .follow_selection = follow_selection};
    if (!EnqueueCommandWithQueueLog(CMD_MOVE_ENTITY, &move, sizeof(move), "CMD_MOVE_ENTITY"))
    {
        return false;
    }

    return true;
}

// Enqueue attaching a component to an existing entity.
bool EnqueueAttachComponent(EntityId entity_id, const EntityComponent *component)
{
    if (entity_id == INVALID_ENTITY_ID || !component || component->type == ENTITY_COMPONENT_NONE)
    {
        return false;
    }

    AttachComponentCommand cmd = {
        .entity_id = entity_id,
        .component = *component,
    };
    return EnqueueCommandWithQueueLog(CMD_ATTACH_COMPONENT, &cmd, sizeof(cmd), "CMD_ATTACH_COMPONENT");
}

// Enqueue detaching a component from an existing entity.
bool EnqueueRemoveComponent(EntityId entity_id, EntityComponentType component_type)
{
    if (entity_id == INVALID_ENTITY_ID || component_type == ENTITY_COMPONENT_NONE)
    {
        return false;
    }

    RemoveComponentCommand cmd = {
        .entity_id = entity_id,
        .component_type = component_type,
    };
    return EnqueueCommandWithQueueLog(CMD_REMOVE_COMPONENT, &cmd, sizeof(cmd), "CMD_REMOVE_COMPONENT");
}

// Lattice coordinates beyond this magnitude are rejected before queueing (they cannot be real cells and
// would risk int overflow in downstream arithmetic).
#define CELL_COMMAND_MAX_LATTICE 1000000

// True when |value| <= CELL_COMMAND_MAX_LATTICE. Compares in 64-bit with no abs(), which is undefined for INT_MIN.
static bool CellCommandLatticeInRange(int value)
{
    long long v = (long long)value;
    return v >= -(long long)CELL_COMMAND_MAX_LATTICE && v <= (long long)CELL_COMMAND_MAX_LATTICE;
}

// Enqueue marking a cell PRESENT (add). Validates the world id (refusing the root and INVALID_ENTITY_ID) and the
// lattice magnitude; lattice coordinates may legitimately be negative. The handler resolves the world and the
// dense index at drain time, after any growth.
bool EnqueueAddCell(EntityId world_id, int lattice_x, int lattice_y, int tile_type)
{
    // Root world cells are not modifiable, so do not even queue the command (the handler also
    // refuses authoritatively at drain time).
    if (Universe_IsRootWorldId(&G_Universe, world_id))
    {
        LOG_WARN("Cannot add cell: root world cells cannot be modified.\n");
        return false;
    }
    if (world_id == INVALID_ENTITY_ID)
    {
        return false;
    }
    // Widen to long long before comparing: abs(INT_MIN) is undefined behaviour.
    if (!CellCommandLatticeInRange(lattice_x) || !CellCommandLatticeInRange(lattice_y))
    {
        LOG_WARN("Cannot add cell: lattice coordinate (%d,%d) is out of range.\n", lattice_x, lattice_y);
        return false;
    }

    // Carry the tile type to stamp on the cell when it is marked present (paint). tile_type is already
    // clamped to a valid palette index by the active-type owner.
    CellPresenceCommand payload = {.world_id = world_id, .lattice_x = lattice_x, .lattice_y = lattice_y, .tile_type = tile_type};
    return EnqueueCommandWithQueueLog(CMD_ADD_CELL, &payload, sizeof(payload), "CMD_ADD_CELL");
}

// Enqueue marking a cell ABSENT (delete). Same validation contract as EnqueueAddCell.
bool EnqueueSetVolumeCell(EntityId world_id, int lattice_x, int lattice_y, int layer, int tile_type, bool fill)
{
    VolumeCellCommand payload = {.world_id = world_id, .lattice_x = lattice_x, .lattice_y = lattice_y, .layer = layer,
                                 .tile_type = tile_type, .fill = fill};
    return EnqueueCommandWithQueueLog(CMD_SET_VOLUME_CELL, &payload, sizeof(payload), "CMD_SET_VOLUME_CELL");
}
bool EnqueueDeleteCell(EntityId world_id, int lattice_x, int lattice_y)
{
    // Root world cells are not modifiable (see EnqueueAddCell); refuse before queueing.
    if (Universe_IsRootWorldId(&G_Universe, world_id))
    {
        LOG_WARN("Cannot delete cell: root world cells cannot be modified.\n");
        return false;
    }
    if (world_id == INVALID_ENTITY_ID)
    {
        return false;
    }
    if (!CellCommandLatticeInRange(lattice_x) || !CellCommandLatticeInRange(lattice_y))
    {
        LOG_WARN("Cannot delete cell: lattice coordinate (%d,%d) is out of range.\n", lattice_x, lattice_y);
        return false;
    }

    CellPresenceCommand payload = {.world_id = world_id, .lattice_x = lattice_x, .lattice_y = lattice_y};
    return EnqueueCommandWithQueueLog(CMD_DELETE_CELL, &payload, sizeof(payload), "CMD_DELETE_CELL");
}

// ============================================================================
// Command Execution
// ============================================================================

/**
 * Execute a command immediately (synchronous dispatch).
 * Can be called from UI, hotkeys, scripts, or network messages.
 * Does not use the queue.
 */
// Explicit CMD_TOGGLE_* -> DebugOverlayId mapping.
bool CommandSystem_ResolveToggleOverlay(CommandType type, int *out_overlay_id)
{
    DebugOverlayId overlay_id;
    switch (type)
    {
    case CMD_TOGGLE_DEBUG_DASHBOARD:      overlay_id = DEBUG_DASHBOARD; break;
    case CMD_TOGGLE_VIEWPORT_GRID:        overlay_id = DEBUG_VIEWPORT_GRID; break;
    case CMD_TOGGLE_WORLD_GRID:           overlay_id = DEBUG_WORLD_GRID; break;
    case CMD_TOGGLE_WORLD_GRID_LABELS:    overlay_id = DEBUG_WORLD_GRID_LABELS; break;
    case CMD_TOGGLE_UNIVERSE_GRID_LABELS: overlay_id = DEBUG_UNIVERSE_GRID_LABELS; break;
    case CMD_TOGGLE_UI_BORDERS:           overlay_id = DEBUG_UI_BORDERS; break;
    case CMD_TOGGLE_ENTITY_AXES:          overlay_id = DEBUG_ENTITY_AXES; break;
    case CMD_TOGGLE_ENTITY_HULL:          overlay_id = DEBUG_ENTITY_HULL; break;
    case CMD_TOGGLE_ENTITY_AABB:          overlay_id = DEBUG_ENTITY_AABB; break;
    case CMD_TOGGLE_ENTITY_CELLS:         overlay_id = DEBUG_ENTITY_CELLS; break;
    case CMD_TOGGLE_COLLISIONS:           overlay_id = DEBUG_COLLISIONS; break;
    case CMD_TOGGLE_ENTITY_NAMES:         overlay_id = DEBUG_ENTITY_NAMES; break;
    default:
        return false; // not a toggle command
    }

    if (out_overlay_id)
    {
        *out_overlay_id = (int)overlay_id;
    }
    return true;
}

void ExecuteCommand(CommandType type, const void *data)
{
    // Debug toggle commands: dispatch via the explicit mapping (no enum-order arithmetic).
    int overlay_id = 0;
    if (CommandSystem_ResolveToggleOverlay(type, &overlay_id))
    {
        ToggleDebug((DebugOverlayId)overlay_id);
        return;
    }

    // Tool-toolbar commands: radio-exclusive toggle of the active tool. Clicking the active tool's
    // button again un-toggles it back to TOOL_NONE; clicking an inactive tool makes it active
    // (which deactivates any other tool by construction).
    if (type == CMD_TOOL_NUDGE)
    {
        UIState_SetActiveTool(UIState_IsToolActive(TOOL_NUDGE) ? TOOL_NONE : TOOL_NUDGE);
        return;
    }
    if (type == CMD_TOOL_CELL_PAINT)
    {
        UIState_SetActiveTool(UIState_IsToolActive(TOOL_CELL_PAINT) ? TOOL_NONE : TOOL_CELL_PAINT);
        return;
    }
    if (type == CMD_TOOL_SPAWN)
    {
        // Radio tool toggle, identical shape to CMD_TOOL_CELL_PAINT: activating replaces the active
        // tool; clicking the active tool again clears it to TOOL_NONE.
        UIState_SetActiveTool(UIState_IsToolActive(TOOL_SPAWN) ? TOOL_NONE : TOOL_SPAWN);
        return;
    }
    if (type == CMD_TOOL_BLAST)
    {
        UIState_SetActiveTool(UIState_IsToolActive(TOOL_BLAST) ? TOOL_NONE : TOOL_BLAST);
        return;
    }
    if (type == CMD_TOOL_MATTER_PAINT)
    {
        UIState_SetActiveTool(UIState_IsToolActive(TOOL_MATTER_PAINT) ? TOOL_NONE : TOOL_MATTER_PAINT);
        return;
    }
    if (type == CMD_TOGGLE_GEOMETRY_EDIT)
    {
        // Independent toggle: flip the geometry-edit flag only. No active-tool change and no
        // overlay interaction, so this sits outside the CMD_TOOL_* radio logic above and outside
        // CommandSystem_ResolveToggleOverlay.
        UIState_ToggleGeometryEdit();
        return;
    }
    if (type == CMD_TOGGLE_TRANSFORM)
    {
        // The transform tool's mode: OFF -> MOVE -> ROTATE -> SCALE -> OFF (independent of the radio tools, as geometry edit).
        TransformGizmo_CycleMode();
        return;
    }
    if (type == CMD_TOGGLE_PLAY)
    {
        // Play mode on the selected body (3D or 2D) (refused, with a status line, without one that can move).
        PlayerSystem_Toggle();
        return;
    }
    // Scene save/load buttons. Save only queues a request for the current slot (SceneIO_CurrentSlot); SceneIO_Service performs it at the safe
    // point after the command drain. Load opens the confirmation dialog first (ScenePrompt_Load), whose LOAD
    // button queues the request. Both report "Not available on Web" in the status text.
    if (type == CMD_SAVE_SCENE)
    {
        SceneIO_RequestSave(SceneIO_CurrentSlot());
        return;
    }
    if (type == CMD_LOAD_SCENE)
    {
        ScenePrompt_Load(SceneIO_CurrentSlot());
        return;
    }
    // The active tile type / spawn prefab are no longer cycled via a command: the consolidated
    // cell-paint / spawn buttons cycle them directly from their mouse-wheel (on_scroll) handlers
    // (Toolbar_ScrollCycleTileType / Toolbar_ScrollCyclePrefab -> UIState_Cycle*/_SetActive*), so
    // the former CMD_CYCLE_TILE_TYPE / CMD_CYCLE_PREFAB commands have been retired.
    
    // Standard deferred commands - convert to Command struct for consistency
    Command cmd = {.type = type};
    if (data)
    {
        switch (type)
        {
        case CMD_CREATE_ENTITY:
            if (data) cmd.data.create_entity = *(const CreateBodyCommand *)data;
            break;
        case CMD_DELETE_ENTITY:
            if (data) cmd.data.delete_entity = *(const EntityId *)data;
            break;
        case CMD_DELETE_WORLD:
            if (data) cmd.data.world_delete_id = *(const EntityId *)data;
            break;
        case CMD_MOVE_ENTITY:
            if (data) cmd.data.move_entity = *(const MoveEntityCommand *)data;
            break;
        case CMD_ATTACH_COMPONENT:
            if (data) cmd.data.attach_component = *(const AttachComponentCommand *)data;
            break;
        case CMD_REMOVE_COMPONENT:
            if (data) cmd.data.remove_component = *(const RemoveComponentCommand *)data;
            break;
        default:
            break;
        }
    }
    
    // Execute the command
    ExecuteCommandInternal(&cmd);
}

// ============================================================================
// Command executors (one per command; dispatched by ExecuteCommandInternal)
// ============================================================================

// Select a body the editor just made, or show why none was made (world/world_spawn.h gives the reason).
static void FinishSpawn(EntityId spawned_id, const char *reason, const char *command_name)
{
    if (spawned_id == INVALID_ENTITY_ID)
    {
        SceneIO_SetStatus(reason ? reason : "Nothing was created");
        LOG_INFO("%s refused: %s\n", command_name, reason ? reason : "nothing was created");
        return;
    }
    UIState_SetSelectedEntityById(spawned_id); // Also selects a 3D body
    LOG_INFO("Processed %s -> spawned id=%d\n", command_name, spawned_id);
}
// Make a 2D body from create params in its 2D world (the root world when the id names none) and select it.
static void Exec_CreateEntity(const Command *c)
{
    const CreateBodyCommand *create = &c->data.create_entity;
    World *world = Universe_GetWorldById(&G_Universe, create->world_id);
    if (!world)
    {
        world = &G_Universe.root_world.base;
    }
    const char *reason = NULL;
    FinishSpawn(WorldSpawn_Body2d(world, &create->params, &reason), reason, "CMD_CREATE_ENTITY");
}



// Place a 3D body and set its motion, waking it (what rested on it wakes through the solver's wake rules).
static void Exec_MoveBody3d(const Command *c)
{
    const MoveBody3dCommand *move = &c->data.move_body3d;
    Body3d *body = World3d_GetBody(move->body_id, NULL);
    if (!body)
    {
        LOG_WARN("CMD_MOVE_BODY3D dropped: id=%d is not a 3D body.\n", move->body_id);
        return;
    }
    body->position = move->position;
    body->orientation = Quaternion_Normalize(move->orientation);
    body->linear_velocity = move->linear_velocity;
    body->angular_velocity = move->angular_velocity;
    Body3d_Wake(body);
}

// Make a catalogue prefab in the world at the point and select it. Refused (with a status line) when the world is gone, the
// prefab is made for the other kind of world or is no longer in the catalogue, or there is no room.
static void Exec_SpawnPrefab(const Command *c)
{
    const SpawnPrefabCommand *spawn = &c->data.spawn_prefab;
    World *world = Universe_GetWorldById(&G_Universe, spawn->world_id);
    const char *reason = world ? NULL : "That world no longer exists";
    const EntityId id =
        world ? WorldSpawn_Prefab(world, Catalogue_FindId(spawn->prefab_id), spawn->point, &reason) : INVALID_ENTITY_ID;
    FinishSpawn(id, reason, "CMD_SPAWN_PREFAB");
}
#define PASTE_SELECT_MAX 256 // Most pasted bodies selected afterwards (more are still pasted)
// Paste the clipboard's copied bodies into a world and select the new ones. Dropped (with a status line) when the world is
// gone, the clipboard holds no copy or nothing in it fits the world's kind (2D entities for a 2D world, 3D bodies for a 3D one).
static void Exec_PasteEntities(const Command *c)
{
    const PasteEntitiesCommand *paste = &c->data.paste_entities;
    World *world = Universe_GetWorldById(&G_Universe, paste->world_id);
    EntityId pasted_ids[PASTE_SELECT_MAX];
    const int pasted = world ? SceneFragment_PasteFromClipboard(world, paste->anchor, pasted_ids, PASTE_SELECT_MAX) : 0;
    if (pasted <= 0)
    {
        SceneIO_SetStatus("Nothing to paste here");
        LOG_WARN("CMD_PASTE_ENTITIES dropped: world %d is gone, or the clipboard holds no copy that fits it.\n", paste->world_id);
        return;
    }
    // The pasted bodies become the selection (the first sets the primary, the rest join it), ready to move or delete.
    const int selected = pasted < PASTE_SELECT_MAX ? pasted : PASTE_SELECT_MAX;
    UIState_SetSelectedEntityById(pasted_ids[0]);
    for (int i = 1; i < selected; i++)
    {
        SelectionSet_Add((TargetRef){.kind = TARGET_KIND_ENTITY, .as.entity = pasted_ids[i]});
    }
    UIState_SyncPrimaryFieldsFromSet();
    char status[48];
    snprintf(status, sizeof status, pasted == 1 ? "Pasted %d body" : "Pasted %d bodies", pasted);
    SceneIO_SetStatus(status);
}
// Delete an entity from whichever world owns it, dropping it from the selection.
static void Exec_DeleteEntity(const Command *c)
{
    EntityId entity_id = c->data.delete_entity;
    // World ids and entity ids share one id space. A world id reaching this path would let
    // World2d_DeregisterBody wipe the world's location record, so refuse it outright.
    if (Universe_GetWorldById(&G_Universe, entity_id) != NULL)
    {
        LOG_WARN("CMD_DELETE_ENTITY dropped: id=%d names a world, not an entity.\n", entity_id);
        return;
    }
    // A 3D body (world3d.h) is removed from its world's bodies.
    if (World3d_RemoveBody(entity_id))
    {
        if (SelectionSet_Remove((TargetRef){ .kind = TARGET_KIND_ENTITY, .as.entity = entity_id }))
        {
            UIState_SyncPrimaryFieldsFromSet();
        }
        LOG_INFO("Processed CMD_DELETE_ENTITY -> deleted 3D body id=%d\n", entity_id);
        return;
    }
    EntityId owner_world_id = INVALID_ENTITY_ID;
    Body2d *entity = Universe_GetBody2d(&G_Universe, entity_id, &owner_world_id);
    World2d *owner_world = Universe_GetWorld2dById(&G_Universe, owner_world_id); // The entity is a 2D one: its world is 2D
    if (!entity || !owner_world)
        return;

    World2d_DeregisterBody(owner_world, entity_id);
    // Drop only the deleted entity from the selection (survivors stay selected and the next
    // member becomes primary). UIState_ClearSelectedEntities would empty the whole set.
    if (SelectionSet_Remove((TargetRef){ .kind = TARGET_KIND_ENTITY, .as.entity = entity_id }) ||
        UIState_GetSelectedEntityId() == entity_id)
    {
        UIState_SyncPrimaryFieldsFromSet();
    }
    LOG_INFO("Processed CMD_DELETE_ENTITY -> deleted id=%d\n", entity_id);
}

// True when deleting the cell is allowed: no entity centre lies inside it (policy B) and it is not
// the last present cell of its world (a world with no cells could never be re-grown). Logs the reason
// when refusing.
static bool CellDeleteAllowed(World *world_base, int cell_index, int lattice_x, int lattice_y, unsigned world_slot)
{
    Space2d *space = &world_base->grid_space.space;
    // Only a 2D world tracks entities by cell; a 3D world has none to block the delete.
    World2d *world = World_As2d(world_base);

    // The cell's occupancy list holds every entity overlapping it; only those whose anchor is inside
    // this cell block the delete. Snapshot the list first (World2d_GetBody runs below and no store
    // pointer is held across calls).
    if (world && cell_index < (int)space->cells.count)
    {
        OccupancyList occupants = CellOccupancy_Get(&world->cell_occupancy, cell_index);
        EntityId occupant_ids[MAX_CELL_OCCUPANCY];
        int occupant_total = occupants.count < MAX_CELL_OCCUPANCY ? occupants.count : MAX_CELL_OCCUPANCY;
        for (int k = 0; k < occupant_total; k++)
            occupant_ids[k] = occupants.ids[k];
        for (int k = 0; k < occupant_total; k++)
        {
            if (occupant_ids[k] < 1)
                continue;
            Body2d *occupant = World2d_GetBody(world, occupant_ids[k]);
            if (occupant && GetIndexFromCoords(space, occupant->anchor_position) == cell_index)
            {
                LOG_INFO("Refused CMD_DELETE_CELL: world #%u lattice=(%d,%d) contains entity id=%d.\n",
                         world_slot, lattice_x, lattice_y, occupant_ids[k]);
                return false;
            }
        }
    }

    // The tight-rect helper reports "nothing would remain" while treating this cell as already absent.
    if (Cell_IsPresent(space, cell_index))
    {
        int tx0, ty0, tx1, ty1;
        if (!WorldGrowth_TightPresentRect((const Cell *)space->cells.items, space->columns, space->rows,
                                          (int)space->grid_origin.x, (int)space->grid_origin.y,
                                          lattice_x, lattice_y, &tx0, &ty0, &tx1, &ty1))
        {
            LOG_INFO("Refused CMD_DELETE_CELL: lattice (%d,%d) is the last present cell of world #%u.\n",
                     lattice_x, lattice_y, world_slot);
            return false;
        }
    }
    return true;
}

// The world and the dense index of the cell at lattice (lattice_x, lattice_y) for an edit named `name` (for the logs):
// NULL when the world is gone or is the root, or (when `adding`) the cell is under a hosted world. An `adding` edit
// outside the grid first grows the world (the drain is the only place growth may happen) and looks the index up again
// against the fresh buffer; *out_index is -1 when the cell is still outside (refused or failed growth, already logged,
// or an edit that does not add). Shared by the cell commands (CMD_ADD_CELL / CMD_DELETE_CELL, CMD_SET_VOLUME_CELL).
static World *PrepareCellEdit(EntityId world_id, int lattice_x, int lattice_y, bool adding, const char *name,
                              int *out_index)
{
    unsigned world_slot = (unsigned)EntityId_GetSlotIndex(world_id); // Matches the UI's world number.
    *out_index = -1;
    World *world = Universe_GetWorldById(&G_Universe, world_id);
    if (!world)
    {
        LOG_WARN("%s dropped: world #%u no longer exists (lattice=%d,%d).\n", name, world_slot, lattice_x, lattice_y);
        return NULL;
    }
    // The root world's cells are not modifiable, whatever tool enqueued the command.
    if (world == &G_Universe.root_world.base)
    {
        LOG_WARN("Refused %s: root world cells cannot be modified (lattice=%d,%d).\n", name, lattice_x, lattice_y);
        return NULL;
    }
    // A cell under a hosted world's footprint cannot be painted or re-typed. Checked before any presence
    // flip, tile re-type or growth so no path can turn a footprint cell present.
    if (adding && Universe_CellIsHosted(&G_Universe, world_id, lattice_x, lattice_y))
    {
        LOG_WARN("Refused %s: cell (%d,%d) of world #%u is under a hosted world.\n", name, lattice_x, lattice_y, world_slot);
        return NULL;
    }
    Space2d *space = &world->grid_space.space;
    int cell_index = Space_IndexFromLattice(space, lattice_x, lattice_y);
    if (cell_index < 0 && adding &&
        Universe_GrowWorldToInclude(&G_Universe, world_id, lattice_x, lattice_y) == WORLD_GROWTH_OK)
    {
        cell_index = Space_IndexFromLattice(space, lattice_x, lattice_y);
        if (cell_index < 0)
        {
            LOG_ERROR("%s: cell (%d,%d) still outside world #%u after growth.\n", name, lattice_x, lattice_y, world_slot);
        }
    }
    *out_index = cell_index;
    return world;
}

// Add (paint) or delete a cell at a lattice coordinate. Everything is resolved at drain time so a
// world deleted earlier in the queue is dropped rather than hitting whichever world was compacted
// into its slot.
static void Exec_CellPresence(const Command *c)
{
    const CellPresenceCommand *cmd = &c->data.cell_presence;
    bool adding = (c->type == CMD_ADD_CELL);
    const char *name = adding ? "CMD_ADD_CELL" : "CMD_DELETE_CELL";
    unsigned world_slot = (unsigned)EntityId_GetSlotIndex(cmd->world_id); // Matches the UI's world number.
    int lattice_x = cmd->lattice_x;
    int lattice_y = cmd->lattice_y;
    int cell_index = -1;
    World *world = PrepareCellEdit(cmd->world_id, lattice_x, lattice_y, adding, name, &cell_index);
    if (!world)
    {
        return;
    }
    Space2d *space = &world->grid_space.space;
    if (cell_index < 0)
    {
        // Refused or failed growth (already logged), or a delete outside the grid: nothing to stamp.
        if (!adding)
        {
            LOG_INFO("Refused CMD_DELETE_CELL: lattice (%d,%d) is outside world #%u.\n", lattice_x, lattice_y, world_slot);
        }
        return;
    }
    if (!adding && !CellDeleteAllowed(world, cell_index, lattice_x, lattice_y, world_slot))
        return;

    // Idempotent presence toggle: true only when the stored bit actually flipped.
    bool presence_changed = Space_SetCellPresent(space, cell_index, adding);

    // Paint re-type is independent of presence_changed: painting an already-present cell leaves the
    // presence bit alone but must still re-type it. DELETE never re-types.
    if (adding && space->cells.items && cell_index < (int)space->cells.count)
    {
        Cell *cell = (Cell *)((char *)space->cells.items + (size_t)cell_index * space->cells.elem_bytes);
        cell->tile_type = cmd->tile_type;
        // Re-derive the type-owned behaviour bits: clear them, then OR in the new type's bits, so
        // repainting a solid tile as a plain one removes solidity. Presence and other bits are untouched.
        CellFlags behaviour = TilePalette_BehaviourForType(cmd->tile_type);
        cell->flags = (cell->flags & ~CELL_TYPE_BEHAVIOUR_MASK) | (behaviour & CELL_TYPE_BEHAVIOUR_MASK);
        Space_NoteCellsChanged(space);
    }

    // A pure re-type leaves occupancy identical, so bounds only need refreshing when presence flipped.
    if (!presence_changed)
        return;

    World_RefreshBoundsFromFrame(world);
    LOG_INFO("Processed %s -> world #%u lattice=(%d,%d)\n", name, world_slot, lattice_x, lattice_y);

    // A delete may leave empty outer rows/columns: shrink the grid to hug the present cells. This
    // invalidates `space`, so nothing may use it afterwards.
    if (!adding)
    {
        Universe_TrimWorldToPresentCells(&G_Universe, cmd->world_id, lattice_x, lattice_y);
    }
}

// Fill or empty one cell of a 3D world's volume. The floor cell under it is resolved (and, filling, made present and
// grown into) as a 2D cell edit is; a layer 0 cell is the 2D cell's SOLID flag and tile (the volume mirrors it), a
// higher one the volume's own cell.
static void Exec_VolumeCell(const Command *c)
{
    const VolumeCellCommand *cmd = &c->data.volume_cell;
    const char *name = "CMD_SET_VOLUME_CELL";
    int cell_index = -1;
    World *world = PrepareCellEdit(cmd->world_id, cmd->lattice_x, cmd->lattice_y, cmd->fill, name, &cell_index);
    World3d *world_3d = World_As3d(world);
    if (!world_3d || cell_index < 0)
    {
        return; // Gone, refused, not 3D, or emptying a cell outside the grid (nothing there)
    }
    if (cmd->layer < 0 || cmd->layer >= world_3d->layers)
    {
        LOG_INFO("Refused %s: layer %d is outside the world's %d layers (raise its Res z).\n", name, cmd->layer,
                 world_3d->layers);
        return;
    }
    Space2d *space = &world->grid_space.space;
    // Filling makes the floor cell under it present (a cell outside the world gets a floor, with the default tile).
    const bool presence_changed = cmd->fill && Space_SetCellPresent(space, cell_index, true);
    Cell *cell = (Cell *)((char *)space->cells.items + (size_t)cell_index * space->cells.elem_bytes);
    if (presence_changed)
    {
        cell->tile_type = 0;
    }
    if (cmd->layer == 0)
    {
        if (cmd->fill)
        {
            cell->tile_type = cmd->tile_type;
            cell->flags |= CELL_FLAG_SOLID;
        }
        else
        {
            cell->flags &= ~CELL_FLAG_SOLID;
        }
        Space_NoteCellsChanged(space);
    }
    else
    {
        World3d_SyncVolume(world_3d); // At the grown size first
        MatterGrid *volume = World3d_Volume(world_3d);
        const int col = cell_index % space->columns;
        const int row = cell_index / space->columns;
        if (volume)
        {
            MatterGrid_SetMaterial(volume, col, row, cmd->layer,
                                   cmd->fill ? World3d_MaterialOfTile(cmd->tile_type) : MATTER_NO_MATERIAL);
        }
    }
    if (presence_changed)
    {
        World_RefreshBoundsFromFrame(world);
    }
}
static void Exec_CreateWorld(void)
{
    EntityId new_world_id = CreateNewWorld(true);
    if (new_world_id != INVALID_ENTITY_ID)
    {
        LOG_INFO("Processed CMD_CREATE_WORLD -> world #%u\n", (unsigned)EntityId_GetSlotIndex(new_world_id));
    }
}

static void Exec_DeleteWorld(const Command *c)
{
    EntityId world_id = c->data.world_delete_id;
    unsigned world_slot = (unsigned)EntityId_GetSlotIndex(world_id);
    if (Universe_DeleteWorld(&G_Universe, world_id))
    {
        // World compaction can invalidate selected entity and cell pointers.
        UIState_SetSelection(NULL, NULL, -1);
        DragInteraction_ClearCapture(DragInteraction_GetContext(DRAG_CONTEXT_GAME));
        LOG_INFO("Processed CMD_DELETE_WORLD -> world #%u\n", world_slot);
    }
    else
    {
        // Already deleted (e.g. a duplicate in the same batch) or never a nested world.
        LOG_WARN("CMD_DELETE_WORLD dropped: world #%u no longer exists.\n", world_slot);
    }
}

// Move a nested world under a new parent (or to the root). Ids are resolved fresh at drain time, and
// Universe_ReparentWorld re-plans the placement, so it is authoritative over the drag preview.
static void Exec_ReparentWorld(const Command *c)
{
    const ReparentWorldCommand *reparent = &c->data.reparent_world;
    unsigned world_slot = (unsigned)EntityId_GetSlotIndex(reparent->world_id);
    unsigned parent_slot = (unsigned)EntityId_GetSlotIndex(reparent->new_parent_id);
    if (!Universe_GetWorldById(&G_Universe, reparent->world_id) ||
        !Universe_GetWorldById(&G_Universe, reparent->new_parent_id))
    {
        LOG_WARN("CMD_REPARENT_WORLD dropped: world #%u or parent #%u no longer exists.\n", world_slot, parent_slot);
    }
    else if (!Universe_ReparentWorld(&G_Universe, reparent->world_id, reparent->new_parent_id, reparent->world_to_root))
    {
        LOG_WARN("CMD_REPARENT_WORLD refused: world #%u cannot be placed in #%u.\n", world_slot, parent_slot);
    }
    else
    {
        LOG_INFO("Processed CMD_REPARENT_WORLD -> world #%u now in #%u\n", world_slot, parent_slot);
    }
}

// Move an entity between worlds. Both world ids are resolved at drain time; a NULL world makes
// World_MoveBody fail, and the failure path still restores the entity's collision role mask.
static void Exec_MoveEntity(const Command *c)
{
    const MoveEntityCommand *move = &c->data.move_entity;
    World *source_world = Universe_GetWorldById(&G_Universe, move->source_world_id);
    World *destination_world = Universe_GetWorldById(&G_Universe, move->destination_world_id);
    if (!source_world || !destination_world)
    {
        LOG_WARN("CMD_MOVE_ENTITY dropped for id=%d: a world no longer exists.\n", move->entity_id);
    }

    // Note whether a world-entity drag has captured this entity. The captured pointer is only safe
    // to read before the move, because the move may invalidate it.
    DragInteractionState *drag = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
    bool drag_follows_entity = drag && drag->has_capture && drag->target_kind == DRAG_TARGET_WORLD_ENTITY &&
                               drag->target && ((Body2d *)drag->target)->id == move->entity_id;
    // Only a 2D body has a collision role mask to restore; a 3D body that becomes an entity keeps its new one.
    Body2d *moving_entity = Universe_GetBody2d(&G_Universe, move->entity_id, NULL);
    const bool was_entity = moving_entity != NULL;
    // A drag cleared its mask while held: put it back BEFORE the move, as a move into a 3D world turns the entity's
    // flags into the body's (the 2D path copies the entity, so restoring first gives the same result there).
    if (moving_entity)
    {
        moving_entity->collision_role_mask = move->original_collision_role_mask;
    }

    // One path for both world kinds: World_MoveBody changes the form across kinds (an entity into a 3D world
    // becomes a body, a body into a 2D world an entity), keeping the id and components.
    EntityId moved_id = World_MoveBody(source_world, destination_world, move->entity_id,
                                                move->destination_parent_id, move->destination_coords);
    if (moved_id == INVALID_ENTITY_ID)
    {
        Body2d *entity = Universe_GetBody2d(&G_Universe, move->entity_id, NULL);
        if (entity)
        {
            entity->collision_role_mask = move->original_collision_role_mask;
        }
        return;
    }

    // Only user drags re-select the moved entity. Automatic moves (e.g. portal teleports) must leave
    // the selection alone, or a teleported projectile would replace the shooter.
    if (move->follow_selection)
    {
        UIState_SetSelectedEntityById(moved_id); // Also selects a 3D body
    }

    // Resolve the moved entity by id so this never depends on the selection.
    Body2d *moved_object = Universe_GetBody2d(&G_Universe, moved_id, NULL);
    if (!moved_object)
    {
        // It became a 3D body: a world-entity drag cannot hold it any more, so the same press carries on as a body drag
        // (as a body dragged out into a 2D world carries on as the new entity's drag). The 2D drag's snapshot named the
        // entity that is gone, so it is dropped rather than restored on release.
        if (drag_follows_entity)
        {
            const Vector2d pointer = drag->pointer_state.current_pos;
            DragInteraction_ClearCapture(drag);
            WorldSystem_ForgetDragSnapshots();
            if (World3d_GetBody(moved_id, NULL))
            {
                UniverseSystem_ContinueDragAsBody(moved_id, pointer);
            }
        }
    }
    else
    {
        if (was_entity)
        {
            moved_object->collision_role_mask = move->original_collision_role_mask;
        }
        if (drag_follows_entity)
        {
            drag->target = moved_object;
            drag->target_anchor = moved_object->anchor_position;
            drag->pointer_state.initial_pos = drag->pointer_state.current_pos;
            drag->pointer_state.previous_pos = drag->pointer_state.current_pos;
        }
    }
    LOG_INFO("Processed CMD_MOVE_ENTITY -> moved id=%d\n", moved_id);
}

// Pointer to the payload the registry expects for a component type, or NULL for types that are not
// attachable through the command queue. Every union member starts at the union's address, so one
// pointer serves all routed types.
static const void *AttachPayload(const EntityComponent *component)
{
    switch (component->type)
    {
    case ENTITY_COMPONENT_ROTOR:
    case ENTITY_COMPONENT_GEAR:
    case ENTITY_COMPONENT_PORTAL:
    case ENTITY_COMPONENT_HEALTH:
    case ENTITY_COMPONENT_DAMAGE:
    case ENTITY_COMPONENT_PROJECTILE:
    case ENTITY_COMPONENT_LAUNCHER:
    case ENTITY_COMPONENT_SPRITE:
    case ENTITY_COMPONENT_EXTRUSION:
    case ENTITY_COMPONENT_LIGHT:
    case ENTITY_COMPONENT_TEXTURES:
    case ENTITY_COMPONENT_AMBIENCE:
    case ENTITY_COMPONENT_SUN:
    case ENTITY_COMPONENT_MESH:
    case ENTITY_COMPONENT_MOTOR:
    case ENTITY_COMPONENT_FLUID:
    case ENTITY_COMPONENT_LABEL:
    case ENTITY_COMPONENT_SUBSTANCE:
        return &component->data;
    default:
        return NULL;
    }
}

static void Exec_AttachComponent(const Command *c)
{
    EntityId entity_id = c->data.attach_component.entity_id;
    EntityComponentType type = c->data.attach_component.component.type;
    const void *payload = AttachPayload(&c->data.attach_component.component);
    if (payload && EntityRegistry_AttachComponent(entity_id, type, payload))
    {
        LOG_INFO("Processed CMD_ATTACH_COMPONENT -> entity_id=%d, type=%d\n", entity_id, type);
        MarkStateManagerRefreshDirty();
    }
}

static void Exec_RemoveComponent(const Command *c)
{
    EntityId entity_id = c->data.remove_component.entity_id;
    EntityComponentType type = c->data.remove_component.component_type;
    if (EntityRegistry_RemoveComponent(entity_id, type))
    {
        LOG_INFO("Processed CMD_REMOVE_COMPONENT -> entity_id=%d, type=%d\n", entity_id, type);
        MarkStateManagerRefreshDirty();
    }
}

/**
 * Internal: Execute a Command struct by dispatching to its executor.
 * Shared by both immediate dispatch (ExecuteCommand) and deferred queue (ProcessCommandQueue).
 */
static void ExecuteCommandInternal(Command *c)
{
    if (!c)
        return;

    switch (c->type)
    {
    case CMD_CREATE_ENTITY:    Exec_CreateEntity(c); break;
    case CMD_DELETE_ENTITY:    Exec_DeleteEntity(c); break;
    case CMD_MOVE_BODY3D:      Exec_MoveBody3d(c); break;
    case CMD_SPAWN_PREFAB: Exec_SpawnPrefab(c); break;
    case CMD_PASTE_ENTITIES:   Exec_PasteEntities(c); break;
    case CMD_ADD_CELL:
    case CMD_DELETE_CELL:      Exec_CellPresence(c); break;
    case CMD_SET_VOLUME_CELL:  Exec_VolumeCell(c); break;
    case CMD_CREATE_WORLD:     Exec_CreateWorld(); break;
    case CMD_DELETE_WORLD:     Exec_DeleteWorld(c); break;
    case CMD_REPARENT_WORLD:   Exec_ReparentWorld(c); break;
    case CMD_MOVE_ENTITY:      Exec_MoveEntity(c); break;
    case CMD_ATTACH_COMPONENT: Exec_AttachComponent(c); break;
    case CMD_REMOVE_COMPONENT: Exec_RemoveComponent(c); break;
    default: break; // Toggle commands etc. are handled before reaching here.
    }
}

// ============================================================================
// Deferred Command Processing
// ============================================================================

void ProcessCommandQueue(void)
{
    while (q_count > 0)
    {
        Command *c = &queue[q_head];
        
        // Execute the command
        ExecuteCommandInternal(c);
        
        // Pop command (always advance exactly once per loop iteration)
        queue[q_head].type = CMD_NONE;
        q_head = (q_head + 1) % COMMAND_QUEUE_CAPACITY;
        q_count--;
    }
}

// Enqueue placing a 3D body and setting its motion.
bool EnqueueMoveBody3d(const MoveBody3dCommand *move)
{
    if (!move || move->body_id == INVALID_ENTITY_ID)
    {
        return false;
    }
    return EnqueueCommandWithQueueLog(CMD_MOVE_BODY3D, move, sizeof(*move), "CMD_MOVE_BODY3D");
}
// Enqueue pasting the clipboard's copied bodies into a world (validated at drain time).
bool EnqueuePasteEntities(EntityId world_id, Vector2d anchor)
{
    if (world_id == INVALID_ENTITY_ID)
    {
        return false;
    }
    PasteEntitiesCommand payload = {.world_id = world_id, .anchor = anchor};
    return EnqueueCommandWithQueueLog(CMD_PASTE_ENTITIES, &payload, sizeof(payload), "CMD_PASTE_ENTITIES");
}
// Enqueue standing a catalogue body prefab on a 3D world's floor (validated at drain time).
bool EnqueueSpawnPrefab(EntityId world_id, const char *prefab_id, Vector2d point)
{
    if (world_id == INVALID_ENTITY_ID || !prefab_id || prefab_id[0] == '\0')
    {
        return false;
    }
    SpawnPrefabCommand payload = {.world_id = world_id, .point = point};
    snprintf(payload.prefab_id, sizeof payload.prefab_id, "%s", prefab_id);
    return EnqueueCommandWithQueueLog(CMD_SPAWN_PREFAB, &payload, sizeof(payload), "CMD_SPAWN_PREFAB");
}
