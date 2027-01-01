/**********************************************************************************************
*
SCENE IO INTERNALS
*
Shared types and helpers for scene_io.c, scene_world_codec.c and scene_body2d_codec.c. Not part
of the public API: include persistence/scene_io.h from other modules instead.
*
**********************************************************************************************/
#ifndef SCENE_INTERNAL_H
#define SCENE_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include "entities/entity_id.h"
#include "math/cvectors2d.h"
#include "cJSON.h"
#include "entities/entity_components.h"
#include "math/geometry.h"
#include "persistence/scene_io.h"
#include "persistence/scene_json.h"
#include "physics/body2d.h"
#include "resources/texture_registry.h"
#include "world/universe.h"

//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------

// One saved id. Saved ids ("sid") are dense: root world = 1, nested worlds in Universe.worlds[] order, then the
// entities of each world in objects-array order. A sid of 0 means "none / not saved".
typedef struct SceneSidEntry
{
    EntityId id;                 // Full id (with generation) so a recycled slot never matches a stale entry.
    int sid;                     // Saved id (0 = slot unused).
    int world_sid;               // Owning world's sid (a world's own entry holds its own sid).
    const Body2d *entity;   // The entity (NULL for a world). Stable while the save runs.
} SceneSidEntry;

// State of one save run.
typedef struct SceneWriteCtx
{
    FILE *file;                  // Output stream (the temp file). NULL when writing to memory.
    bool to_memory;              // True: SceneWrite_Printf appends to `buffer` instead of `file`.
    char *buffer;                // Growable NUL-terminated text (memory mode only; owned by the context).
    size_t length;               // Bytes in `buffer`, excluding the terminator.
    size_t capacity;             // Allocated size of `buffer`.
    bool failed;                 // Set by the first failed write or allocation; later writes are skipped.
    bool prefab;                 // Writing a prefab, so references to other objects (projectile) are skipped.
    int warnings;                // Recoverable problems counted for the status text.
    SceneSidEntry *sid_table;    // Indexed by EntityId_GetSlotIndex; ENTITY_ID_INDEX_MASK + 1 entries.
    World *worlds[UNIVERSE_MAX_WORLDS + 1]; // Root first, then nested worlds in array order.
    int world_total;
    int entity_total;            // Saved entities across all worlds.
    int sleeping_total;          // Saved entities that are asleep.
    int sleep_pair_total;        // Saved sleep_pairs records.
    char error[96];              // First hard failure, for the status text.
} SceneWriteCtx;

//----------------------------------------------------------------------------------
// Writer helpers (scene_io.c)
//----------------------------------------------------------------------------------

// printf into the output; the first failure marks the run as failed.
void SceneWrite_Printf(SceneWriteCtx *ctx, const char *fmt, ...);
// `length` bytes of ready text into the output, unformatted (for writers that build long runs of text themselves, such
// as a matter body's cell runs); the first failure marks the run as failed.
void SceneWrite_Text(SceneWriteCtx *ctx, const char *text, size_t length);
// A float with %.9g, which round-trips a float exactly. Non-finite values are written as 0 and counted as a warning.
void SceneWrite_Float(SceneWriteCtx *ctx, float value);
// [x,y] and [r,g,b,a].
void SceneWrite_Vec2(SceneWriteCtx *ctx, Vector2d value);
// [x,y,z].
void SceneWrite_Vec3(SceneWriteCtx *ctx, Vector3d value);
void SceneWrite_Colour(SceneWriteCtx *ctx, ColourRgba value);
// A quoted, escaped JSON string.
void SceneWrite_String(SceneWriteCtx *ctx, const char *text);
// "key":["a","b"] (the key is written by the caller's format; this writes only the array).
void SceneWrite_NameArray(SceneWriteCtx *ctx, const char *const *names, size_t count);
// Record the first hard failure message and mark the run as failed.
void SceneWrite_Fail(SceneWriteCtx *ctx, const char *message);

