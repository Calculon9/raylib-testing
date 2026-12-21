/**********************************************************************************************
 *
 * SCENE MIGRATIONS
 *
 * Schema versioning for scene files. SCENE_SCHEMA_CURRENT is what this build writes; files from
 * SCENE_SCHEMA_MIN up to it are upgraded in memory (SceneMigrate) before validation, and a file
 * from a newer build is refused by the loader. Keys this build does not read are ignored (so a
 * file with extra data from a later minor revision still loads) and listed in debug logs.
 *
 * To add schema N+1: bump SCENE_SCHEMA_CURRENT, then add a `case N:` step below that rewrites the
 * document from layout N to N+1 and falls through to the next step.
 *
 **********************************************************************************************/

#include <string.h>
#include "common/common.h"
#include "persistence/scene_internal.h"

//----------------------------------------------------------------------------------
// Migration
//----------------------------------------------------------------------------------

// Schema 1 -> 2: every world gains "engine": "2d" (schema 1 predates the 3D engine, so all its worlds are 2D). A world
// that somehow already has the key keeps it. False when memory for a key cannot be allocated.
static bool SceneMigrate_1To2(cJSON *root)
{
    cJSON *world = NULL;
    cJSON_ArrayForEach(world, cJSON_GetObjectItemCaseSensitive(root, "worlds"))
    {
        if (cJSON_IsObject(world) && !cJSON_GetObjectItemCaseSensitive(world, "engine") &&
            !cJSON_AddStringToObject(world, "engine", "2d"))
        {
            return false;
        }
    }
    return true;
}

// Upgrade a parsed document of schema `from_version` to SCENE_SCHEMA_CURRENT in place: each step rewrites layout N to
// N + 1 and falls through to the next. Returns false (with ctx->error set) when a step cannot be applied.
bool SceneMigrate(SceneLoadCtx *ctx, cJSON *root, int from_version)
{
    switch (from_version)
    {
    case 1:
        if (!SceneMigrate_1To2(root))
        {
            return SceneLoad_Fail(ctx, "Cannot upgrade the scene from schema 1");
        }
        // fall through
    default:
        break;
    }
    if (from_version > SCENE_SCHEMA_CURRENT)
    {
        return SceneLoad_Fail(ctx, "Cannot migrate schema %d", from_version);
    }
    return true;
}

//----------------------------------------------------------------------------------
// Unknown-key reporting
//----------------------------------------------------------------------------------

// Keys this version reads at each level of the document.
static const char *const s_root_keys[] = {"schema_version", "meta", "camera", "worlds"};
static const char *const s_world_keys[] = {"sid",       "kind",   "engine",     "parent",     "gravity",    "flags",
                                           "mode",      "fill",   "line",       "frame",      "grid",
                                           "container", "cells",  "entities",   "sleep_pairs", "noted_gone",
                                           "height_gravity", "style", "components", "bodies" /* a 3D world's */,
                                           "z_origin", "z_scale" /* a 3D world's vertical placement */,
                                           "gravity_x" /* a 3D world's sideways gravity */,
                                           "darkness" /* older files: now the root world's AMBIENCE */};
static const char *const s_entity_keys[] = {
    "sid",       "parent",   "shape",       "pos",          "vel",         "acc",        "rot",       "ang_vel",
    "mass",      "restitution", "friction", "parent_offset", "line",       "fill",       "roles",     "collides_with",
    "capabilities", "constraints", "visible", "selectable",  "sleeping",   "woken",      "sleep_timer", "vertices",
    "components", "z",          "vz",       "line_width",  "emissive"};

// Most unknown keys reported per document, so a file of a much newer layout cannot flood the log.
#define SCENE_UNKNOWN_KEY_LOG_LIMIT 24

// True when `key` is in the list.
static bool SceneMigrations_IsKnown(const char *key, const char *const *known, size_t known_count)
{
    for (size_t i = 0; i < known_count; i++)
    {
        if (!strcmp(key, known[i]))
        {
            return true;
        }
    }
    return false;
}

// Log every key of `object` that is not in `known`, up to the remaining budget.
static void SceneMigrations_LogObject(const cJSON *object, const char *const *known, size_t known_count,
                                      const char *where, int *budget)
{
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, object)
    {
        if (*budget > 0 && item->string && !SceneMigrations_IsKnown(item->string, known, known_count))
        {
            LOG_INFO("Scene load: ignoring unknown key \"%s\" in %s\n", item->string, where);
            (*budget)--;
        }
    }
}

// Log (debug builds only; LOG_INFO is compiled out in release) every key of the document that this version does
// not read. Unknown keys are never an error.
void SceneMigrations_LogUnknownKeys(const cJSON *root)
{
    int budget = SCENE_UNKNOWN_KEY_LOG_LIMIT;
    SceneMigrations_LogObject(root, s_root_keys, sizeof s_root_keys / sizeof s_root_keys[0], "the document", &budget);

    const cJSON *world = NULL;
    cJSON_ArrayForEach(world, cJSON_GetObjectItemCaseSensitive(root, "worlds"))
    {
        SceneMigrations_LogObject(world, s_world_keys, sizeof s_world_keys / sizeof s_world_keys[0], "a world",
                                  &budget);
        const cJSON *entity = NULL;
        cJSON_ArrayForEach(entity, cJSON_GetObjectItemCaseSensitive(world, "entities"))
        {
            if (budget <= 0)
            {
                return;
            }
            SceneMigrations_LogObject(entity, s_entity_keys, sizeof s_entity_keys / sizeof s_entity_keys[0],
                                      "an entity", &budget);
        }
    }
}
