#ifndef COMMAND_SYSTEM_H
#define COMMAND_SYSTEM_H

#include "entities/entity_flags.h"
#include "entities/entity_factory.h"
#include "system/systems.h"
#include "physics/body3d.h" // The 3D body types the 3D commands carry
#include "entities/entity_catalogue.h" // CATALOGUE_PREFAB_ID_MAX (CMD_SPAWN_PREFAB)

typedef enum
{
    CMD_NONE = 0,
    CMD_CREATE_ENTITY = 1,   // Make a 2D body from create params in a 2D world (CreateBodyCommand)
    CMD_DELETE_ENTITY = 2,
    CMD_CREATE_WORLD = 3,
    CMD_MOVE_ENTITY = 5,
    CMD_DELETE_WORLD = 6,
    CMD_ATTACH_COMPONENT = 7,
    CMD_REMOVE_COMPONENT = 8,
    CMD_ADD_CELL = 9,
    CMD_DELETE_CELL = 10,
    CMD_REPARENT_WORLD = 11, // Move a world (and its subtree) under another world or the root (drag to nest / un-nest)
    CMD_MOVE_BODY3D = 13,    // Place a 3D body and set its motion (MoveBody3dCommand). Deleting one is CMD_DELETE_ENTITY.
    CMD_SPAWN_PREFAB = 14,   // Make a catalogue prefab in the world of its kind at a point (SpawnPrefabCommand)
    CMD_SET_VOLUME_CELL = 15,   // Fill or empty one cell of a 3D world's volume (VolumeCellCommand)
    CMD_PASTE_ENTITIES = 16,    // Paste the clipboard's copied bodies into a world at a point (PasteEntitiesCommand)
    
    // Toggle actions
    CMD_TOGGLE_DEBUG_DASHBOARD = 100,
    CMD_TOGGLE_VIEWPORT_GRID,
    CMD_TOGGLE_WORLD_GRID,
    CMD_TOGGLE_WORLD_GRID_LABELS,
    CMD_TOGGLE_UNIVERSE_GRID_LABELS,
    CMD_TOGGLE_UI_BORDERS,
    CMD_TOGGLE_ENTITY_AXES,
    CMD_TOGGLE_ENTITY_HULL,
    CMD_TOGGLE_ENTITY_AABB,
    CMD_TOGGLE_ENTITY_CELLS, // The matter cells of the selected matter bodies (GIZMO_CELLS)
    CMD_TOGGLE_COLLISIONS,
    CMD_TOGGLE_ENTITY_NAMES,

    // Tool-toolbar actions. These are NOT CMD_TOGGLE_* commands, so they are not intercepted by
    // the CMD_TOGGLE_* -> debug-overlay mapping; each toggles its tool radio-exclusively instead.
    CMD_TOOL_NUDGE = 200,
    CMD_TOOL_CELL_PAINT = 201,   // Radio tool: cell paint. CLICK toggles the tool; the active tile
                                 // type is now cycled by the mouse wheel over this button, not a
                                 // separate command (see Toolbar_ScrollCycleTileType). Gap at 202
                                 // left by the retired CMD_CYCLE_TILE_TYPE is harmless (explicit
                                 // literals, not persisted/index-mapped).
    CMD_TOOL_SPAWN = 203,        // Radio tool: click-to-place the active prefab into the root world.
                                 // The active prefab is now cycled by the mouse wheel over this
                                 // button (Toolbar_ScrollCyclePrefab); gap at 204 left by the
                                 // retired CMD_CYCLE_PREFAB is likewise harmless.

    // Independent geometry-edit toggle. Lives in the tool band (NOT the CMD_TOGGLE_* 100-range)
    // precisely so it is NOT intercepted by CommandSystem_ResolveToggleOverlay: geometry edit mode
    // changes INPUT behaviour (vertex-handle capture), not just an overlay's visibility. Unlike the
    // radio tools it is independent, so ExecuteCommand dispatches it to a simple flag toggle rather
    // than UIState_SetActiveTool. 205 leaves the retired-CMD_CYCLE_PREFAB gap at 204 undisturbed.
    CMD_TOGGLE_GEOMETRY_EDIT = 205,
    // The transform tool (editor/transform_gizmo.h): cycles OFF -> MOVE -> ROTATE -> SCALE -> OFF. Also an input mode, so it sits
    // beside the geometry-edit toggle for the same reason.
    CMD_TOGGLE_TRANSFORM = 206,
    // Play mode (system/player_system.h): possess the selected 3D body. A mode switch, so beside the two above.
    CMD_TOGGLE_PLAY = 207,
    // Radio tool: a click on a 3D body sets off a blast (matter breaks, bodies are thrown). Numbered after the mode
    // toggles because 204 to 207 are taken (every value in this enum must be unique: ExecuteCommand tests them in turn,
    // so a shared value runs the first match).
    CMD_TOOL_BLAST = 208,
    CMD_TOOL_MATTER_PAINT = 209, // Radio tool: paint the selected matter object's cells with the active material.

    // Scene persistence buttons (toolbar file group). Momentary: not CMD_TOGGLE_* (no overlay) and not
    // CMD_TOOL_* (no active-tool change). ExecuteCommand queues a quick-slot save for
    // SceneIO_Service (the safe point after the command drain); load opens a confirmation dialog whose LOAD button
    // queues the load.
    CMD_SAVE_SCENE = 300,
    CMD_LOAD_SCENE = 301,
} CommandType;

