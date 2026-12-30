/**********************************************************************************************
 *
 * SCENE IO
 *
 * Orchestration for saving the scene: request flags and the per-frame service point, saved-id
 * assignment, the streaming writer helpers, atomic file replacement and the status text.
 * World / cell encoding lives in scene_world_codec.c and entity encoding in scene_body2d_codec.c.
 *
 * The writer is hand-rolled (fprintf) rather than built from cJSON trees: cJSON prints doubles
 * with at most 17 significant digits of the widened float, which is both bloated and not what we
 * want. "%.9g" round-trips every float exactly, and one entity at a time is streamed to disk so
 * memory stays flat.
 *
 **********************************************************************************************/

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h> // qsort (the listed saves, newest first)
#include <string.h>
#include "raylib.h"
#include "common/common.h"
#include "entities/entity_id.h"
#include "filesystem/filesystem.h"
#include "filesystem/user_data.h" // The save slots live in the shared user data folder
#include "memory/cmemory.h"
#include "persistence/scene_io.h"
#include "persistence/scene_internal.h"
#include "system/systems.h"
#include "system/ui/confirm_dialog.h"
#include "system/universe_system.h"
#include "world/universe.h"
#include "world/world3d.h" // A 3D world's bodies take saved ids

//----------------------------------------------------------------------------------
// Module state
//----------------------------------------------------------------------------------
#define SCENE_SAVE_DIRECTORY "saves" // Inside the user data folder (filesystem/user_data.h)
#define SCENE_PATH_MAX 300            // A save path: the user data folder, then saves/<slot>.json
#define SCENE_MEMORY_SAVE_INITIAL_BYTES 65536u // First size of an in-memory save buffer.
#define SCENE_SLEEPER_AUDIT_FRAMES 120         // Frames after a load before the sleeper audit reads the count.

static bool s_save_requested = false;
static bool s_load_requested = false;
static char s_save_slot[SCENE_SLOT_NAME_MAX] = SCENE_QUICK_SLOT;
static char s_load_slot[SCENE_SLOT_NAME_MAX] = SCENE_QUICK_SLOT;
static char s_current_slot[SCENE_SLOT_NAME_MAX] = SCENE_QUICK_SLOT; // The slot last saved or loaded

static bool s_selfcheck_requested = false;

// One-shot sleeper audit armed by a successful load (see SceneIO_StartSleeperAudit).
static int s_audit_frames_left = 0; // 0 = no audit pending.
static int s_audit_saved = 0;       // Sleepers the file marked as sleeping.
static int s_audit_loaded = 0;      // Sleepers live right after the load.

static char s_status_text[160] = "";
static double s_status_time = 0.0; // GetTime() when the status was set.

//----------------------------------------------------------------------------------
// Status text
//----------------------------------------------------------------------------------

// Replace the status line shown in the info strip and stamp the time it was set.
void SceneIO_SetStatus(const char *text)
{
    snprintf(s_status_text, sizeof s_status_text, "%s", text ? text : "");
    s_status_time = GetTime();
}

// Latest status line, or "" when none. *age_seconds receives the seconds since it was set.
const char *SceneIO_StatusText(float *age_seconds)
{
    if (age_seconds)
    {
        *age_seconds = s_status_text[0] != '\0' ? (float)(GetTime() - s_status_time) : 0.0f;
    }
    return s_status_text;
}

//----------------------------------------------------------------------------------
// Writer helpers
//----------------------------------------------------------------------------------

// Record the first hard failure and stop all further writing.
void SceneWrite_Fail(SceneWriteCtx *ctx, const char *message)
{
    if (!ctx->failed)
    {
        ctx->failed = true;
        snprintf(ctx->error, sizeof ctx->error, "%s", message ? message : "Write failed");
    }
}

// Make room in the memory sink for `extra` more bytes and the closing NUL. Capacity doubles so the repeated small appends
// stay amortised O(1). False (the run marked failed) when memory runs out.
static bool SceneWrite_Reserve(SceneWriteCtx *ctx, size_t extra)
{
    if (ctx->length + extra + 1u <= ctx->capacity)
    {
        return true;
    }
    size_t new_capacity = ctx->capacity > 0 ? ctx->capacity : SCENE_MEMORY_SAVE_INITIAL_BYTES;
    while (new_capacity < ctx->length + extra + 1u)
    {
        new_capacity *= 2u;
    }
    char *grown = (char *)TryAllocateBytes(new_capacity);
    if (!grown)
    {
        SceneWrite_Fail(ctx, "Out of memory");
        return false;
    }
    if (ctx->buffer)
    {
        memcpy(grown, ctx->buffer, ctx->length + 1u);
        Deallocate((void **)&ctx->buffer, ctx->capacity);
    }
    else
    {
        grown[0] = '\0';
    }
    ctx->buffer = grown;
    ctx->capacity = new_capacity;
    return true;
}

