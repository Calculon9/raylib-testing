/**********************************************************************************************
 *
 * PROJECTILE TEMPLATE TABLE
 *
 * Data-oriented projectile templates. Every .json in projectiles/ is read ONCE at start-up into a
 * fixed-size in-memory table of ProjectileDefinition, so firing is a bounds-checked array lookup
 * with no file, string or allocation work. Index 0 is always the compiled-in bolt (so firing works
 * when the folder is missing or broken; a bolt.json overrides its values). The other templates
 * follow, sorted by name, so an index is stable within a run and the same across runs.
 *
 **********************************************************************************************/
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>  // snprintf
#include <stdlib.h> // qsort
#include <string.h>

#include "cJSON.h"
#include "colour/colour.h" // Colour_ParseText (palette names and hex)
#include "combat/projectile.h"
#include "common/common.h"
#include "entities/prefab_json.h"
#include "filesystem/filesystem.h" // FS_ReadFileText / FS_ListDirectoryFiles

#define PROJECTILE_DEFAULT_RADIUS 0.12f
#define PROJECTILE_DEFAULT_MASS 0.01f
#define PROJECTILE_DEFAULT_LIFETIME_SECONDS 2.0f // 120 frames at 60 fps, the original frame-count lifetime
#define PROJECTILE_TEMPLATE_SCHEMA_VERSION 1
#define PROJECTILE_COLOUR_CHANNEL_COUNT 4 // r, g, b, a
#define PROJECTILE_COLOUR_CHANNEL_MAX 255.0
#define PROJECTILE_SPRITE_DIAMETER_FACTOR 2.0f // Default sprite size = 2 * radius (the visual diameter)
#define PROJECTILE_POLYGON_SHAPE_NAME "polygon" // shape.type value selecting authored vertices

// The compiled-in bolt, as an initialiser so the table can start out holding it (static storage
// needs a constant initialiser) and so it can be restored on dispose.
#define PROJECTILE_BUILTIN_BOLT_INIT                                                              \
    {                                                                                             \
        .name = "bolt",                                                                           \
        .shape_type = SHAPE_TRIANGLE_EQUILATERAL,                                                 \
        .primitive_params = {.radius = PROJECTILE_DEFAULT_RADIUS,                                 \
                             .colour = COLOUR_GAME_TERRACOTTA_RGBA},                              \
        .mass = PROJECTILE_DEFAULT_MASS,                                                          \
        .damage = {.amount = 1.0f, .type = DAMAGE_TYPE_PHYSICAL},                                 \
        .projectile = {.owner_id = INVALID_ENTITY_ID, .pierce_count = 0,                          \
                       .lifetime_seconds = PROJECTILE_DEFAULT_LIFETIME_SECONDS},                  \
        .collision_role_mask = ENTITY_ROLE_WALL | ENTITY_ROLE_BODY,                          \
        .capabilities = ENTITY_CAPABILITY_NONE,                                                   \
        .constraints = ENTITY_CONSTRAINT_NONE,                                                    \
        .gravity_scale = 1.0f,                                                                    \
        .line_width = OUTLINE_DEFAULT_LINE_WIDTH,                                               \
        .line_colour = COLOUR_GAME_INK_RGBA,                                                      \
        .fill_colour = COLOUR_GAME_TERRACOTTA_RGBA                                                \
    }

static const ProjectileDefinition s_builtin_bolt = PROJECTILE_BUILTIN_BOLT_INIT;

// The runtime table (contiguous, bounded, no per-fire allocation). Slot 0 holds the bolt from the start.
static ProjectileDefinition s_templates[PROJECTILE_TEMPLATE_MAX] = {[PROJECTILE_TEMPLATE_BOLT] = PROJECTILE_BUILTIN_BOLT_INIT};
static int s_template_count = 1;

// ============================================================================
// Name tables (JSON enum strings -> engine values)
// ============================================================================

typedef struct ShapeName
{
    const char *name;
    ShapeType shape;
} ShapeName;



// Shapes a template may use that are sized by "radius" (the equilateral triangle); add a row here and its
// parameters in ParseShape to support another. "polygon" (authored vertices) is handled separately in ParseShape.
static const ShapeName s_shape_names[] = {
    {"triangle_equilateral", SHAPE_TRIANGLE_EQUILATERAL}};

