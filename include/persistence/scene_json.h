/**********************************************************************************************
*
SCENE JSON READ HELPERS
*
Small, strict readers over cJSON for the scene loader. Every reader treats an ABSENT key as "use the
fallback" (returns true) and a PRESENT but malformed value as an error (returns false), so the loader
can reject a damaged file during validation, before any live state is touched.
*
**********************************************************************************************/
#ifndef SCENE_JSON_H
#define SCENE_JSON_H

#include <math.h>
#include <stdbool.h>
#include <string.h>
#include "cJSON.h"
#include "entities/prefab_json.h"
#include "math/coordinate_space.h"
#include "math/cvectors2d.h"
#include "world/world.h"

//----------------------------------------------------------------------------------
// Scalars
//----------------------------------------------------------------------------------

// Member `key` of `object`, or NULL when absent (or `object` is not an object).
static inline const cJSON *SceneJson_Item(const cJSON *object, const char *key)
{
    return cJSON_IsObject(object) ? cJSON_GetObjectItemCaseSensitive(object, key) : NULL;
}

// Read a finite number as a float. Absent -> fallback. Present but not a finite float -> false.
static inline bool SceneJson_Float(const cJSON *object, const char *key, float *out, float fallback)
{
    const cJSON *item = SceneJson_Item(object, key);
    if (!item)
    {
        *out = fallback;
        return true;
    }
    if (!cJSON_IsNumber(item))
    {
        return false;
    }
    // Narrow to float first: a double beyond float range becomes infinity and is rejected here.
    float value = (float)item->valuedouble;
    if (!isfinite(value))
    {
        return false;
    }
    *out = value;
    return true;
}

// Read an integral number in [minimum, maximum]. Absent -> fallback. Present but not an in-range integer -> false.
static inline bool SceneJson_Int(const cJSON *object, const char *key, int *out, int fallback, int minimum, int maximum)
{
    const cJSON *item = SceneJson_Item(object, key);
    if (!item)
    {
        *out = fallback;
        return true;
    }
    if (!cJSON_IsNumber(item) || !(item->valuedouble >= (double)minimum) || !(item->valuedouble <= (double)maximum) ||
        item->valuedouble != floor(item->valuedouble))
    {
        return false;
    }
    *out = (int)item->valuedouble;
    return true;
}

// Read a boolean. Absent -> fallback. Present but not a boolean -> false.
static inline bool SceneJson_Bool(const cJSON *object, const char *key, bool *out, bool fallback)
{
    const cJSON *item = SceneJson_Item(object, key);
    if (!item)
    {
        *out = fallback;
        return true;
    }
    if (!cJSON_IsBool(item))
    {
        return false;
    }
    *out = cJSON_IsTrue(item);
    return true;
}

// The string value of a member, or NULL when absent or not a string.
static inline const char *SceneJson_String(const cJSON *object, const char *key)
{
    const cJSON *item = SceneJson_Item(object, key);
    return cJSON_IsString(item) ? item->valuestring : NULL;
}

//----------------------------------------------------------------------------------
// Vectors and colours
//----------------------------------------------------------------------------------

// Read one [x, y] array of finite numbers from a JSON value (not a member of an object).
static inline bool SceneJson_ReadVec2(const cJSON *array, Vector2d *out)
{
    if (!cJSON_IsArray(array) || cJSON_GetArraySize(array) != 2)
    {
        return false;
    }
    const cJSON *x = cJSON_GetArrayItem(array, 0);
    const cJSON *y = cJSON_GetArrayItem(array, 1);
    if (!cJSON_IsNumber(x) || !cJSON_IsNumber(y))
    {
        return false;
    }
    Vector2d value = {(float)x->valuedouble, (float)y->valuedouble};
    if (!isfinite(value.x) || !isfinite(value.y))
    {
        return false;
    }
    *out = value;
    return true;
}

// Read an [x, y] member. Absent -> fallback. Present but malformed -> false.
static inline bool SceneJson_Vec2(const cJSON *object, const char *key, Vector2d *out, Vector2d fallback)
{
    const cJSON *item = SceneJson_Item(object, key);
    if (!item)
    {
        *out = fallback;
        return true;
    }
    return SceneJson_ReadVec2(item, out);
}

