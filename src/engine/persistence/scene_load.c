/**********************************************************************************************
 *
 * SCENE LOAD
 *
 * Loads a scene file written by SceneIO_SaveFile. The flow is split into phases so a bad file can
 * never damage the live scene:
 *
 *   A  Parse and validate the whole file. Nothing live is touched; failure returns here.
 *   C  Drop transient input and UI selection, then Universe_Reset (point of no return).
 *   D  Apply the root, create every nested world, and allocate a live id for every saved id
 *      (new_id_of_sid), so any cross reference can be remapped while entities are built.
 *   E  Build every entity (scene_entity_codec.c) and register it in its world.
 *   F  Patch world parents, rebind the world tree, rebuild spatial maps, seed the sleep records,
 *      find each world's camera marker and restore the camera.
 *   G  Free the document and report.
 *   B  (runs between A and C) When rollback is allowed, serialise the live scene to memory. A failure
 *      after C loads that snapshot back; if there is none, or it fails too, the universe is reset to a
 *      fresh empty root.
 *
 * SLEEPING ENTITIES MUST STAY ASLEEP. The wake rules read ContactPersist records, and several
 * engine paths wake bodies, so NONE of the following may be reachable from this file or from the
 * codecs it calls:
 *     Newtonoid_Wake, Newtonoid_WakeQuiet, Newtonoid_HoldSleep, World2d_AddBody, World_MoveBody,
 *     EntityFactory_*, EntityRegistry_AttachToPendingEntity, Newtonoid_ConfigureMetadata,
 *     Universe_GrowWorldToInclude, Universe_TrimWorldToPresentCells,
 *     Universe_ValidateHostedPlacement (with check_entities), RestoreDraggedEntitiesMotion,
 *     PanelShared_ApplyFlagToTarget, and ContactPersist_NoteGone (except the replay of the saved
 *     noted_gone list in SceneEntityCodec_SeedSleepState).
 * Registration uses World2d_AddBodyRestore (no quiet wake) and the sleep records are re-created
 * from the saved sleep_pairs. The loader never relocates, clamps or re-seeds anything.
 *
 **********************************************************************************************/

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "raylib.h"
#include "camera/camera.h"
#include "common/common.h"
#include "entities/entity_registry.h"
#include "filesystem/filesystem.h"
#include "memory/cmemory.h"
#include "persistence/scene_internal.h"
#include "persistence/scene_io.h"
#include "system/systems.h"
#include "system/ui/popup_menu.h"
#include "system/ui/state_manager_system.h"
#include "system/ui_system.h"
#include "system/universe_system.h"
#include "world/universe.h"
#include "world/world2d_internal.h"
#include "world/world3d.h" // World3d_GetBody (a built 3D body)

//----------------------------------------------------------------------------------
// Context helpers
//----------------------------------------------------------------------------------

// Record a recoverable problem: counted and logged, unless validation is running (the rebuild parses the same
// records again and reports them then, so each problem is counted once).
void SceneLoad_Warn(SceneLoadCtx *ctx, const char *fmt, ...)
{
    if (ctx->quiet)
    {
        return;
    }
    char text[160];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    ctx->warnings++;
    LOG_WARN("Scene load: %s\n", text);
}

// Record the first hard failure and return false so validators can `return SceneLoad_Fail(...)`.
bool SceneLoad_Fail(SceneLoadCtx *ctx, const char *fmt, ...)
{
    if (ctx->error[0] == '\0')
    {
        va_list args;
        va_start(args, fmt);
        vsnprintf(ctx->error, sizeof ctx->error, fmt, args);
        va_end(args);
    }
    return false;
}

// Live id for a saved id (INVALID_ENTITY_ID for 0, out of range, or an entity that failed to load).
EntityId SceneLoad_IdOfSid(const SceneLoadCtx *ctx, int sid)
{
    if (!ctx->new_id_of_sid || sid <= 0 || sid > SCENE_MAX_SID)
    {
        return INVALID_ENTITY_ID;
    }
    return ctx->new_id_of_sid[sid];
}

//----------------------------------------------------------------------------------
// Phase A: validation
//----------------------------------------------------------------------------------