// Capability and constraint names come from the shared tables in entity_prefab_loader.c (prefab_json.h), so a
// template and a prefab accept exactly the same names. These adapters give ReadTemplateFlags one lookup shape.
static bool LookupCapabilityBit(const char *lower_name, int *out_bit)
{
    EntityCapabilityFlags bit;
    if (!EntityCapabilityFromName(lower_name, &bit))
    {
        return false;
    }
    *out_bit = (int)bit;
    return true;
}

static bool LookupConstraintBit(const char *lower_name, int *out_bit)
{
    EntityConstraintFlags bit;
    if (!EntityConstraintFromName(lower_name, &bit))
    {
        return false;
    }
    *out_bit = (int)bit;
    return true;
}


// Known keys, used to warn about anything else (a typo would otherwise be silently ignored).
static const char *const s_top_keys[] = {"schema_version", "name", "shape", "mass", "damage", "pierce",
                                         "lifetime_seconds", "collides_with", "capabilities", "constraints", "visible", "selectable",
                                         "line_colour", "fill_colour", "line_width", "sprite", "gravity_scale", "on_impact"};
static const char *const s_shape_keys[] = {"type", "radius", "vertices"};
static const char *const s_damage_keys[] = {"amount", "type"};

// ============================================================================
// JSON parsing
// ============================================================================

// Warn about every key of a JSON object that is not in the known list.
static void WarnUnknownKeys(const cJSON *object, const char *const *known, size_t known_count,
                            const char *scope, const char *file_path)
{
    for (const cJSON *item = object ? object->child : NULL; item; item = item->next)
    {
        bool is_known = false;
        for (size_t i = 0; i < known_count && !is_known; i++)
        {
            is_known = item->string && strcmp(item->string, known[i]) == 0;
        }
        if (!is_known)
        {
            LOG_WARN("Projectile template '%s': unknown key '%s' in %s; ignored.\n",
                     file_path, item->string ? item->string : "?", scope);
        }
    }
}

// Read a required whole-number member >= minimum. Returns false when absent, not a number or not integral.
static bool ReadTemplateInt(const cJSON *object, const char *name, int minimum, int *out_value)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(object, name);
    if (!cJSON_IsNumber(value) || !isfinite(value->valuedouble) ||
        value->valuedouble < (double)minimum || value->valuedouble > (double)INT_MAX ||
        value->valuedouble != (double)(int)value->valuedouble)
    {
        return false;
    }
    *out_value = (int)value->valuedouble;
    return true;
}

// Return whether a template name is non-empty, fits the buffer and uses only lower-case letters, digits and '_'.
static bool IsValidTemplateName(const char *name)
{
    if (!name || name[0] == '\0' || strlen(name) >= PROJECTILE_TEMPLATE_NAME_SIZE)
    {
        return false;
    }
    for (const char *c = name; *c; c++)
    {
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_'))
        {
            return false;
        }
    }
    return true;
}

// Parse an optional colour member: a palette name or hex string (Colour_ParseText), or an [r, g, b, a] array of 0-255 (the
// form the prefab sprite tint uses). Absent keeps *colour (the built-in default). A present but
// invalid colour warns and also keeps the default.
static void ReadTemplateColour(const cJSON *root, const char *key, const char *file_path, ColourRgba *colour)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!value)
    {
        return;
    }

    if (cJSON_IsString(value))
    {
        // A palette name or "#RRGGBB[AA]" (the shared colour text the editor's colour fields also accept).
        if (Colour_ParseText(value->valuestring, colour))
        {
            return;
        }
    }
    else if (cJSON_IsArray(value) && cJSON_GetArraySize(value) == PROJECTILE_COLOUR_CHANNEL_COUNT)
    {
        float channels[PROJECTILE_COLOUR_CHANNEL_COUNT];
        bool is_valid = true;
        for (int c = 0; c < PROJECTILE_COLOUR_CHANNEL_COUNT && is_valid; c++)
        {
            is_valid = ReadPrefabFloat(cJSON_GetArrayItem(value, c), 0.0, PROJECTILE_COLOUR_CHANNEL_MAX, &channels[c]);
        }
        if (is_valid)
        {
            *colour = (ColourRgba){.r = (unsigned char)channels[0], .g = (unsigned char)channels[1],
                                   .b = (unsigned char)channels[2], .a = (unsigned char)channels[3]};
            return;
        }
    }
    LOG_WARN("Projectile template '%s': invalid %s; using the default colour.\n", file_path, key);
}