// Read an [x, y, z] member. Absent -> fallback. Present but not exactly three numbers -> false. With `finite_only`, a
// non-finite component (such as 1e999, which parses to infinity) is also rejected; without it that value is accepted.
// The 3D body codec reads strictly; the component codec (mesh scale / offset, matter origin) has always been lenient,
// so both modes are kept to leave what loads today unchanged.
static inline bool SceneJson_Vec3Checked(const cJSON *object, const char *key, Vector3d *out, Vector3d fallback,
                                         bool finite_only)
{
    const cJSON *item = SceneJson_Item(object, key);
    if (!item)
    {
        *out = fallback;
        return true;
    }
    if (!cJSON_IsArray(item) || cJSON_GetArraySize(item) != 3)
    {
        return false;
    }
    float v[3];
    for (int i = 0; i < 3; i++)
    {
        const cJSON *number = cJSON_GetArrayItem(item, i);
        if (!cJSON_IsNumber(number))
        {
            return false;
        }
        v[i] = (float)number->valuedouble;
        if (finite_only && !isfinite(v[i]))
        {
            return false;
        }
    }
    *out = (Vector3d){v[0], v[1], v[2]};
    return true;
}
// Read an [x, y, z] member of finite numbers (see SceneJson_Vec3Checked).
static inline bool SceneJson_Vec3(const cJSON *object, const char *key, Vector3d *out, Vector3d fallback)
{
    return SceneJson_Vec3Checked(object, key, out, fallback, true);
}
// The index of `name` in a table of `count` names, or -1 (also for a NULL name).
static inline int SceneJson_EnumIndex(const char *name, const char *const *names, int count)
{
    for (int i = 0; name && i < count; i++)
    {
        if (strcmp(name, names[i]) == 0)
        {
            return i;
        }
    }
    return -1;
}
// Read an [r, g, b, a] member (each an integer 0..255). Absent -> fallback. Present but malformed -> false.
static inline bool SceneJson_Colour(const cJSON *object, const char *key, ColourRgba *out, ColourRgba fallback)
{
    const cJSON *item = SceneJson_Item(object, key);
    if (!item)
    {
        *out = fallback;
        return true;
    }
    if (!cJSON_IsArray(item) || cJSON_GetArraySize(item) != 4)
    {
        return false;
    }
    int channel[4];
    for (int i = 0; i < 4; i++)
    {
        const cJSON *entry = cJSON_GetArrayItem(item, i);
        if (!cJSON_IsNumber(entry) || !(entry->valuedouble >= 0.0) || !(entry->valuedouble <= 255.0) ||
            entry->valuedouble != floor(entry->valuedouble))
        {
            return false;
        }
        channel[i] = (int)entry->valuedouble;
    }
    // Designated members: ColourRgba is a union of the channels' struct and one int, so a plain list needs inner braces.
    *out = (ColourRgba){.r = (unsigned char)channel[0], .g = (unsigned char)channel[1], .b = (unsigned char)channel[2],
                        .a = (unsigned char)channel[3]};
    return true;
}

//----------------------------------------------------------------------------------
// Flag name arrays
//----------------------------------------------------------------------------------

// Looks up one lower-case flag name; writes the bit(s) as an unsigned value. False when the name is unknown.
typedef bool (*SceneFlagLookup)(const char *name, unsigned *out_bits);

// Lookup adaptors over the typed FromName tables (the enums differ, so each needs its own thin wrapper).
static inline bool SceneFlag_Role(const char *name, unsigned *out)
{
    EntityRoleFlags bit;
    bool known = EntityRoleFromName(name, &bit);
    *out = known ? (unsigned)bit : 0u;
    return known;
}
static inline bool SceneFlag_Capability(const char *name, unsigned *out)
{
    EntityCapabilityFlags bit;
    bool known = EntityCapabilityFromName(name, &bit);
    *out = known ? (unsigned)bit : 0u;
    return known;
}
static inline bool SceneFlag_Constraint(const char *name, unsigned *out)
{
    EntityConstraintFlags bit;
    bool known = EntityConstraintFromName(name, &bit);
    *out = known ? (unsigned)bit : 0u;
    return known;
}
static inline bool SceneFlag_World(const char *name, unsigned *out)
{
    WorldFlags bit;
    bool known = WorldFlag_FromName(name, &bit);
    *out = known ? (unsigned)bit : 0u;
    return known;
}
static inline bool SceneFlag_Cell(const char *name, unsigned *out)
{
    CellFlags bit;
    bool known = CellFlag_FromName(name, &bit);
    *out = known ? (unsigned)bit : 0u;
    return known;
}
static inline bool SceneFlag_CellEffect(const char *name, unsigned *out)
{
    CellEffectFlags bit;
    bool known = CellEffectFlag_FromName(name, &bit);
    *out = known ? (unsigned)bit : 0u;
    return known;
}

// Read an array of flag names into a bit mask. Absent -> fallback. Present but not an array of strings -> false.
// Unknown names are skipped and counted in *unknown_count (may be NULL), so a newer file still loads.
static inline bool SceneJson_Flags(const cJSON *object, const char *key, SceneFlagLookup lookup, unsigned fallback,
                                   unsigned *out, int *unknown_count)
{
    const cJSON *item = SceneJson_Item(object, key);
    if (!item)
    {
        *out = fallback;
        return true;
    }
    if (!cJSON_IsArray(item))
    {
        return false;
    }
    unsigned bits = 0u;
    const cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, item)
    {
        if (!cJSON_IsString(entry))
        {
            return false;
        }
        unsigned bit = 0u;
        if (lookup(entry->valuestring, &bit))
        {
            bits |= bit;
        }
        else if (unknown_count)
        {
            (*unknown_count)++;
        }
    }
    *out = bits;
    return true;
}

#endif