void SceneWrite_Text(SceneWriteCtx *ctx, const char *text, size_t length)
{
    if (ctx->failed || (!ctx->file && !ctx->to_memory) || length == 0)
    {
        return;
    }
    if (ctx->to_memory)
    {
        if (SceneWrite_Reserve(ctx, length))
        {
            memcpy(ctx->buffer + ctx->length, text, length);
            ctx->length += length;
            ctx->buffer[ctx->length] = '\0'; // The sink is always a terminated string, as vsnprintf leaves it
        }
        return;
    }
    if (fwrite(text, 1, length, ctx->file) != length)
    {
        SceneWrite_Fail(ctx, "Disk write failed");
    }
}

// printf into the output stream; a negative return marks the run as failed.
void SceneWrite_Printf(SceneWriteCtx *ctx, const char *fmt, ...)
{
    if (ctx->failed || (!ctx->file && !ctx->to_memory))
    {
        return;
    }
    va_list args;
    va_start(args, fmt);
    if (ctx->to_memory)
    {
        // Memory sink. vsnprintf consumes its va_list, so measure on a copy (va_copy), grow the buffer, then format
        // for real.
        va_list measure;
        va_copy(measure, args);
        int needed = vsnprintf(NULL, 0, fmt, measure);
        va_end(measure);
        if (needed < 0)
        {
            SceneWrite_Fail(ctx, "Format error");
        }
        else
        {
            SceneWrite_Reserve(ctx, (size_t)needed);
        }
        if (!ctx->failed)
        {
            vsnprintf(ctx->buffer + ctx->length, (size_t)needed + 1u, fmt, args);
            ctx->length += (size_t)needed;
        }
        va_end(args);
        return;
    }
    int written = vfprintf(ctx->file, fmt, args);
    va_end(args);
    if (written < 0)
    {
        SceneWrite_Fail(ctx, "Disk write failed");
    }
}

// Write a float with %.9g (exact float round trip). JSON has no NaN/Infinity, so those become 0 with a warning.
void SceneWrite_Float(SceneWriteCtx *ctx, float value)
{
    if (!isfinite(value))
    {
        ctx->warnings++;
        value = 0.0f;
    }
    SceneWrite_Printf(ctx, "%.9g", (double)value);
}

// Write a two-component vector as [x,y].
void SceneWrite_Vec2(SceneWriteCtx *ctx, Vector2d value)
{
    SceneWrite_Printf(ctx, "[");
    SceneWrite_Float(ctx, value.x);
    SceneWrite_Printf(ctx, ",");
    SceneWrite_Float(ctx, value.y);
    SceneWrite_Printf(ctx, "]");
}

// Write a vector3 as [x,y,z].
void SceneWrite_Vec3(SceneWriteCtx *ctx, Vector3d value)
{
    SceneWrite_Printf(ctx, "[");
    SceneWrite_Float(ctx, value.x);
    SceneWrite_Printf(ctx, ",");
    SceneWrite_Float(ctx, value.y);
    SceneWrite_Printf(ctx, ",");
    SceneWrite_Float(ctx, value.z);
    SceneWrite_Printf(ctx, "]");
}

// Write a colour as [r,g,b,a].
void SceneWrite_Colour(SceneWriteCtx *ctx, ColourRgba value)
{
    SceneWrite_Printf(ctx, "[%u,%u,%u,%u]", (unsigned)value.r, (unsigned)value.g, (unsigned)value.b, (unsigned)value.a);
}

// Write a quoted JSON string, escaping quotes, backslashes and control characters.
void SceneWrite_String(SceneWriteCtx *ctx, const char *text)
{
    SceneWrite_Printf(ctx, "\"");
    for (const unsigned char *c = (const unsigned char *)(text ? text : ""); *c != '\0'; c++)
    {
        if (*c == '"' || *c == '\\')
        {
            SceneWrite_Printf(ctx, "\\%c", *c);
        }
        else if (*c < 0x20)
        {
            SceneWrite_Printf(ctx, "\\u%04x", (unsigned)*c);
        }
        else
        {
            SceneWrite_Printf(ctx, "%c", *c);
        }
    }
    SceneWrite_Printf(ctx, "\"");
}

// Write an array of name strings: ["a","b"].
void SceneWrite_NameArray(SceneWriteCtx *ctx, const char *const *names, size_t count)
{
    SceneWrite_Printf(ctx, "[");
    for (size_t i = 0; i < count; i++)
    {
        SceneWrite_Printf(ctx, i > 0 ? "," : "");
        SceneWrite_String(ctx, names[i]);
    }
    SceneWrite_Printf(ctx, "]");
}

