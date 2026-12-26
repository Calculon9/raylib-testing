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

// What an old schema 1 or 2 "light" record was: the three outcomes of its "type" key.
typedef enum OldLightKind
{
    OLD_LIGHT_SUN,    // "sun", or no usable type (older files' lights are all suns)
    OLD_LIGHT_POINT,  // "point"
    OLD_LIGHT_UNKNOWN // Some other name: the old loader dropped such a light
} OldLightKind;

// Classify an old light record by its "type" (absent or not a string means SUN, as the old parser defaulted).
static OldLightKind SceneMigrate_OldLightKind(const cJSON *light)
{
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(light, "type");
    if (!cJSON_IsString(type) || !strcmp(type->valuestring, "sun"))
    {
        return OLD_LIGHT_SUN;
    }
    return !strcmp(type->valuestring, "point") ? OLD_LIGHT_POINT : OLD_LIGHT_UNKNOWN;
}

// The saved id of a world or entity record, for log text only (-1 when it has none).
static int SceneMigrate_Sid(const cJSON *record)
{
    const cJSON *sid = cJSON_GetObjectItemCaseSensitive(record, "sid");
    return cJSON_IsNumber(sid) ? sid->valueint : -1;
}

// Read the sun values of an old light record with the old parser's defaults (a missing elevation meant the flat overhead
// sun). Returns false when a key holds a non-number: the old loader rejected the whole file for that. `*out_valid` says
// whether the values are in range (the old loader dropped an out-of-range light).
static bool SceneMigrate_ReadOldSun(const cJSON *light, SunComponentParams *out, bool *out_valid)
{
    *out = SunComponent_DefaultParams();
    out->elevation = SCENE_SUN_OVERHEAD;
    if (!SceneJson_Float(light, "heading", &out->heading, out->heading) ||
        !SceneJson_Float(light, "elevation", &out->elevation, out->elevation) ||
        !SceneJson_Float(light, "strength", &out->strength, out->strength) ||
        !SceneJson_Float(light, "ambient", &out->ambient, out->ambient))
    {
        return false;
    }
    SunComponent probe;
    *out_valid = SunComponent_Initialise(&probe, out);
    return true;
}

// Add member `key` to `object` as a copy of `source`'s member of the same name, when it has one. False when memory ran out.
static bool SceneMigrate_CopyNumber(cJSON *object, const cJSON *source, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(source, key);
    if (!item)
    {
        return true;
    }
    cJSON *copy = cJSON_Duplicate(item, true); // A copy keeps the number byte-exact
    if (!copy)
    {
        return false;
    }
    cJSON_AddItemToObject(object, key, copy);
    return true;
}

// Give `world` a "sun" component holding the values of the old light record `light`. False when memory ran out.
static bool SceneMigrate_WriteSun(cJSON *world, const cJSON *light)
{
    cJSON *components = cJSON_GetObjectItemCaseSensitive(world, "components");
    if (!cJSON_IsObject(components))
    {
        components = cJSON_AddObjectToObject(world, "components");
    }
    cJSON *sun = components ? cJSON_AddObjectToObject(components, "sun") : NULL;
    if (!sun || !SceneMigrate_CopyNumber(sun, light, "heading"))
    {
        return false;
    }
    // A light saved before elevation existed is the flat overhead sun: write that so it renders in 3D as before.
    if (cJSON_GetObjectItemCaseSensitive(light, "elevation")
            ? !SceneMigrate_CopyNumber(sun, light, "elevation")
            : !cJSON_AddNumberToObject(sun, "elevation", (double)SCENE_SUN_OVERHEAD))
    {
        return false;
    }
    return SceneMigrate_CopyNumber(sun, light, "strength") && SceneMigrate_CopyNumber(sun, light, "ambient");
}