// The whole scene serialised into memory (rollback snapshot and self-check). Free with SceneIO_FreeMemorySave.
typedef struct SceneMemorySave
{
    char *text;                  // NUL-terminated JSON.
    size_t length;               // Bytes in `text`, excluding the terminator.
    size_t capacity;             // Allocated size of `text` (needed to free it).
    int entity_total;            // Saved entities.
    int sleeping_total;          // Saved sleepers.
    int sleep_pair_total;        // Saved sleep_pairs records.
    char error[96];              // Failure reason when SceneIO_SaveToMemory returns false.
} SceneMemorySave;

// Serialise the live scene to memory with the same writer the file save uses. False on failure (nothing to free).
bool SceneIO_SaveToMemory(SceneMemorySave *out);
// Release a memory save (safe on a zeroed or already-freed one).
void SceneIO_FreeMemorySave(SceneMemorySave *save);

// Saved id of an entity or world id in this run; 0 when the id is invalid, stale or not saved.
int SceneSid_Of(const SceneWriteCtx *ctx, EntityId id);
// Full table entry for an id (NULL when not saved).
const SceneSidEntry *SceneSid_Find(const SceneWriteCtx *ctx, EntityId id);
// Add one id to the table (`sid` from 1; `entity` is NULL for a world or a 3D body). False when the id is invalid or its
// slot is out of range.
bool SceneSid_Add(SceneWriteCtx *ctx, EntityId id, int sid, int world_sid, const Body2d *entity);

//----------------------------------------------------------------------------------
// Codecs
//----------------------------------------------------------------------------------

// True when the entity is written: alive, not a transient collision marker (EFFECT without CAMERA) and with a valid
// vertex count. The sid pass and the writer both use it so they always agree.
bool SceneBody2dCodec_IsSaved(const Body2d *entity);
// Write one entity as a single JSON object on one line (no trailing newline or comma).
void SceneBody2dCodec_Write(SceneWriteCtx *ctx, const Body2d *entity, int sid, int world_sid);
// Write ,"sleep_pairs":[...],"noted_gone":[...] for a world (sorted so repeated saves are byte-identical).
void SceneBody2dCodec_WriteSleepState(SceneWriteCtx *ctx, World *world, int world_sid);

// Write one world object (fields, cells, entities, sleep state) as a JSON object. `is_root` selects "kind".
void SceneWorldCodec_Write(SceneWriteCtx *ctx, World *world, bool is_root);

// Write ,"components":{...} for an entity (nothing when it has none of the serialised components).
void SceneComponentCodec_Write(SceneWriteCtx *ctx, EntityId id);


//----------------------------------------------------------------------------------
// Loading (scene_load.c, scene_world_codec.c, scene_body2d_codec.c, scene_component_codec.c)
//----------------------------------------------------------------------------------

// Largest saved id accepted: every entity plus every world (the writer assigns dense ids from 1).
#define SCENE_MAX_SID (SCENE_MAX_ENTITIES + UNIVERSE_MAX_WORLDS + 1)

// What a saved id names (SceneLoadCtx.kind_of_sid).
enum
{
    SCENE_SID_UNUSED = 0,
    SCENE_SID_WORLD = 1,
    SCENE_SID_ENTITY = 2
};

// State of one load run. Validation (phase A) and the rebuild share it; `quiet` mutes the warning counter while
// validation parses records that the rebuild will parse again, so each problem is counted once.
typedef struct SceneLoadCtx
{
    bool quiet;                         // True during validation: warnings are neither logged nor counted.
    int warnings;                       // Recoverable problems counted for the status text.
    char error[128];                    // First hard failure.
    cJSON *root;                        // Parsed document (owned by the loader).
    int world_total;                    // Worlds in the file (root first).
    const cJSON *world_json[UNIVERSE_MAX_WORLDS + 1];
    int world_sid[UNIVERSE_MAX_WORLDS + 1];
    World *world_live[UNIVERSE_MAX_WORLDS + 1]; // Live worlds created by phase D (same order).
    unsigned char *kind_of_sid;         // SCENE_MAX_SID + 1 entries: SCENE_SID_*.
    EntityId *new_id_of_sid;            // SCENE_MAX_SID + 1 entries: live id of each saved id (INVALID until created).
    int entity_total;                   // Entities in the file.
    int entity_loaded;                  // Entities registered.
    int entity_failed;                  // Entities that could not be registered.
    int sleeping_loaded;                // Registered entities and 3D bodies that are asleep.
    int pairs_seeded;                   // sleep_pairs records re-created.
    int pairs_failed;                   // sleep_pairs records that did not resolve or did not seed.
    int sleeping_in_file;               // Entities and 3D bodies ("sleeping" for both) the file marks asleep (audit "saved" figure).
} SceneLoadCtx;