// Validate the optional camera object (numbers only; values are clamped when applied).
static bool SceneLoad_ValidateCamera(SceneLoadCtx *ctx, const cJSON *camera)
{
    if (!camera)
    {
        return true;
    }
    Vector2d focus = {0};
    float value = 0.0f;
    bool ok = cJSON_IsObject(camera) && SceneJson_Vec2(camera, "focus", &focus, focus) &&
              SceneJson_Float(camera, "zoom", &value, 1.0f) && SceneJson_Float(camera, "rotation", &value, 0.0f) &&
              SceneJson_Float(camera, "tilt", &value, 0.0f) && SceneJson_Float(camera, "distance", &value, 0.0f);
    return ok ? true : SceneLoad_Fail(ctx, "The camera section is invalid");
}

// Index of the world with saved id `sid` in ctx->world_sid, or -1.
static int SceneLoad_WorldIndexOfSid(const SceneLoadCtx *ctx, int sid)
{
    for (int i = 0; i < ctx->world_total; i++)
    {
        if (ctx->world_sid[i] == sid)
        {
            return i;
        }
    }
    return -1;
}

// Check each nested world's parent: it must be another world of the file and the chain must reach the root within
// the allowed depth (this also rejects cycles).
static bool SceneLoad_ValidateHierarchy(SceneLoadCtx *ctx)
{
    for (int i = 1; i < ctx->world_total; i++)
    {
        int current = i;
        int depth = 0;
        while (current != 0)
        {
            int parent_sid = 1;
            SceneJson_Int(ctx->world_json[current], "parent", &parent_sid, ctx->world_sid[0], 0, SCENE_MAX_SID);
            if (parent_sid == 0 || parent_sid == ctx->world_sid[current])
            {
                parent_sid = ctx->world_sid[0]; // An unresolved parent reads as the root (as the writer does).
            }
            int parent_index = SceneLoad_WorldIndexOfSid(ctx, parent_sid);
            if (parent_index < 0)
            {
                return SceneLoad_Fail(ctx, "World %d names a parent that is not a world", ctx->world_sid[current]);
            }
            current = parent_index;
            if (++depth > UNIVERSE_MAX_WORLD_DEPTH)
            {
                return SceneLoad_Fail(ctx, "World %d is nested too deeply or in a cycle", ctx->world_sid[i]);
            }
        }
    }
    return true;
}

// Phase A: validate the entire document. No live state is read except the root grid size, and none is changed.
static bool SceneLoad_Validate(SceneLoadCtx *ctx)
{
    int version = 0;
    if (!cJSON_IsObject(ctx->root) || !SceneJson_Item(ctx->root, "schema_version") ||
        !SceneJson_Int(ctx->root, "schema_version", &version, 0, 0, 1000000))
    {
        return SceneLoad_Fail(ctx, "This is not a scene file");
    }
    if (version > SCENE_SCHEMA_CURRENT)
    {
        return SceneLoad_Fail(ctx, "Saved by a newer version (schema %d)", version);
    }
    if (version < SCENE_SCHEMA_MIN)
    {
        return SceneLoad_Fail(ctx, "Unsupported schema version %d", version);
    }
    // An older (but supported) file is upgraded in memory to the current layout before anything else reads it.
    if (version < SCENE_SCHEMA_CURRENT && !SceneMigrate(ctx, ctx->root, version))
    {
        return false;
    }
    if (!SceneLoad_ValidateCamera(ctx, SceneJson_Item(ctx->root, "camera")))
    {
        return false;
    }

    const cJSON *worlds = SceneJson_Item(ctx->root, "worlds");
    int world_total = cJSON_IsArray(worlds) ? cJSON_GetArraySize(worlds) : 0;
    if (world_total < 1 || world_total > UNIVERSE_MAX_WORLDS + 1)
    {
        return SceneLoad_Fail(ctx, "The file holds %d worlds (1 to %d expected)", world_total, UNIVERSE_MAX_WORLDS + 1);
    }
    ctx->world_total = world_total;
    for (int i = 0; i < world_total; i++)
    {
        ctx->world_json[i] = cJSON_GetArrayItem(worlds, i);
        if (!SceneWorldCodec_Validate(ctx, ctx->world_json[i], i == 0))
        {
            return false;
        }
        // Validate registered the world's sid; read it back for the hierarchy check.
        int sid = 0;
        SceneJson_Int(ctx->world_json[i], "sid", &sid, 0, 1, SCENE_MAX_SID);
        ctx->world_sid[i] = sid;
    }
    return SceneLoad_ValidateHierarchy(ctx);
}

//----------------------------------------------------------------------------------
// Phases D to F
//----------------------------------------------------------------------------------