typedef struct
{
    EntityId entity_id;
    EntityId source_world_id;      // Stable world ids, resolved at drain time (a deleted world drops the move).
    EntityId destination_world_id;
    EntityId destination_parent_id;
    Vector2d destination_coords;
    EntityRoleFlags original_collision_role_mask;
    bool follow_selection; // True for user drags (re-select the moved entity); false for automatic moves such as portals.
} MoveEntityCommand;

typedef struct
{
    EntityId entity_id;
    EntityComponent component;
} AttachComponentCommand;

typedef struct
{
    EntityId entity_id;
    EntityComponentType component_type;
} RemoveComponentCommand;

// Payload for CMD_ADD_CELL / CMD_DELETE_CELL: identifies a single cell by its owning world and its
// ABSOLUTE lattice coordinate. A dense index would go stale when an earlier command in the same queue
// grows the world (growth can renumber every cell), so the index is resolved at drain time instead.
typedef struct
{
    EntityId world_id; // Owning nested world's id (root is refused before queueing); resolved at drain time.
    int lattice_x;     // Absolute local-space cell column (stable under growth; may be negative).
    int lattice_y;     // Absolute local-space cell row (stable under growth; may be negative).
    int tile_type;     // Tile type to stamp on ADD (paint). Ignored by DELETE. 0 = grid default.
} CellPresenceCommand;
// Payload for CMD_SET_VOLUME_CELL: one cell of a 3D world's volume (world/world3d.h), by its world and ABSOLUTE lattice
// position (as CellPresenceCommand) and its layer. Filling a cell outside the grid grows the world, as painting a 2D
// cell does, and makes the floor cell under it present; a layer 0 cell is the 2D cell's SOLID flag and tile.
typedef struct
{
    EntityId world_id; // A 3D world's id; resolved at drain time.
    int lattice_x;     // Absolute local-space cell column.
    int lattice_y;     // Absolute local-space cell row.
    int layer;         // 0 .. the world's layers - 1.
    int tile_type;     // The tile a filled cell takes (its look). Ignored when emptying.
    bool fill;         // true: the cell holds the tile; false: it is emptied.
} VolumeCellCommand;

// Payload for CMD_REPARENT_WORLD. Ids only (resolved at drain time); the matrix is where the world's local space should
// land in root space, and the handler re-plans the closest valid placement from it.
typedef struct
{
    EntityId world_id;      // World to move (never the root).
    EntityId new_parent_id; // The root id (un-nest) or a world id (nest / move within a host).
    Matrix3x3 world_to_root;
} ReparentWorldCommand;



// Payload for CMD_MOVE_BODY3D: place a 3D body (by id, resolved at drain time) and set its motion; it is woken.
typedef struct
{
    EntityId body_id;
    Vector3d position;
    Quaternion3d orientation;
    Vector3d linear_velocity;
    Vector3d angular_velocity;
} MoveBody3dCommand;
// Payload for CMD_SPAWN_PREFAB: the catalogue prefab (by id, so a catalogue reload cannot leave it stale) to make in the
// world `world_id` at `point` (the world's local x and y; a 3D prefab stands on the floor there). See world/world_spawn.h.
typedef struct
{
    EntityId world_id;
    char prefab_id[CATALOGUE_PREFAB_ID_MAX];
    Vector2d point;
} SpawnPrefabCommand;
// Payload for CMD_CREATE_ENTITY: the 2D body to make and the 2D world (by id, resolved at drain time; an invalid id means
// the root world) to make it in, at params.physics.anchor_position in that world's own frame.
typedef struct
{
    EntityId world_id;
    EntityCreateParams params;
} CreateBodyCommand;

// Payload for CMD_PASTE_ENTITIES: the world (by id, resolved at drain time) to paste the clipboard's bodies into, and the
// point in that world's local frame (x and y) where the copy's anchor lands.
typedef struct
{
    EntityId world_id;
    Vector2d anchor;
} PasteEntitiesCommand;
typedef struct
{
    CommandType type;
    union
    {
        PasteEntitiesCommand paste_entities; // CMD_PASTE_ENTITIES
        MoveBody3dCommand move_body3d;     // CMD_MOVE_BODY3D
        SpawnPrefabCommand spawn_prefab;   // CMD_SPAWN_PREFAB
        CreateBodyCommand create_entity;   // CMD_CREATE_ENTITY
        EntityId delete_entity;
        EntityId world_delete_id;
        MoveEntityCommand move_entity;
        AttachComponentCommand attach_component;
        RemoveComponentCommand remove_component;
        CellPresenceCommand cell_presence;   // CMD_ADD_CELL / CMD_DELETE_CELL
        VolumeCellCommand volume_cell;       // CMD_SET_VOLUME_CELL
        ReparentWorldCommand reparent_world; // CMD_REPARENT_WORLD
    } data;
} Command;