// Parse an optional array of flag names into a bit mask using a name lookup. Absent gives 0. An
// unknown name, or a value that is not an array, warns and is ignored (the rest still apply).
static int ReadTemplateFlags(const cJSON *root, const char *key, bool (*lookup)(const char *, int *),
                             const char *file_path)
{
    const cJSON *array = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!array)
    {
        return 0;
    }
    if (!cJSON_IsArray(array))
    {
        LOG_WARN("Projectile template '%s': %s must be an array of names; ignored.\n", file_path, key);
        return 0;
    }

    int flags = 0;
    const cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, array)
    {
        bool found = false;
        char lower[PROJECTILE_TEMPLATE_NAME_SIZE];
        if (cJSON_IsString(entry) && CopyLowercase(entry->valuestring, lower, sizeof lower))
        {
            int bit = 0;
            if (lookup(lower, &bit))
            {
                flags |= bit;
                found = true;
            }
        }
        if (!found)
        {
            LOG_WARN("Projectile template '%s': unknown %s name; ignored.\n", file_path, key);
        }
    }
    return flags;
}

// Parse the "shape" object: "triangle_equilateral" with a radius, or "polygon" with authored local vertices (shared
// parser, see ParsePrefabPolygon: concave input becomes its convex hull and the vertices are re-centred on the
// centroid). Returns false (template skipped) when the type, radius or vertices are invalid.
static bool ParseShape(const cJSON *shape, const char *file_path, ProjectileDefinition *out)
{
    if (!cJSON_IsObject(shape))
    {
        return false;
    }
    WarnUnknownKeys(shape, s_shape_keys, sizeof s_shape_keys / sizeof s_shape_keys[0], "shape", file_path);

    char type_name[PROJECTILE_TEMPLATE_NAME_SIZE];
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(shape, "type");
    bool found = false;
    if (cJSON_IsString(type) && CopyLowercase(type->valuestring, type_name, sizeof type_name))
    {
        if (strcmp(type_name, PROJECTILE_POLYGON_SHAPE_NAME) == 0)
        {
            // Authored hit-box: the radius is not used; derived values come from the vertices.
            if (!ParsePrefabPolygon(shape, file_path, &out->hitbox))
            {
                return false;
            }
            out->shape_type = SHAPE_POLYGON;
            out->primitive_params.radius = 0.0f;
            return true;
        }
        for (size_t i = 0; i < sizeof s_shape_names / sizeof s_shape_names[0] && !found; i++)
        {
            if (strcmp(type_name, s_shape_names[i].name) == 0)
            {
                out->shape_type = s_shape_names[i].shape;
                found = true;
            }
        }
    }

    float radius = 0.0f;
    if (!found || !ReadPrefabFloatMember(shape, "radius", 0.0, FLT_MAX, &radius) || radius <= 0.0f)
    {
        return false;
    }
    out->primitive_params.radius = radius;
    return true;
}