// Restore the camera from the file, clamped to the ranges the camera UI allows. Missing values keep the current view.
static void SceneLoad_RestoreCamera(SceneLoadCtx *ctx)
{
    const cJSON *json = SceneJson_Item(ctx->root, "camera");
    if (!json)
    {
        return;
    }
    Camera2d camera = {0};
    UniverseSystem_GetCameraState(&camera); // Current values are the fallbacks.
    SceneJson_Vec2(json, "focus", &camera.source_focus_coords, camera.source_focus_coords);
    SceneJson_Float(json, "zoom", &camera.zoom, camera.zoom);
    SceneJson_Float(json, "rotation", &camera.rotation, camera.rotation);
    SceneJson_Float(json, "tilt", &camera.tilt, camera.tilt);
    SceneJson_Float(json, "distance", &camera.distance, camera.distance);

    if (!(camera.zoom > 0.0f))
    {
        camera.zoom = 1.0f;
    }
    // SetCameraState writes tilt and distance directly, so apply the same limits Controller_SetTilt/SetDistance use.
    camera.tilt = fminf(fmaxf(camera.tilt, 0.0f), CAMERA_MAX_TILT);
    if (camera.distance > 0.0f)
    {
        camera.distance = fminf(fmaxf(camera.distance, CAMERA_MIN_DISTANCE), CAMERA_MAX_DISTANCE);
    }
    UniverseSystem_SetCameraState(&camera);
}

// Phase C: drop everything that holds ids or pointers into the old scene, then destroy it.
static void SceneLoad_ResetLiveScene(void)
{
    // Pointer-bearing drag snapshots are cleared WITHOUT restoring (restoring would wake bodies through stale pointers).
    WorldSystem_ResetTransientState();
    Universe_ResetTransientInput();
    // Selection holds entity ids and cell pointers; clear the set and the single-valued mirrors.
    UIState_SetSelection(NULL, NULL, -1);
    SelectionSet_Clear();
    UIState_SyncPrimaryFieldsFromSet();
    HidePopupMenu();
    MarkStateManagerRefreshDirty();
    // Storage release only: no delete-world command path, no entity transfers, no wakes (Universe_Reset).
    Universe_Reset(&G_Universe);
}

// Phase D: apply the root, create the nested worlds and allocate a live id for every saved entity.
static bool SceneLoad_CreateWorldsAndIds(SceneLoadCtx *ctx)
{
    World *root = &G_Universe.root_world.base;
    ctx->world_live[0] = root;
    ctx->new_id_of_sid[ctx->world_sid[0]] = root->grid_space.object.id;
    SceneWorldCodec_ApplyRoot(ctx, ctx->world_json[0], root);

    for (int i = 1; i < ctx->world_total; i++)
    {
        World *world = NULL;
        if (!SceneWorldCodec_Create(ctx, ctx->world_json[i], &world))
        {
            return false;
        }
        ctx->world_live[i] = world;
        ctx->new_id_of_sid[ctx->world_sid[i]] = world->grid_space.object.id;
    }

    // Ids for every entity up front, so a reference between entities of different worlds can be remapped while the
    // first of them is built.
    for (int i = 0; i < ctx->world_total; i++)
    {
        const cJSON *entry = NULL;
        // A world's entities, then (a 3D world) its bodies: one id each.
        for (int list = 0; list < 2; list++)
        {
            cJSON_ArrayForEach(entry, SceneJson_Item(ctx->world_json[i], list == 0 ? "entities" : "bodies"))
            {
                int sid = 0;
                SceneJson_Int(entry, "sid", &sid, 0, 1, SCENE_MAX_SID); // Validated in phase A.
                EntityId id = EntityRegistry_AllocateId();
                if (id == INVALID_ENTITY_ID)
                {
                    return SceneLoad_Fail(ctx, "The entity registry is full");
                }
                ctx->new_id_of_sid[sid] = id;
            }
        }
    }
    return true;
}