// Remove the "light" of an entity or body record. An entity whose only component it was (a sun marker) goes entirely,
// from `array` at `index`; anything else keeps its other components and loses just the light.
static void SceneMigrate_DropLight(cJSON *array, int index, cJSON *record, bool remove_empty_record)
{
    cJSON *components = cJSON_GetObjectItemCaseSensitive(record, "components");
    if (remove_empty_record && cJSON_GetArraySize(components) == 1)
    {
        cJSON_DeleteItemFromArray(array, index);
        return;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(components, "light");
}

// Until this step, a 3D world made from the NEW WORLD panel took that panel's single Gravity value (the global default,
// exactly 10) as its "gravity", which a 3D world reads as its y (sideways) pull. A 3D world carrying exactly that default
// was therefore pulled along +y by accident, so its gravity is reset to 0 (down gravity is "height_gravity", untouched).
// A 3D world with any other value, a deliberate one, is left alone. 2D worlds are untouched: there "gravity" is the
// side-view pull and 10 is deliberate. Does nothing when the world has no numeric "gravity" or is not a 3D world.
static void SceneMigrate_ClearAccidentalSidewaysGravity(SceneLoadCtx *ctx, cJSON *world, int world_sid)
{
    const cJSON *engine = cJSON_GetObjectItemCaseSensitive(world, "engine");
    cJSON *gravity = cJSON_GetObjectItemCaseSensitive(world, "gravity");
    if (!cJSON_IsString(engine) || strcmp(engine->valuestring, "3d") != 0 || !cJSON_IsNumber(gravity) ||
        gravity->valuedouble != 10.0)
    {
        return;
    }
    cJSON_SetNumberValue(gravity, 0.0);
    LOG_WARN("Scene migration: world %d: 3D world had the old accidental sideways gravity 10; set to 0.\n", world_sid);
    ctx->warnings++;
}

// Schema 2 -> 3: the sun is a world component. Per world, in file order, the old lookup rule's sun (the world's own light
// of any type, else the first valid SUN-type entity light in its "entities") becomes components.sun on the world with the
// same heading, elevation, strength and ambient; the other candidates are dropped with a warning. The world's own light
// and every sun entity (or just its light, when the entity has other components) are removed, and so are inert sun
// lights on bodies. Point lights are untouched. It also clears a 3D world's accidental sideways gravity of exactly 10
// (SceneMigrate_ClearAccidentalSidewaysGravity). False when a sun light holds a non-number (the old loader rejected that
// file too) or memory runs out.
static bool SceneMigrate_2To3(SceneLoadCtx *ctx, cJSON *root)
{
    cJSON *world = NULL;
    cJSON_ArrayForEach(world, cJSON_GetObjectItemCaseSensitive(root, "worlds"))
    {
        if (!cJSON_IsObject(world))
        {
            continue;
        }
        const int world_sid = SceneMigrate_Sid(world);
        SceneMigrate_ClearAccidentalSidewaysGravity(ctx, world, world_sid);
        cJSON *components = cJSON_GetObjectItemCaseSensitive(world, "components");
        cJSON *entities = cJSON_GetObjectItemCaseSensitive(world, "entities");
        const int entity_total = cJSON_IsArray(entities) ? cJSON_GetArraySize(entities) : 0;

        // The world's own light: any type, treated as the world's sun, unless its type is one the old loader dropped.
        cJSON *own = cJSON_IsObject(components) ? cJSON_GetObjectItemCaseSensitive(components, "light") : NULL;
        bool own_is_candidate = cJSON_IsObject(own) && SceneMigrate_OldLightKind(own) != OLD_LIGHT_UNKNOWN;
        const cJSON *winner = NULL;     // The light the old rule would have chosen
        int winner_index = -1;          // Its entity index, or -1 when it is the world's own
        SunComponentParams values;
        bool valid = false;
        if (own_is_candidate)
        {
            if (!SceneMigrate_ReadOldSun(own, &values, &valid))
            {
                LOG_ERROR("Scene migration: world %d: the sun light holds a value that is not a number.\n", world_sid);
                return false;
            }
            winner = valid ? own : NULL;
            if (!valid)
            {
                LOG_WARN("Scene migration: world %d: dropped a sun light with values out of range.\n", world_sid);
                ctx->warnings++;
            }
        }
        // Otherwise the first valid SUN-type entity light, in array order.
        for (int k = 0; k < entity_total; k++)
        {
            cJSON *light = cJSON_GetObjectItemCaseSensitive(
                cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(entities, k), "components"), "light");
            if (!cJSON_IsObject(light) || SceneMigrate_OldLightKind(light) != OLD_LIGHT_SUN)
            {
                continue;
            }
            if (!SceneMigrate_ReadOldSun(light, &values, &valid))
            {
                LOG_ERROR("Scene migration: world %d: entity %d: the sun light holds a value that is not a number.\n",
                          world_sid, SceneMigrate_Sid(cJSON_GetArrayItem(entities, k)));
                return false;
            }
            if (valid && !winner)
            {
                winner = light;
                winner_index = k;
            }
        }
        if (winner && !SceneMigrate_WriteSun(world, winner))
        {
            return false;
        }

        // Remove the old carriers, entities from the back so the indices stay valid.
        if (own)
        {
            if (!own_is_candidate)
            {
                LOG_WARN("Scene migration: world %d: dropped a light of an unknown type.\n", world_sid);
                ctx->warnings++;
            }
            cJSON_DeleteItemFromObjectCaseSensitive(components, "light");
        }
        for (int k = entity_total - 1; k >= 0; k--)
        {
            cJSON *entity = cJSON_GetArrayItem(entities, k);
            cJSON *light = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(entity, "components"), "light");
            if (!cJSON_IsObject(light) || SceneMigrate_OldLightKind(light) == OLD_LIGHT_POINT)
            {
                continue;
            }
            if (k != winner_index)
            {
                LOG_WARN("Scene migration: world %d: dropped a sun light (entity %d): the world keeps one sun, or its values were out of range.\n",
                         world_sid, SceneMigrate_Sid(entity));
                ctx->warnings++;
            }
            SceneMigrate_DropLight(entities, k, entity, SceneMigrate_OldLightKind(light) == OLD_LIGHT_SUN);
        }

        // A sun light on a 3D body never lit anything (a body is not an entity to the old lookup): drop it.
        cJSON *bodies = cJSON_GetObjectItemCaseSensitive(world, "bodies");
        const int body_total = cJSON_IsArray(bodies) ? cJSON_GetArraySize(bodies) : 0;
        for (int k = 0; k < body_total; k++)
        {
            cJSON *body = cJSON_GetArrayItem(bodies, k);
            cJSON *light = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(body, "components"), "light");
            if (cJSON_IsObject(light) && SceneMigrate_OldLightKind(light) != OLD_LIGHT_POINT)
            {
                LOG_WARN("Scene migration: world %d: dropped a sun light on a body.\n", world_sid);
                ctx->warnings++;
                SceneMigrate_DropLight(bodies, k, body, false);
            }
        }
    }
    return true;
}