// Parse and resolve the optional "sprite" block into out->sprite, once at load. The block uses the
// prefab sprite parser; an absent "size" defaults to the visual diameter (2 * radius on both axes) so the
// texture matches the collider. The texture path is converted to a TextureId here (load-once via the
// texture registry, which stays the sole owner), so nothing is loaded at fire time. Any failure (bad
// block or missing texture) warns and leaves has_sprite false, so the template draws its coloured
// triangle rather than nothing. Must run after the shape is parsed (the default size needs the radius).
static void ReadTemplateSprite(const cJSON *root, const char *file_path, ProjectileDefinition *out)
{
    out->has_sprite = false;
    const cJSON *sprite_json = cJSON_GetObjectItemCaseSensitive(root, "sprite");
    if (!sprite_json)
    {
        return;
    }
    // Default size: the vertex bounds for a polygon, otherwise the visual diameter (2 * radius) on both axes.
    Vector2d default_size = PolygonShape_Size(&out->hitbox);
    if (out->shape_type != SHAPE_POLYGON)
    {
        const float diameter = PROJECTILE_SPRITE_DIAMETER_FACTOR * out->primitive_params.radius;
        default_size = (Vector2d){diameter, diameter};
    }
    SpriteComponentParams params = {0};
    if (!ParsePrefabSprite(sprite_json, &default_size, &params))
    {
        LOG_WARN("Projectile template '%s': invalid sprite block; using the coloured triangle.\n", file_path);
        return;
    }
    // The polygon was re-centred on its centroid at load, so shift the sprite offset by the same amount (the art
    // stays aligned with the shape). The shift is zero for non-polygon shapes.
    params.offset.x -= out->hitbox.centroid_shift.x;
    params.offset.y -= out->hitbox.centroid_shift.y;
    // SpriteComponent_Initialise calls TextureRegistry_LoadOrGet (which logs the failure) and stores the handle.
    if (!SpriteComponent_Initialise(&out->sprite, &params) || !SpriteComponent_IsValid(&out->sprite))
    {
        LOG_WARN("Projectile template '%s': sprite texture '%s' could not be loaded; using the coloured triangle.\n",
                 file_path, params.texture_path);
        return;
    }
    out->has_sprite = true;
}
// Decode one template document into a definition, starting from the built-in bolt for the optional
// fields. Required fields (name, shape, mass, damage.amount, pierce, lifetime_seconds, collides_with)
// that are missing or invalid make this return false, so the template is SKIPPED. Optional fields
// (colours, flags, damage.type) that are invalid warn and use the built-in default.
static bool DecodeTemplate(const cJSON *root, const char *file_path, ProjectileDefinition *out)
{
    if (!cJSON_IsObject(root))
    {
        return false;
    }
    WarnUnknownKeys(root, s_top_keys, sizeof s_top_keys / sizeof s_top_keys[0], "the template", file_path);

    const cJSON *schema = cJSON_GetObjectItemCaseSensitive(root, "schema_version");
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(root, "name");
    if (!cJSON_IsNumber(schema) || schema->valuedouble != (double)PROJECTILE_TEMPLATE_SCHEMA_VERSION ||
        !cJSON_IsString(name) || !IsValidTemplateName(name->valuestring))
    {
        return false;
    }

    ProjectileDefinition result = s_builtin_bolt; // Defaults for the optional fields
    snprintf(result.name, sizeof result.name, "%s", name->valuestring);

    if (!ParseShape(cJSON_GetObjectItemCaseSensitive(root, "shape"), file_path, &result) ||
        !ReadPrefabFloatMember(root, "mass", 0.0, FLT_MAX, &result.mass) || result.mass <= 0.0f ||
        !ReadTemplateInt(root, "pierce", 0, &result.projectile.pierce_count) ||
        !ReadPrefabFloatMember(root, "lifetime_seconds", 0.0, FLT_MAX, &result.projectile.lifetime_seconds) ||
        result.projectile.lifetime_seconds <= 0.0f ||
        !ReadEntityRoles(cJSON_GetObjectItemCaseSensitive(root, "collides_with"), &result.collision_role_mask))
    {
        return false;
    }

    // damage: amount must be > 0 (DamageComponent_Initialise rejects 0, so a 0 template could never spawn).
    const cJSON *damage = cJSON_GetObjectItemCaseSensitive(root, "damage");
    if (!cJSON_IsObject(damage) ||
        !ReadPrefabFloatMember(damage, "amount", 0.0, FLT_MAX, &result.damage.amount) || result.damage.amount <= 0.0f)
    {
        return false;
    }
    WarnUnknownKeys(damage, s_damage_keys, sizeof s_damage_keys / sizeof s_damage_keys[0], "damage", file_path);
    const cJSON *damage_type = cJSON_GetObjectItemCaseSensitive(damage, "type");
    if (damage_type && !(cJSON_IsString(damage_type) && strcmp(damage_type->valuestring, "physical") == 0))
    {
        LOG_WARN("Projectile template '%s': unknown damage type; using physical.\n", file_path);
    }
    result.damage.type = DAMAGE_TYPE_PHYSICAL;

    if (result.projectile.pierce_count > 0)
    {
        // Piercing (pierce_remaining decrement, recent_hits) is not implemented yet, so this value does nothing.
        LOG_WARN("Projectile template '%s': pierce %d currently has no effect (piercing is not implemented).\n",
                 file_path, result.projectile.pierce_count);
    }

    result.capabilities = (EntityCapabilityFlags)ReadTemplateFlags(
        root, "capabilities", LookupCapabilityBit, file_path);
    result.constraints = (EntityConstraintFlags)ReadTemplateFlags(
        root, "constraints", LookupConstraintBit, file_path);
    // Optional "visible" / "selectable" booleans (false clears the flag on each spawned projectile). A malformed
    // value warns and is ignored, like the other optional fields.
    EntityStatusFlags status_clear = ENTITY_STATUS_FLAG_NONE;
    if (ReadEntityPresentation(root, &status_clear))
    {
        result.status_clear = status_clear;
    }
    else
    {
        LOG_WARN("Projectile template '%s': visible and selectable must be booleans; ignored.\n", file_path);
    }
    // Optional "gravity_scale" (default 1): 0 makes a shot fly flat even from an elevated launcher. Invalid warns and
    // keeps the default, like the other optional fields.
    if (cJSON_GetObjectItemCaseSensitive(root, "gravity_scale") &&
        !ReadPrefabFloatMember(root, "gravity_scale", -100.0, 100.0, &result.gravity_scale))
    {
        LOG_WARN("Projectile template '%s': gravity_scale must be a number from -100 to 100; using 1.\n", file_path);
        result.gravity_scale = 1.0f;
    }
    // Optional "on_impact": "spent" (default) or "persist" (see ProjectileImpact). Anything else warns and keeps spent.
    const cJSON *on_impact = cJSON_GetObjectItemCaseSensitive(root, "on_impact");
    if (on_impact)
    {
        char impact_name[PROJECTILE_TEMPLATE_NAME_SIZE];
        const bool has_name = cJSON_IsString(on_impact) && CopyLowercase(on_impact->valuestring, impact_name, sizeof impact_name);
        if (has_name && strcmp(impact_name, "persist") == 0)
        {
            result.impact = PROJECTILE_IMPACT_PERSIST;
        }
        else if (!has_name || strcmp(impact_name, "spent") != 0)
        {
            LOG_WARN("Projectile template '%s': on_impact must be \"spent\" or \"persist\"; using spent.\n", file_path);
        }
    }
    // Optional "line_width" (default 1, 0 = no outline). Invalid warns and keeps the default.
    if (cJSON_GetObjectItemCaseSensitive(root, "line_width") &&
        !ReadPrefabFloatMember(root, "line_width", 0.0, OUTLINE_MAX_LINE_WIDTH, &result.line_width))
    {
        LOG_WARN("Projectile template '%s': line_width must be a number from 0 to %.0f; using 1.\n", file_path,
                 (double)OUTLINE_MAX_LINE_WIDTH);
        result.line_width = OUTLINE_DEFAULT_LINE_WIDTH;
    }
    ReadTemplateColour(root, "line_colour", file_path, &result.line_colour);
    ReadTemplateColour(root, "fill_colour", file_path, &result.fill_colour);
    result.primitive_params.colour = result.fill_colour; // The primitive is drawn in the fill colour
    ReadTemplateSprite(root, file_path, &result);

    result.projectile.owner_id = INVALID_ENTITY_ID; // Filled at spawn
    *out = result;
    return true;
}