// Failure clean-up: release every id phase D allocated for an entity that was never built. An id that is allocated
// but has no registry location was never registered (built entities have one, and Universe_Reset releases those
// with their world), so it would otherwise stay allocated for the rest of the session. Safe to call at any point
// after phase C, including when phase D stopped half way (ids not yet allocated read as INVALID).
static void SceneLoad_ReleaseUnbuiltIds(SceneLoadCtx *ctx)
{
    int released = 0;
    for (int i = 0; i < ctx->world_total; i++)
    {
        const cJSON *entry = NULL;
        // Entities and (a 3D world) bodies; a built body is found by World3d_GetBody, not EntityRegistry_GetEntity.
        for (int list = 0; list < 2; list++)
        {
            cJSON_ArrayForEach(entry, SceneJson_Item(ctx->world_json[i], list == 0 ? "entities" : "bodies"))
            {
                int sid = 0;
                SceneJson_Int(entry, "sid", &sid, 0, 1, SCENE_MAX_SID);
                EntityId id = SceneLoad_IdOfSid(ctx, sid);
                if (id != INVALID_ENTITY_ID && EntityRegistry_IsIdActive(id) && !EntityRegistry_GetEntity(id) &&
                    !World3d_GetBody(id, NULL))
                {
                    EntityRegistry_ReleaseId(id);
                    ctx->new_id_of_sid[sid] = INVALID_ENTITY_ID;
                    released++;
                }
            }
        }
    }
    if (released > 0)
    {
        LOG_WARN("Scene load: released %d ids of entities that were never built\n", released);
    }
}

// Phase E: build and register every entity. A single failure is a warning, never a load failure.
static bool SceneLoad_BuildEntities(SceneLoadCtx *ctx)
{
    SceneEntityRecord *record = (SceneEntityRecord *)TryAllocateBytes(sizeof(SceneEntityRecord));
    if (!record)
    {
        return SceneLoad_Fail(ctx, "Out of memory while building entities");
    }

    for (int i = 0; i < ctx->world_total; i++)
    {
        World *world = ctx->world_live[i];
        World2d *world_2d = World_As2d(world); // NULL for a 3D world, which takes no 2D entities
        const cJSON *entry = NULL;
        cJSON_ArrayForEach(entry, SceneJson_Item(ctx->world_json[i], "entities"))
        {
            if (!SceneEntityCodec_Parse(ctx, entry, record))
            {
                continue; // Validated in phase A, so this is not expected; skip the entity.
            }
            if (record->sleeping)
            {
                ctx->sleeping_in_file++; // The audit's "saved" figure.
            }
            EntityId id = SceneLoad_IdOfSid(ctx, record->sid);
            // A parent that is missing or did not load falls back to the owning world, which is also the normal parent.
            EntityId parent_id = SceneLoad_IdOfSid(ctx, record->parent_sid);
            if (parent_id == INVALID_ENTITY_ID || record->parent_sid == record->sid)
            {
                parent_id = world->grid_space.object.id;
            }
            if (!world_2d && id != INVALID_ENTITY_ID)
            {
                EntityRegistry_ReleaseId(id); // A 2D entity cannot enter a 3D world (the build would be refused)
            }
            if (world_2d && SceneEntityCodec_Build(ctx, world_2d, parent_id, id, record))
            {
                ctx->entity_loaded++;
            }
            else
            {
                ctx->entity_failed++;
                ctx->new_id_of_sid[record->sid] = INVALID_ENTITY_ID; // Build released the id.
            }
        }
        SceneBody3dCodec_Build(ctx, World_As3d(world), ctx->world_json[i]); // A 3D world's bodies (nothing for a 2D world)
    }
    Deallocate((void **)&record, sizeof(SceneEntityRecord));
    return true;
}

// Warn (once per world) about sleepers whose centre sits in an absent cell or outside the grid. The loader never
// relocates anything, so these will wake on the first tick exactly as they would have in play (the absent-cell
// recovery and container clamp both wake the body they move). Read only.
static void SceneLoad_CheckSleeperPlacement(SceneLoadCtx *ctx, World *world)
{
    int misplaced = 0;
    const LArray *world_entities = World_Entities2d(world); // A 3D world holds no 2D entities
    for (int i = 0; i < world_entities->count; i++)
    {
        const Newtonoid2d *entity = (const Newtonoid2d *)LArray_Get((LArray *)world_entities, i);
        if (!entity || !(entity->status_flags & ENTITY_STATUS_FLAG_SLEEPING) ||
            entity->parent_id != world->grid_space.object.id)
        {
            continue; // Awake, or an attached child that rides its parent.
        }
        int cell_index = GetIndexFromCoords(&world->grid_space.space, entity->anchor_position);
        if (cell_index < 0 || !Cell_IsPresent(&world->grid_space.space, cell_index))
        {
            misplaced++;
        }
    }
    if (misplaced > 0)
    {
        SceneLoad_Warn(ctx, "%d sleeping entities sit in an absent cell or outside the grid and will wake", misplaced);
    }
}