// Figures of the most recent completed load, for the sleeper audit and the self-check.
typedef struct SceneLoadStats
{
    int entity_loaded;
    int sleeping_in_file;
    int sleeping_loaded;
    int pairs_seeded;
    int pairs_failed;
} SceneLoadStats;

// Figures of the last load (zeroed before any load).
SceneLoadStats SceneLoad_GetLastStats(void);
// Load a scene from JSON text already in memory (SceneIO_LoadFile reads the file and calls this). With
// `allow_rollback` a snapshot is taken first and restored when the load fails after the old scene was released.
SceneIOResult SceneIO_LoadText(const char *text, bool allow_rollback);

// Schema migration (scene_migrations.c). Upgrades a parsed older document to SCENE_SCHEMA_CURRENT in place.
// Returns false (with ctx->error set) when a migration step fails. 1 -> 2 stamps "engine": "2d" on every world; 2 -> 3 moves
// each sun (a LIGHT of type SUN, or a LIGHT carried by a world) onto its world as a "sun" component.
bool SceneMigrate(SceneLoadCtx *ctx, cJSON *root, int from_version);
// Log (debug builds only) every key of the document that this version does not read. Unknown keys are ignored.
void SceneMigrations_LogUnknownKeys(const cJSON *root);

// Record a recoverable problem (counted and logged unless the context is quiet).
void SceneLoad_Warn(SceneLoadCtx *ctx, const char *fmt, ...);
// Record the first hard failure and return false, so a validator can `return SceneLoad_Fail(...)`.
bool SceneLoad_Fail(SceneLoadCtx *ctx, const char *fmt, ...);
// Live id of a saved id (INVALID_ENTITY_ID for 0, out of range or unresolved).
EntityId SceneLoad_IdOfSid(const SceneLoadCtx *ctx, int sid);

// A parsed matter component: the grid's shape and substance, and the saved run lengths (a pointer into the JSON
// document, which outlives the binder; the cells are only decoded into a grid when the component is bound).
typedef struct MatterComponentParams
{
    MatterPalette palette; // The materials' substances ("palette", or the old single "substance" as material 1) and
                           // looks ("looks"; their texture ids are set by the binder from look_paths)
    char look_paths[MATTER_MAX_MATERIALS][TEXTURE_REGISTRY_PATH_MAX]; // Each look's texture path ("" for none)
    float cell_size;
    Vector3d origin;
    int dim_x, dim_y, dim_z;
    const cJSON *runs; // The cells, x fastest: "cells" (material, length) pairs, or the old "runs" (alternating
                       // empty and matter lengths, from empty)
    bool runs_have_materials; // Whether `runs` is the "cells" form
    uint32_t break_count; // MatterComponent.break_count ("breaks"; 0 when absent)
} MatterComponentParams;
// Parsed components of one entity. Cross references hold SAVED ids until SceneComponentCodec_Attach remaps them.
typedef struct SceneComponentSet
{
    unsigned present;                              // Bit (1 << EntityComponentType) per parsed component.
    EntityComponent items[ENTITY_COMPONENT_MAX + 1];
    SpriteComponentParams sprite_params;           // Texture path and placement; the sprite component holds only a handle.
    TexturesComponentParams textures_params;       // Slot texture paths and settings; the component holds only handles.
    MeshComponentParams mesh_params;               // Mesh path and placement; the mesh component holds only a handle.
    MatterComponentParams matter_params;           // Matter grid shape and cells; the component holds only a handle.
} SceneComponentSet;

// Parse the "components" object of an entity (NULL = none). No live state is touched. False when malformed.
bool SceneComponentCodec_Parse(SceneLoadCtx *ctx, const cJSON *components, SceneComponentSet *out);
// Remap saved ids to live ids, build the sprite from its texture path and attach every parsed component to
// `id` through EntityRegistry_AttachComponent. Call BEFORE the entity is registered so no lifecycle hook runs.
void SceneComponentCodec_Attach(SceneLoadCtx *ctx, EntityId id, SceneComponentSet *set);