// Read and decode one template file. Warns and returns false when it cannot be read, parsed or decoded.
static bool LoadTemplateFile(const char *file_path, ProjectileDefinition *out)
{
    char *file_text = FS_ReadFileText(file_path);
    if (!file_text)
    {
        LOG_WARN("Cannot read projectile template: %s\n", file_path);
        return false;
    }

    cJSON *root = cJSON_Parse(file_text);
    const bool is_valid = DecodeTemplate(root, file_path, out);
    cJSON_Delete(root); // Safe on NULL
    FS_FreeFileText(file_text);

    if (!is_valid)
    {
        LOG_WARN("Invalid or unsupported projectile template, skipped: %s\n", file_path);
    }
    return is_valid;
}

// ============================================================================
// Table lifecycle and lookups
// ============================================================================

// qsort comparator: order templates by name (strcmp, so the order is the same on every run).
static int CompareTemplatesByName(const void *left, const void *right)
{
    return strcmp(((const ProjectileDefinition *)left)->name, ((const ProjectileDefinition *)right)->name);
}

// Reset the table to the built-in bolt only. Safe to call repeatedly.
void Projectile_DisposeTemplates(void)
{
    memset(s_templates, 0, sizeof s_templates);
    s_templates[PROJECTILE_TEMPLATE_BOLT] = s_builtin_bolt;
    s_template_count = 1;
}