// Phase F: link the worlds, rebuild derived state and seed the sleep records.
static void SceneLoad_FinishWorlds(SceneLoadCtx *ctx)
{
    // Parent links: a world hosted in another world names it; everything else hangs off the root.
    for (int i = 1; i < ctx->world_total; i++)
    {
        int parent_sid = ctx->world_sid[0];
        SceneJson_Int(ctx->world_json[i], "parent", &parent_sid, parent_sid, 0, SCENE_MAX_SID);
        EntityId parent_id = SceneLoad_IdOfSid(ctx, parent_sid);
        ctx->world_live[i]->grid_space.object.parent_id =
            parent_id != INVALID_ENTITY_ID ? parent_id : G_Universe.root_world.base.grid_space.object.id;
    }
    Universe_RebindSubtree(&G_Universe, G_Universe.root_world.base.grid_space.object.id);

    for (int i = 0; i < ctx->world_total; i++)
    {
        World *world = ctx->world_live[i];
        if (i > 0)
        {
            World_RefreshBoundsFromFrame(world);
        }
        // Occupancy only (no wake): the tick rebuilds it anyway, but the first frame's picking reads it.
        World2d *world_2d = World_As2d(world); // The spatial map and the entities are the 2D engine's
        if (world_2d)
        {
            RefreshWorldSpatialMap(world_2d);
        }
        SceneLoad_CheckSleeperPlacement(ctx, world);

        // The world's camera marker is its camera-role entity (the writer saves it like any other entity).
        world->camera_marker_id = INVALID_ENTITY_ID;
        const LArray *world_entities = World_Entities2d(world);
        for (int k = 0; k < world_entities->count; k++)
        {
            const Newtonoid2d *entity = (const Newtonoid2d *)LArray_Get((LArray *)world_entities, k);
            if (entity && (entity->roles & ENTITY_ROLE_CAMERA))
            {
                world->camera_marker_id = entity->id;
                break;
            }
        }

        if (world_2d)
        {
            SceneEntityCodec_SeedSleepState(ctx, world_2d, ctx->world_json[i]);
        }
    }
    SceneLoad_RestoreCamera(ctx);
}

//----------------------------------------------------------------------------------
// Public entry point
//----------------------------------------------------------------------------------

// Figures of the most recent successful load (for the sleeper audit and the self-check).
static SceneLoadStats s_last_stats = {0};

// Figures of the last load (zeroed before any load).
SceneLoadStats SceneLoad_GetLastStats(void)
{
    return s_last_stats;
}

// Load the scene in `path`, replacing the live scene. A file that fails validation leaves the scene untouched.
SceneIOResult SceneIO_LoadFile(const char *path)
{
    SceneIOResult result = {0};

    if (!path || !FS_FileExists(path))
    {
        snprintf(result.message, sizeof result.message, "Load failed: no save file found");
        return result;
    }
    char *text = FS_ReadFileText(path);
    if (!text)
    {
        snprintf(result.message, sizeof result.message, "Load failed: cannot read the save file");
        return result;
    }
    result = SceneIO_LoadText(text, true);
    FS_FreeFileText(text);
    return result;
}