//----------------------------------------------------------------------------------
// Saved-id table
//----------------------------------------------------------------------------------

// Full table entry for an id, or NULL when the id is invalid, out of range, stale or not saved.
const SceneSidEntry *SceneSid_Find(const SceneWriteCtx *ctx, EntityId id)
{
    if (!ctx->sid_table || id == INVALID_ENTITY_ID)
    {
        return NULL;
    }
    uint32_t slot = EntityId_GetSlotIndex(id);
    if (slot > ENTITY_ID_INDEX_MASK)
    {
        return NULL;
    }
    const SceneSidEntry *entry = &ctx->sid_table[slot];
    // The generation is part of the id, so comparing the full id rejects a recycled slot.
    return (entry->sid != 0 && entry->id == id) ? entry : NULL;
}

// Saved id of an id, or 0 when it is not part of this save.
int SceneSid_Of(const SceneWriteCtx *ctx, EntityId id)
{
    const SceneSidEntry *entry = SceneSid_Find(ctx, id);
    return entry ? entry->sid : 0;
}

// Add one id to the table (declared in scene_internal.h; selection fragments reuse it). Returns false when the slot index
// is out of range.
bool SceneSid_Add(SceneWriteCtx *ctx, EntityId id, int sid, int world_sid, const Body2d *entity)
{
    uint32_t slot = EntityId_GetSlotIndex(id);
    if (id == INVALID_ENTITY_ID || slot > ENTITY_ID_INDEX_MASK)
    {
        return false;
    }
    ctx->sid_table[slot] = (SceneSidEntry){.id = id, .sid = sid, .world_sid = world_sid, .entity = entity};
    return true;
}

// Assign dense saved ids: root = 1, nested worlds in array order, then the saved entities of each world in
// objects-array order. Fills ctx->worlds and the totals. Returns false (with ctx->error set) on any limit breach.
static bool SceneIO_AssignSids(SceneWriteCtx *ctx)
{
    Universe *u = &G_Universe;

    ctx->worlds[0] = &u->root_world.base;
    ctx->world_total = 1;
    for (int i = 0; i < u->world_count && ctx->world_total < UNIVERSE_MAX_WORLDS + 1; i++)
    {
        ctx->worlds[ctx->world_total++] = &u->worlds[i].base;
    }

    // Worlds first (sids 1..world_total) so a world's parent sid is known before its entities are written.
    int next_sid = 1;
    for (int w = 0; w < ctx->world_total; w++)
    {
        World *world = ctx->worlds[w];
        if (!SceneSid_Add(ctx, world->grid_space.object.id, next_sid, next_sid, NULL))
        {
            SceneWrite_Fail(ctx, "A world has an invalid id");
            return false;
        }
        next_sid++;
    }

    // Entities, per world in array order.
    for (int w = 0; w < ctx->world_total; w++)
    {
        World *world = ctx->worlds[w];
        int world_sid = SceneSid_Of(ctx, world->grid_space.object.id);
        const LArray *world_entities = World_Entities2d(world); // A 3D world holds no 2D bodies, only bodies
        for (int i = 0; i < world_entities->count; i++)
        {
            const Body2d *entity = (const Body2d *)LArray_Get((LArray *)world_entities, i);
            if (!entity || !SceneBody2dCodec_IsSaved(entity))
            {
                continue;
            }
            if (ctx->entity_total >= SCENE_MAX_ENTITIES)
            {
                SceneWrite_Fail(ctx, "Too many entities to save");
                return false;
            }
            if (!SceneSid_Add(ctx, entity->id, next_sid, world_sid, entity))
            {
                // An entity with a bad id cannot be referenced by anything; skip it with a warning.
                ctx->warnings++;
                continue;
            }
            next_sid++;
            ctx->entity_total++;
            if (entity->status_flags & ENTITY_STATUS_FLAG_SLEEPING)
            {
                ctx->sleeping_total++;
            }
        }
        // A 3D world's bodies, after its entities, in body order (they share the entities' id space and limit).
        const World3d *bodies = World_AsConst3d(world);
        for (int i = 0; bodies && i < World3d_BodyCount(bodies); i++)
        {
            EntityId id = World3d_Bodies(bodies)[i].id;
            if (id == INVALID_ENTITY_ID)
            {
                continue;
            }
            if (ctx->entity_total >= SCENE_MAX_ENTITIES)
            {
                SceneWrite_Fail(ctx, "Too many entities to save");
                return false;
            }
            if (!SceneSid_Add(ctx, id, next_sid, world_sid, NULL))
            {
                ctx->warnings++;
                continue;
            }
            next_sid++;
            ctx->entity_total++;
        }
    }
    return true;
}

//----------------------------------------------------------------------------------
// Saving
//----------------------------------------------------------------------------------