// One parsed entity: plain data only, so parsing can be repeated for validation without side effects.
typedef struct SceneEntityRecord
{
    int sid;
    int parent_sid;
    ShapeType shape;
    Vector2d position, velocity, acceleration, parent_offset;
    float rotation, angular_velocity, mass, restitution, friction, sleep_timer;
    float z, vz; // Height above the ground and vertical speed (2.5D)
    float gravity_scale; // How strongly both gravities pull the body (1 when absent)
    ColourRgba line_colour, fill_colour;
    float line_width; // Outline width in pixels (OUTLINE_DEFAULT_LINE_WIDTH when absent)
    float emissive;   // Emissive brightness (0, off, when absent)
    EntityRoleFlags roles, collides_with;
    EntityCapabilityFlags capabilities;
    EntityConstraintFlags constraints;
    bool visible, selectable, sleeping, woken;
    int vertex_count;
    Vector2d vertices[MAX_SHAPE_VERTICES];
    bool has_pieces;     // The record carried a "pieces" list (a custom collider); absent = fit from the outline
    Collider2d collider; // Valid when has_pieces
    SceneComponentSet components;
} SceneEntityRecord;

// Parse one entity object. No live state is touched. False (with ctx->error set) when malformed.
bool SceneBody2dCodec_Parse(SceneLoadCtx *ctx, const cJSON *json, SceneEntityRecord *out);
// Build the entity from a parsed record, attach its components and register it in `world` WITHOUT waking it.
// `id` is the pre-allocated live id. Returns false (id released) when it could not be registered.
bool SceneBody2dCodec_Build(SceneLoadCtx *ctx, World2d *world, EntityId parent_id, EntityId id,
                            SceneEntityRecord *record);
// Re-create a world's sleep_pairs / noted_gone persistence records. Call after all of its entities are registered.
void SceneBody2dCodec_SeedSleepState(SceneLoadCtx *ctx, World2d *world, const cJSON *world_json);

// Validate one world object without touching live state: fields, grid, cells and every entity. `is_root` selects
// the stricter root checks. Registers each sid in ctx->kind_of_sid (rejecting duplicates).
bool SceneWorldCodec_Validate(SceneLoadCtx *ctx, const cJSON *world_json, bool is_root);
// Build a nested world (fields, frame, cells; no entities yet) and return it through *out_world. The parent link
// is patched later, once every world exists. False when creation failed.
bool SceneWorldCodec_Create(SceneLoadCtx *ctx, const cJSON *world_json, World **out_world);
// Apply a saved root world onto the freshly reset root (flags, mode, colours, extents, cells).
void SceneWorldCodec_ApplyRoot(SceneLoadCtx *ctx, const cJSON *world_json, World *root);

// 3D bodies (scene_body3d_codec.c). Write: ,"bodies":[...] for a 3D world (nothing for a 2D one). Validate: parse the
// world's bodies without touching live state and register their sids (a 2D world may not list any). Build: make and
// place every body of a 3D world under the ids phase D allocated, components attached first.
void SceneBody3dCodec_Write(SceneWriteCtx *ctx, World3d *world);
bool SceneBody3dCodec_Validate(SceneLoadCtx *ctx, const cJSON *world_json, int world_sid, bool is_3d);
void SceneBody3dCodec_Build(SceneLoadCtx *ctx, World3d *world, const cJSON *world_json);
// Write one 3D body as a single JSON object (the record a world's "bodies" array holds), with `sid` as its saved id.
void SceneBody3dCodec_WriteBody(SceneWriteCtx *ctx, const Body3d *body, int sid);
// Make a COPY of the body described by `record` (a body object as written above) in `world` under the pre-allocated `id`:
// moved by `shift`, awake and at rest, with its components attached (references remap through ctx as in a load). The id
// is released and false returned when the record is malformed or the body could not be placed.
bool SceneBody3dCodec_BuildCopy(SceneLoadCtx *ctx, World3d *world, const cJSON *record, EntityId id, Vector3d shift);

#endif