// Load a scene from JSON text. Phase A (parse, migrate, validate) never touches the live scene. With
// `allow_rollback` an in-memory snapshot of the live scene is taken just before phase C; if the rebuild then fails
// the snapshot is loaded back (without a further snapshot), and if even that fails the universe is left as a fresh
// empty root rather than half built.
SceneIOResult SceneIO_LoadText(const char *text, bool allow_rollback)
{
    SceneIOResult result = {0};
    double started = GetTime();

    SceneLoadCtx ctx = {0};
    ctx.root = cJSON_Parse(text);

    size_t sid_bytes = sizeof(EntityId) * ((size_t)SCENE_MAX_SID + 1u);
    size_t kind_bytes = sizeof(unsigned char) * ((size_t)SCENE_MAX_SID + 1u);
    ctx.new_id_of_sid = (EntityId *)TryAllocateBytes(sid_bytes);
    ctx.kind_of_sid = (unsigned char *)TryAllocateBytes(kind_bytes);

    if (!ctx.root)
    {
        snprintf(result.message, sizeof result.message, "Load failed: the file is not valid JSON");
    }
    else if (!ctx.new_id_of_sid || !ctx.kind_of_sid)
    {
        snprintf(result.message, sizeof result.message, "Load failed: out of memory");
    }
    else
    {
        // Phase A. The tables start zeroed (kind) and INVALID (ids); validation runs quietly.
        memset(ctx.kind_of_sid, 0, kind_bytes);
        memset(ctx.new_id_of_sid, 0, sid_bytes); // INVALID_ENTITY_ID is 0.
        ctx.quiet = true;
        bool valid = SceneLoad_Validate(&ctx);
        ctx.quiet = false;
        ctx.entity_total = 0;

        if (!valid)
        {
            snprintf(result.message, sizeof result.message, "Load failed: %s", ctx.error);
            LOG_ERROR("%s\n", result.message);
        }
        else
        {
            SceneMigrations_LogUnknownKeys(ctx.root);

            // Phase B: snapshot the live scene so a failure after phase C can be undone.
            SceneMemorySave snapshot = {0};
            if (allow_rollback && !SceneIO_SaveToMemory(&snapshot))
            {
                LOG_WARN("Scene load: no rollback snapshot (%s); continuing without one\n", snapshot.error);
            }

            // Phases C to F. From here the old scene is gone.
            SceneLoad_ResetLiveScene();
            bool built = SceneLoad_CreateWorldsAndIds(&ctx) && SceneLoad_BuildEntities(&ctx);
            if (built)
            {
                SceneLoad_FinishWorlds(&ctx);
                result.ok = true;
                result.warnings = ctx.warnings;
                if (ctx.warnings > 0)
                {
                    snprintf(result.message, sizeof result.message, "Loaded %d entities, %d worlds (%d warnings)",
                             ctx.entity_loaded, ctx.world_total, ctx.warnings);
                }
                else
                {
                    snprintf(result.message, sizeof result.message, "Loaded %d entities, %d worlds", ctx.entity_loaded,
                             ctx.world_total);
                }
                s_last_stats = (SceneLoadStats){.entity_loaded = ctx.entity_loaded,
                                                .sleeping_in_file = ctx.sleeping_in_file,
                                                .sleeping_loaded = ctx.sleeping_loaded,
                                                .pairs_seeded = ctx.pairs_seeded,
                                                .pairs_failed = ctx.pairs_failed};
                LOG_INFO("Scene loaded: %d worlds, %d entities (%d failed, %d sleeping, %d sleep records "
                         "seeded, %d not seeded), %d warnings, %.1f ms\n",
                         ctx.world_total, ctx.entity_loaded, ctx.entity_failed, ctx.sleeping_loaded,
                         ctx.pairs_seeded, ctx.pairs_failed, ctx.warnings, (GetTime() - started) * 1000.0);
            }
            else
            {
                // The old scene is already gone and the universe holds whatever was built so far: put the
                // snapshot back. Without one (or if it fails too) leave a fresh empty root, never a half-built scene.
                SceneLoad_ReleaseUnbuiltIds(&ctx); // Before the rollback allocates its own ids.
                char reason[100]; // Short enough that "Load failed: <reason> (<outcome>)" fits the 160-byte message.
                snprintf(reason, sizeof reason, "%s", ctx.error);
                LOG_ERROR("Scene load failed part-way: %s\n", reason);
                const char *outcome = "scene cleared";
                if (snapshot.text)
                {
                    SceneIOResult restored = SceneIO_LoadText(snapshot.text, false);
                    outcome = restored.ok ? "previous scene restored" : "scene cleared";
                    if (!restored.ok)
                    {
                        Universe_Reset(&G_Universe);
                    }
                }
                else
                {
                    Universe_Reset(&G_Universe);
                }
                snprintf(result.message, sizeof result.message, "Load failed: %s (%s)", reason, outcome);
            }
            SceneIO_FreeMemorySave(&snapshot);
        }
    }

    (void)started; // Only read by LOG_INFO, which is compiled out in release builds.
    if (ctx.root)
    {
        cJSON_Delete(ctx.root);
    }
    if (ctx.new_id_of_sid)
    {
        Deallocate((void **)&ctx.new_id_of_sid, sid_bytes);
    }
    if (ctx.kind_of_sid)
    {
        Deallocate((void **)&ctx.kind_of_sid, kind_bytes);
    }
    return result;
}