// Write the header, camera and every world.
static void SceneIO_WriteDocument(SceneWriteCtx *ctx)
{
    Camera2d camera = {0};
    UniverseSystem_GetCameraState(&camera);

    SceneWrite_Printf(ctx, "{\n\"schema_version\":%d,\n", SCENE_SCHEMA_CURRENT);
    SceneWrite_Printf(ctx, "\"meta\":{\"app\":\"raylib-game\",\"world_count\":%d,\"entity_count\":%d},\n",
                      ctx->world_total, ctx->entity_total);

    SceneWrite_Printf(ctx, "\"camera\":{\"focus\":");
    SceneWrite_Vec2(ctx, camera.source_focus_coords);
    SceneWrite_Printf(ctx, ",\"zoom\":");
    SceneWrite_Float(ctx, camera.zoom);
    SceneWrite_Printf(ctx, ",\"rotation\":");
    SceneWrite_Float(ctx, camera.rotation);
    SceneWrite_Printf(ctx, ",\"tilt\":");
    SceneWrite_Float(ctx, camera.tilt);
    SceneWrite_Printf(ctx, ",\"distance\":");
    SceneWrite_Float(ctx, camera.distance);
    SceneWrite_Printf(ctx, "},\n\"worlds\":[\n");

    for (int w = 0; w < ctx->world_total && !ctx->failed; w++)
    {
        SceneWrite_Printf(ctx, w > 0 ? ",\n" : "");
        SceneWorldCodec_Write(ctx, ctx->worlds[w], w == 0);
    }
    SceneWrite_Printf(ctx, "\n]\n}\n");
}

// Create the directory part of `path` (one level, e.g. "saves" for "saves/quicksave.json").
static void SceneIO_EnsureParentDirectory(const char *path)
{
    char directory[260];
    snprintf(directory, sizeof directory, "%s", path);
    char *slash = strrchr(directory, '/');
    if (!slash)
    {
        slash = strrchr(directory, '\\');
    }
    if (slash)
    {
        *slash = '\0';
        FS_MakeDirectory(directory);
    }
}

// Write the current scene to `path`. The file is written to "<path>.tmp", flushed to disk, then swapped in with
// FS_ReplaceFile (one OS replace call that keeps the old save as "<path>.bak"). A failure at any step leaves the
// previous save intact and is reported in the result message.
SceneIOResult SceneIO_SaveFile(const char *path)
{
    SceneIOResult result = {0};
    double started = GetTime();

    if (!path || path[0] == '\0')
    {
        snprintf(result.message, sizeof result.message, "Save failed: no path");
        return result;
    }

    SceneWriteCtx ctx = {0};
    ctx.sid_table = (SceneSidEntry *)TryAllocateBytes(sizeof(SceneSidEntry) * ((size_t)ENTITY_ID_INDEX_MASK + 1u));
    if (!ctx.sid_table)
    {
        snprintf(result.message, sizeof result.message, "Save failed: out of memory");
        return result;
    }

    char tmp_path[SCENE_PATH_MAX + 8];
    snprintf(tmp_path, sizeof tmp_path, "%s.tmp", path);
    bool tmp_created = false;

    if (SceneIO_AssignSids(&ctx))
    {
        SceneIO_EnsureParentDirectory(path);
        ctx.file = fopen(tmp_path, "wb");
        if (!ctx.file)
        {
            SceneWrite_Fail(&ctx, "Cannot create the save file");
        }
        else
        {
            tmp_created = true;
            SceneIO_WriteDocument(&ctx);
            // ferror catches earlier write errors; FS_FlushToDisk drains the C buffer and forces the data onto
            // the disk, so the replace below can never publish a file whose bytes are still only in cache.
            if (ferror(ctx.file) || !FS_FlushToDisk(ctx.file))
            {
                SceneWrite_Fail(&ctx, "Disk write failed");
            }
            if (fclose(ctx.file) != 0)
            {
                SceneWrite_Fail(&ctx, "Disk write failed");
            }
            ctx.file = NULL;
        }
    }

    if (!ctx.failed && !FS_ReplaceFile(tmp_path, path))
    {
        SceneWrite_Fail(&ctx, "Cannot replace the save file");
    }

    if (ctx.failed)
    {
        if (tmp_created)
        {
            remove(tmp_path); // The previous save (if any) is untouched.
        }
        snprintf(result.message, sizeof result.message, "Save failed: %s", ctx.error);
        LOG_ERROR("%s", result.message);
    }
    else
    {
        double elapsed_ms = (GetTime() - started) * 1000.0;
        result.ok = true;
        if (ctx.warnings > 0)
        {
            snprintf(result.message, sizeof result.message, "Saved %d entities, %d worlds (%d warnings)",
                     ctx.entity_total, ctx.world_total, ctx.warnings);
        }
        else
        {
            snprintf(result.message, sizeof result.message, "Saved %d entities, %d worlds",
                     ctx.entity_total, ctx.world_total);
        }
        LOG_INFO("Scene saved to %s: %d worlds, %d entities (%d sleeping, %d sleep pairs), %d warnings, %.1f ms",
                 path, ctx.world_total, ctx.entity_total, ctx.sleeping_total, ctx.sleep_pair_total, ctx.warnings,
                 elapsed_ms);
        (void)elapsed_ms; // Only used by LOG_INFO, which is compiled out in release builds.
    }
    result.warnings = ctx.warnings;

    Deallocate((void **)&ctx.sid_table, sizeof(SceneSidEntry) * ((size_t)ENTITY_ID_INDEX_MASK + 1u));
    return result;
}