// Load projectiles/*.json into the table (see projectile.h). Invalid files are skipped with a warning.
void Projectile_InitTemplates(void)
{
    Projectile_DisposeTemplates(); // Start from the built-in bolt so a repeat call reloads cleanly

    bool bolt_overridden = false;
    FS_FileList files = FS_ListDirectoryFiles(PROJECTILE_TEMPLATE_DIRECTORY, ".json");
    for (int i = 0; i < files.count; i++)
    {
        ProjectileDefinition loaded;
        if (!LoadTemplateFile(files.paths[i], &loaded))
        {
            continue;
        }

        if (strcmp(loaded.name, s_builtin_bolt.name) == 0)
        {
            // bolt.json overrides the built-in bolt in place (index 0 never moves).
            if (bolt_overridden)
            {
                LOG_WARN("Projectile template '%s': a second 'bolt' template; skipped.\n", files.paths[i]);
                continue;
            }
            s_templates[PROJECTILE_TEMPLATE_BOLT] = loaded;
            bolt_overridden = true;
            continue;
        }

        ProjectileType existing;
        if (Projectile_TypeFromName(loaded.name, &existing))
        {
            LOG_WARN("Projectile template '%s': name '%s' is already loaded; skipped.\n", files.paths[i], loaded.name);
            continue;
        }
        if (s_template_count >= PROJECTILE_TEMPLATE_MAX)
        {
            LOG_WARN("Projectile template '%s': table full (%d); skipped.\n", files.paths[i], PROJECTILE_TEMPLATE_MAX);
            continue;
        }
        s_templates[s_template_count++] = loaded;
    }
    FS_FreeFileList(&files);

    // Everything after the bolt is ordered by name, so indices do not depend on directory order.
    qsort(&s_templates[PROJECTILE_TEMPLATE_BOLT + 1], (size_t)(s_template_count - 1), sizeof s_templates[0],
          CompareTemplatesByName);

    for (int i = 0; i < s_template_count; i++)
    {
        LOG_INFO("Projectile template %d: %s (mass %.3f, damage %.2f)\n", i, s_templates[i].name,
                 (double)s_templates[i].mass, (double)s_templates[i].damage.amount);
    }
    LOG_INFO("Loaded %d projectile template(s)%s.\n", s_template_count,
             bolt_overridden ? " (bolt overridden by bolt.json)" : " (built-in bolt)");
}

// Return the number of loaded templates (always >= 1).
int Projectile_TemplateCount(void)
{
    return s_template_count;
}

// Return the immutable definition for a template id (an O(1) array lookup), or NULL when out of range.
const ProjectileDefinition *Projectile_GetDefinition(ProjectileType type)
{
    if (type < 0 || type >= s_template_count)
    {
        return NULL;
    }
    return &s_templates[type];
}

// Return the name of a template id, or "" when out of range. The pointer stays valid for the run.
const char *Projectile_TemplateName(ProjectileType type)
{
    const ProjectileDefinition *definition = Projectile_GetDefinition(type);
    return definition ? definition->name : "";
}

// Map an authored template name (lower case, e.g. "bolt") to its id. Returns false for an unknown name.
bool Projectile_TypeFromName(const char *name, ProjectileType *out_type)
{
    if (!name || !out_type)
    {
        return false;
    }

    for (int type = 0; type < s_template_count; type++)
    {
        if (strcmp(name, s_templates[type].name) == 0)
        {
            *out_type = type;
            return true;
        }
    }
    return false;
}