void InitCommandSystem(void);

// Resolve command name strings to CommandType codes.
// Returns 0 (CMD_NONE) if the command string is not recognised.
int CommandSystem_ResolveString(const char *cmd_string);

// Map a CMD_TOGGLE_* command code to its debug-overlay id via an EXPLICIT per-command mapping
// (no reliance on CMD_TOGGLE_* and DebugOverlayId sharing enum order). The overlay id is returned
// as a plain int so this header stays free of the debug-overlay type; the caller casts to
// DebugOverlayId at the dispatch point. Returns true and writes *out_overlay_id for a toggle
// command; returns false (and leaves *out_overlay_id untouched) for any non-toggle command.
bool CommandSystem_ResolveToggleOverlay(CommandType type, int *out_overlay_id);

// Execute a command immediately (synchronous)
void ExecuteCommand(CommandType type, const void *data);

// Enqueue a command for deferred processing (next frame)
// Enqueue making the 2D body `params` describes in the world `world_id` (INVALID_ENTITY_ID: the root world), at
// params->physics.anchor_position in that world's frame. Refused at drain time, with a status line, by a 3D world.
bool EnqueueCreateBody2d(EntityId world_id, const EntityCreateParams *params);
bool EnqueueDeleteEntity(EntityId entity_id);
bool EnqueueCreateWorld(void);
// Enqueue deleting a nested world by id. Refuses INVALID_ENTITY_ID and the root world's id.
bool EnqueueDeleteWorld(EntityId world_id);
// Enqueue moving a nested world under `new_parent_id` (the root id or a world id), landing at `world_to_root` or the
// closest valid position. Refuses INVALID_ENTITY_ID ids and the root world as the moved world.
bool EnqueueReparentWorld(EntityId world_id, EntityId new_parent_id, Matrix3x3 world_to_root);
// Enqueue moving an entity between worlds identified by id. A world that no longer exists at drain time drops the move.
bool EnqueueMoveBody2d(EntityId entity_id, EntityId source_world_id,
                       EntityId destination_world_id, EntityId destination_parent_id,
                       Vector2d destination_coords, EntityRoleFlags original_collision_role_mask,
                       bool follow_selection);
// Enqueue attaching a component to an existing entity.
bool EnqueueAttachComponent(EntityId entity_id, const EntityComponent *component);
// Enqueue detaching a component from an existing entity.
bool EnqueueRemoveComponent(EntityId entity_id, EntityComponentType component_type);
// Enqueue making the catalogue prefab `prefab_id` in the world `world_id` at `point` (the world's local x and y). Refused
// at drain time, with a status line, when the prefab is made for the other kind of world or is gone. False for an invalid
// id or a full queue.
bool EnqueueSpawnPrefab(EntityId world_id, const char *prefab_id, Vector2d point);
// Enqueue pasting the clipboard's copied bodies (scene_fragment.h) into the world `world_id` with the copy's anchor at
// `anchor` (the world's local frame). Dropped at drain time when the clipboard holds no fragment or nothing fits the world.
// False for an invalid id or a full queue.
bool EnqueuePasteEntities(EntityId world_id, Vector2d anchor);
// Commands queued and not yet run (0 right after a drain, unless the drain queued more).
int CommandSystem_PendingCount(void);
// Enqueue placing a 3D body and setting its motion. False for an invalid id or a full queue.
bool EnqueueMoveBody3d(const MoveBody3dCommand *move);
// Enqueue marking a cell PRESENT (add) / ABSENT (delete) by its owning world and lattice coordinate.
// An ADD outside the world's grid grows the world at drain time (see Universe_GrowWorldToInclude).
// EnqueueAddCell also carries the tile_type to stamp on the cell when it is marked present (paint);
// DELETE never reads or resets tile_type.
// The world is identified by id; a world deleted before the drain drops the command (never applied elsewhere).
bool EnqueueAddCell(EntityId world_id, int lattice_x, int lattice_y, int tile_type);
bool EnqueueDeleteCell(EntityId world_id, int lattice_x, int lattice_y);
// Fill (`fill`, with tile `tile_type`) or empty the cell at lattice (lattice_x, lattice_y), layer `layer`, of 3D world
// `world_id`'s volume (CMD_SET_VOLUME_CELL). False when the queue is full.
bool EnqueueSetVolumeCell(EntityId world_id, int lattice_x, int lattice_y, int layer, int tile_type, bool fill);
void ProcessCommandQueue(void);

#endif