// Serialise the live scene to memory with the same writer the file save uses. On success `out` owns the text; on
// failure nothing is allocated and out->error holds the reason.
bool SceneIO_SaveToMemory(SceneMemorySave *out)
{
    memset(out, 0, sizeof *out);

    SceneWriteCtx ctx = {0};
    ctx.to_memory = true;
    ctx.sid_table = (SceneSidEntry *)TryAllocateBytes(sizeof(SceneSidEntry) * ((size_t)ENTITY_ID_INDEX_MASK + 1u));
    if (!ctx.sid_table)
    {
        snprintf(out->error, sizeof out->error, "Out of memory");
        return false;
    }
    if (SceneIO_AssignSids(&ctx))
    {
        SceneIO_WriteDocument(&ctx);
    }
    Deallocate((void **)&ctx.sid_table, sizeof(SceneSidEntry) * ((size_t)ENTITY_ID_INDEX_MASK + 1u));

    if (ctx.failed || !ctx.buffer)
    {
        snprintf(out->error, sizeof out->error, "%s", ctx.failed ? ctx.error : "Nothing was written");
        if (ctx.buffer)
        {
            Deallocate((void **)&ctx.buffer, ctx.capacity);
        }
        return false;
    }
    out->text = ctx.buffer;
    out->length = ctx.length;
    out->capacity = ctx.capacity;
    out->entity_total = ctx.entity_total;
    out->sleeping_total = ctx.sleeping_total;
    out->sleep_pair_total = ctx.sleep_pair_total;
    return true;
}

// Release a memory save (safe on a zeroed or already-freed one).
void SceneIO_FreeMemorySave(SceneMemorySave *save)
{
    if (save && save->text)
    {
        Deallocate((void **)&save->text, save->capacity);
        save->length = 0;
        save->capacity = 0;
    }
}

// SceneIO_LoadFile and SceneIO_LoadText live in scene_load.c.

//----------------------------------------------------------------------------------
// Sleeper audit and self-check
//----------------------------------------------------------------------------------

// Count the live, alive entities and 3D bodies that are asleep across the root and every nested world.
static int SceneIO_CountSleepers(void)
{
    int count = 0;
    Universe *u = &G_Universe;
    for (int w = 0; w < u->world_count + 1; w++)
    {
        World *world = (w == 0) ? &u->root_world.base : &u->worlds[w - 1].base;
        const LArray *world_entities = World_Entities2d(world);
        for (int i = 0; i < world_entities->count; i++)
        {
            const Body2d *entity = (const Body2d *)LArray_Get((LArray *)world_entities, i);
            if (entity && (entity->status_flags & ENTITY_STATUS_FLAG_ALIVE) &&
                (entity->status_flags & ENTITY_STATUS_FLAG_SLEEPING))
            {
                count++;
            }
        }
        // A 3D world's bodies sleep too (their own `asleep`, not a status flag): counted alongside its entities.
        const World3d *world_3d = World_AsConst3d(world);
        if (world_3d)
        {
            const Body3d *bodies = World3d_Bodies(world_3d);
            for (int i = 0; i < World3d_BodyCount(world_3d); i++)
            {
                count += (bodies[i].flags.status_flags & ENTITY_STATUS_FLAG_ALIVE) && bodies[i].asleep ? 1 : 0;
            }
        }
    }
    return count;
}

// Arm the one-shot audit after a successful load: the sleeper count is logged again SCENE_SLEEPER_AUDIT_FRAMES
// frames later, so a sleeper that is woken by the first ticks (a missed wake hazard) shows up as a drop.
static void SceneIO_StartSleeperAudit(void)
{
    SceneLoadStats stats = SceneLoad_GetLastStats();
    s_audit_frames_left = SCENE_SLEEPER_AUDIT_FRAMES;
    s_audit_saved = stats.sleeping_in_file;
    s_audit_loaded = SceneIO_CountSleepers();
}