// Schema 3 -> 4: a 3D body's sleep flag is "sleeping" (the key a 2D entity uses) instead of "asleep". Per world body, the
// "asleep" member is renamed in place; a record that somehow has both keeps its "sleeping" and loses "asleep". False when
// memory for a key cannot be allocated.
static bool SceneMigrate_3To4(cJSON *root)
{
    cJSON *world = NULL;
    cJSON_ArrayForEach(world, cJSON_GetObjectItemCaseSensitive(root, "worlds"))
    {
        cJSON *body = NULL;
        cJSON_ArrayForEach(body, cJSON_GetObjectItemCaseSensitive(world, "bodies"))
        {
            cJSON *asleep = cJSON_DetachItemFromObjectCaseSensitive(body, "asleep");
            if (!asleep)
            {
                continue;
            }
            if (cJSON_GetObjectItemCaseSensitive(body, "sleeping"))
            {
                cJSON_Delete(asleep);
                continue;
            }
            // AddItemToObject copies the new key and frees the item's old one, so this is a rename.
            if (!cJSON_AddItemToObject(body, "sleeping", asleep))
            {
                cJSON_Delete(asleep);
                return false;
            }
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
    case 2:
        if (!SceneMigrate_2To3(ctx, root))
        {
            return SceneLoad_Fail(ctx, "Cannot upgrade the scene from schema 2");
        }
        // fall through
    case 3:
        if (!SceneMigrate_3To4(root))
        {
            return SceneLoad_Fail(ctx, "Cannot upgrade the scene from schema 3");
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
    "components", "z",          "vz",       "line_width",  "emissive",   "pieces" /* a 2D entity's custom collider */};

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