// Count down the audit and report once. Called every frame from SceneIO_Service.
static void SceneIO_TickSleeperAudit(void)
{
    if (s_audit_frames_left <= 0)
    {
        return;
    }
    if (--s_audit_frames_left > 0)
    {
        return;
    }
    int after = SceneIO_CountSleepers();
    LOG_INFO("Scene sleepers: saved %d, loaded %d, after %d frames %d", s_audit_saved, s_audit_loaded,
             SCENE_SLEEPER_AUDIT_FRAMES, after);
    if (after < s_audit_loaded)
    {
        char text[160];
        snprintf(text, sizeof text, "Warning: %d of %d sleepers woke after load", s_audit_loaded - after,
                 s_audit_loaded);
        LOG_WARN("%s\n", text);
        SceneIO_SetStatus(text);
    }
}

// Line number (1-based) of the first byte at which two texts differ, or 0 when they are identical.
static int SceneIO_FirstDifferentLine(const char *a, size_t a_length, const char *b, size_t b_length)
{
    size_t shared = a_length < b_length ? a_length : b_length;
    int line = 1;
    for (size_t i = 0; i < shared; i++)
    {
        if (a[i] != b[i])
        {
            return line;
        }
        if (a[i] == '\n')
        {
            line++;
        }
    }
    return a_length == b_length ? 0 : line;
}

// Round-trip self-check: save to memory (A), load A, save again (B), then require A == B byte for byte, every
// sleep record re-seeded, and the same sleeper count live. The scene ends equivalent to how it began (ids differ).
static void SceneIO_RunSelfCheck(void)
{
    if (WorldSystem_IsDragActive())
    {
        SceneIO_SetStatus("Release the mouse first");
        return;
    }

    s_audit_frames_left = 0; // The load below replaces the scene, so a pending audit's figures would be stale.
    SceneMemorySave first = {0};
    SceneMemorySave second = {0};
    char verdict[160] = "";
    bool pass = false;

    if (!SceneIO_SaveToMemory(&first))
    {
        snprintf(verdict, sizeof verdict, "Self-check FAIL: first save: %s", first.error);
    }
    else
    {
        SceneIOResult loaded = SceneIO_LoadText(first.text, true);
        SceneLoadStats stats = SceneLoad_GetLastStats();
        if (!loaded.ok)
        {
            snprintf(verdict, sizeof verdict, "Self-check FAIL: load: %.*s", (int)sizeof verdict - 24, loaded.message);
        }
        else if (!SceneIO_SaveToMemory(&second))
        {
            snprintf(verdict, sizeof verdict, "Self-check FAIL: second save: %s", second.error);
        }
        else
        {
            int line = SceneIO_FirstDifferentLine(first.text, first.length, second.text, second.length);
            int live_sleepers = SceneIO_CountSleepers();
            if (line != 0)
            {
                snprintf(verdict, sizeof verdict, "Self-check FAIL: files differ at line %d", line);
            }
            else if (stats.pairs_failed != 0 || stats.pairs_seeded != first.sleep_pair_total)
            {
                snprintf(verdict, sizeof verdict, "Self-check FAIL: sleep records seeded %d of %d (%d failed)",
                         stats.pairs_seeded, first.sleep_pair_total, stats.pairs_failed);
            }
            else if (live_sleepers != first.sleeping_total || second.sleeping_total != first.sleeping_total)
            {
                snprintf(verdict, sizeof verdict, "Self-check FAIL: sleepers saved %d, live %d",
                         first.sleeping_total, live_sleepers);
            }
            else
            {
                pass = true;
                snprintf(verdict, sizeof verdict, "Self-check PASS: %d entities, %d sleepers, %d sleep records",
                         first.entity_total, first.sleeping_total, first.sleep_pair_total);
            }
        }
    }

    if (pass)
    {
        LOG_INFO("%s\n", verdict);
    }
    else
    {
        LOG_ERROR("%s\n", verdict);
    }
    SceneIO_SetStatus(verdict);
    SceneIO_FreeMemorySave(&first);
    SceneIO_FreeMemorySave(&second);
}

//----------------------------------------------------------------------------------
// Requests and service point
//----------------------------------------------------------------------------------

// Copy a slot name into `out` after checking it only holds letters, digits, '_' and '-'. NULL or empty selects the
// quick slot. Returns false for an unsafe name (so a slot can never escape the saves directory).
static bool SceneIO_CopySlot(const char *slot_name, char *out, size_t out_size)
{
    if (!slot_name || slot_name[0] == '\0')
    {
        slot_name = SCENE_QUICK_SLOT;
    }
    size_t length = strlen(slot_name);
    if (length >= out_size)
    {
        return false;
    }
    for (size_t i = 0; i < length; i++)
    {
        unsigned char c = (unsigned char)slot_name[i];
        if (!isalnum(c) && c != '_' && c != '-')
        {
            return false;
        }
    }
    memcpy(out, slot_name, length + 1);
    return true;
}
// The file of save slot `slot` (a checked slot name): saves/<slot>.json in the user data folder (filesystem/user_data.h),
// so every build reads and writes the same saves. False (out is "") when the path does not fit.
static bool SceneIO_SlotPath(const char *slot, char *out, size_t out_size)
{
    char relative[SCENE_SLOT_NAME_MAX + 16];
    snprintf(relative, sizeof relative, "%s/%s.json", SCENE_SAVE_DIRECTORY, slot);
    return UserData_Path(relative, out, out_size);
}

// Queue a save of the named slot for the next service point.
void SceneIO_RequestSave(const char *slot_name)
{
#if defined(PLATFORM_WEB)
    (void)slot_name;
    SceneIO_SetStatus("Not available on Web");
    return;
#endif
    if (!SceneIO_CopySlot(slot_name, s_save_slot, sizeof s_save_slot))
    {
        SceneIO_SetStatus("Save failed: invalid slot name");
        return;
    }
    s_save_requested = true;
}

// Queue a load of the named slot for the next service point.
void SceneIO_RequestLoad(const char *slot_name)
{
#if defined(PLATFORM_WEB)
    (void)slot_name;
    SceneIO_SetStatus("Not available on Web");
    return;
#endif
    if (!SceneIO_CopySlot(slot_name, s_load_slot, sizeof s_load_slot))
    {
        SceneIO_SetStatus("Load failed: invalid slot name");
        return;
    }
    s_load_requested = true;
}

// Queue a load of the most recently written save (the newest saves/*.json by modification time; .bak and .tmp files
// do not match). Used at start-up, so it loads without asking. Returns false, queuing nothing, when there is no save
// or the newest file's name is not a valid slot name.
bool SceneIO_RequestLoadLatest(void)
{
#if defined(PLATFORM_WEB)
    return false; // No save files on Web
#endif
    char save_dir[SCENE_PATH_MAX];
    UserData_Path(SCENE_SAVE_DIRECTORY, save_dir, sizeof save_dir);
    FS_FileList saves = FS_ListDirectoryFiles(save_dir, ".json");
    const char *latest = NULL;
    long long latest_time = 0;
    for (int i = 0; i < saves.count; i++)
    {
        long long modified = 0;
        if (FS_FileModifiedTime(saves.paths[i], &modified) && (!latest || modified > latest_time))
        {
            latest = saves.paths[i];
            latest_time = modified;
        }
    }

    // The slot is the file name without its directory and extension ("saves/quicksave.json" -> "quicksave");
    // SceneIO_RequestLoad checks it is a safe slot name.
    char slot[SCENE_SLOT_NAME_MAX] = "";
    if (latest)
    {
        FS_FileStem(latest, slot, sizeof slot);
    }
    FS_FreeFileList(&saves);
    if (slot[0] == '\0' || !SceneIO_CopySlot(slot, s_load_slot, sizeof s_load_slot))
    {
        return false;
    }
    s_load_requested = true;
    return true;
}

const char *SceneIO_CurrentSlot(void)
{
    return s_current_slot;
}

// qsort order of the listed saves: newest first (the modification time of each slot, kept beside its name).
typedef struct SceneSlotEntry
{
    char name[SCENE_SLOT_NAME_MAX];
    long long modified;
} SceneSlotEntry;
static int SceneIO_CompareNewestFirst(const void *left, const void *right)
{
    const long long a = ((const SceneSlotEntry *)left)->modified, b = ((const SceneSlotEntry *)right)->modified;
    return (a < b) - (a > b);
}

int SceneIO_ListSlots(char out_names[][SCENE_SLOT_NAME_MAX], int capacity)
{
#if defined(PLATFORM_WEB)
    (void)out_names;
    (void)capacity;
    return 0; // No save files on Web
#endif
    static SceneSlotEntry entries[SCENE_MAX_SLOTS];
    char save_dir[SCENE_PATH_MAX];
    UserData_Path(SCENE_SAVE_DIRECTORY, save_dir, sizeof save_dir);
    FS_FileList saves = FS_ListDirectoryFiles(save_dir, ".json");
    int count = 0;
    for (int i = 0; i < saves.count && count < SCENE_MAX_SLOTS; i++)
    {
        // A file whose name is not a safe slot name cannot be loaded by name, so it is left out.
        char stem[SCENE_SLOT_NAME_MAX] = "";
        FS_FileStem(saves.paths[i], stem, sizeof stem);
        if (stem[0] != '\0' && SceneIO_CopySlot(stem, entries[count].name, sizeof entries[count].name))
        {
            entries[count].modified = 0;
            FS_FileModifiedTime(saves.paths[i], &entries[count].modified);
            count++;
        }
    }
    FS_FreeFileList(&saves);
    qsort(entries, (size_t)count, sizeof entries[0], SceneIO_CompareNewestFirst);
    const int shown = (count < capacity) ? count : capacity;
    for (int i = 0; i < shown; i++)
    {
        memcpy(out_names[i], entries[i].name, SCENE_SLOT_NAME_MAX);
    }
    return shown;
}
// Slot the open load prompt will load. The dialog copies its strings but only hands back a pointer, so the slot name
// lives here (static storage); only one prompt can be open at a time.
static char s_prompt_slot[SCENE_SLOT_NAME_MAX] = SCENE_QUICK_SLOT;

// Result of the load confirmation dialog: LOAD queues the real load (still performed at the safe service point);
// CANCEL does nothing, leaving the scene untouched.
static void SceneIO_OnLoadPromptResult(bool confirmed, void *user_data)
{
    if (confirmed)
    {
        SceneIO_RequestLoad((const char *)user_data);
    }
}

// Ask before loading slot `slot_name`. A missing save, a drag in progress or a Web build is reported in the status
// text without opening anything; otherwise the confirmation dialog opens (loading discards unsaved changes, so its
// confirm button is DANGER). Only the dialog's LOAD button queues the load.
void SceneIO_PromptLoad(const char *slot_name)
{
#if defined(PLATFORM_WEB)
    (void)slot_name;
    SceneIO_SetStatus("Not available on Web");
    return;
#endif
    if (!SceneIO_CopySlot(slot_name, s_prompt_slot, sizeof s_prompt_slot))
    {
        SceneIO_SetStatus("Load failed: invalid slot name");
        return;
    }
    char path[SCENE_PATH_MAX];
    SceneIO_SlotPath(s_prompt_slot, path, sizeof path);
    if (!FS_FileExists(path))
    {
        SceneIO_SetStatus("No such save");
        return;
    }
    // Same refusal as save: a drag snapshot holds a transient state that a load would tear out from under the drag.
    if (WorldSystem_IsDragActive())
    {
        SceneIO_SetStatus("Release the mouse first");
        return;
    }
    static char message[SCENE_SLOT_NAME_MAX + 80]; // The dialog copies its strings; one prompt is open at a time
    snprintf(message, sizeof message, "Replace the current scene with the save '%s'? Unsaved changes will be lost.",
             s_prompt_slot);
    ConfirmDialogDesc prompt = {
        .title = "Load scene",
        .message = message,
        .confirm_label = "LOAD",
        .cancel_label = "CANCEL",
        .confirm_role = UI_ROLE_DANGER,
        .on_result = SceneIO_OnLoadPromptResult,
        .user_data = s_prompt_slot,
    };
    // Refused only when another dialog is already open; nothing to report then (the user is answering it).
    ConfirmDialog_Open(&prompt);
}

// Queue the round-trip self-check for the next service point (not offered on Web, like save and load).
void SceneIO_RequestSelfCheck(void)
{
#if defined(PLATFORM_WEB)
    SceneIO_SetStatus("Not available on Web");
    return;
#endif
    s_selfcheck_requested = true;
}

// Run any queued request. Called once per frame right after ProcessCommandQueue and before the world loop, so
// no world is mid-update and the command drain has finished reshaping grids.
void SceneIO_Service(void)
{
    SceneIO_TickSleeperAudit();

    if (s_selfcheck_requested)
    {
        s_selfcheck_requested = false;
        SceneIO_RunSelfCheck();
    }

    if (s_save_requested)
    {
        s_save_requested = false;
        // A drag snapshot holds zeroed collision roles and a loudly woken body: saving then would record a
        // transient state, so refuse until the mouse is released.
        if (WorldSystem_IsDragActive())
        {
            SceneIO_SetStatus("Release the mouse first");
        }
        else
        {
            char path[SCENE_PATH_MAX];
            UserData_EnsureDir(SCENE_SAVE_DIRECTORY); // The user folder and saves/ (the save makes only the last level)
            SceneIO_SlotPath(s_save_slot, path, sizeof path);
            SceneIOResult result = SceneIO_SaveFile(path);
            SceneIO_SetStatus(result.message);
            if (result.ok)
            {
                memcpy(s_current_slot, s_save_slot, sizeof s_current_slot);
            }
        }
    }

    if (s_load_requested)
    {
        s_load_requested = false;
        char path[SCENE_PATH_MAX];
        SceneIO_SlotPath(s_load_slot, path, sizeof path);
        SceneIOResult result = SceneIO_LoadFile(path);
        SceneIO_SetStatus(result.message);
        if (result.ok)
        {
            memcpy(s_current_slot, s_load_slot, sizeof s_current_slot);
            SceneIO_StartSleeperAudit();
        }
    }
}
