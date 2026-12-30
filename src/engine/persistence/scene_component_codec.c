/**********************************************************************************************
 *
 * SCENE COMPONENT CODEC
 *
 * Reads and writes the entity components of a scene file through one table indexed by
 * EntityComponentType. Each entry holds the JSON key, a writer, a parser (JSON -> component, plain
 * data only) and an optional binder (remaps saved ids to live ids, builds the sprite from its
 * texture path). Parsing never touches live state, so validation can run it before a load commits.
 *
 * Only authored state and the runtime fields that matter after a load are saved (lifetime_remaining,
 * cooldown_remaining). Transient state is reset: portal cooldown entity, gear
 * mesh partners (GearSystem_Update rebuilds them), projectile recent hits.
 *
 * Components are attached BEFORE the entity is registered in its world, because
 * EntityRegistry_AttachComponent only runs a lifecycle hook (PINNED, portal
 * sensor mask) once the entity has a location. The loader restores the already-resolved flags and
 * velocities instead, so no hook may fire.
 *
 **********************************************************************************************/

#include <math.h>
#include <string.h>
#include "combat/projectile.h"
#include "common/common.h"
#include "entities/entity_registry.h"
#include "entities/prefab_json.h"
#include "persistence/scene_internal.h"
#include "entities/fluid_catalogue.h" // FluidCatalogue_Get / IndexFromName (a fluid saved by name)

//----------------------------------------------------------------------------------
// Layout guards
//----------------------------------------------------------------------------------

// A field added to a component must also be added to its codec below. These sizes (measured with the debug
// build's compiler) make the build fail when a component changes, so the codec cannot silently fall behind.
_Static_assert(sizeof(PortalComponent) == 28, "PortalComponent changed: update the scene codec");
_Static_assert(sizeof(RotorComponent) == 1, "RotorComponent changed: update the scene codec");
_Static_assert(sizeof(GearComponent) == 48, "GearComponent changed: update the scene codec");
_Static_assert(sizeof(HealthComponent) == 8, "HealthComponent changed: update the scene codec");
_Static_assert(sizeof(SpriteComponent) == 28, "SpriteComponent changed: update the scene codec");
_Static_assert(sizeof(DamageComponent) == 8, "DamageComponent changed: update the scene codec");
_Static_assert(sizeof(ProjectileComponent) == 32, "ProjectileComponent changed: update the scene codec");
_Static_assert(sizeof(LauncherComponent) == 60, "LauncherComponent changed: update the scene codec");
_Static_assert(sizeof(ExtrusionComponent) == 12, "ExtrusionComponent changed: update the scene codec");
_Static_assert(sizeof(LightComponent) == 40, "LightComponent changed: update the scene codec");
_Static_assert(sizeof(TexturesSlot) == 32, "TexturesSlot changed: update the scene codec");
_Static_assert(sizeof(TexturesComponent) == 136, "TexturesComponent changed: update the scene codec");
_Static_assert(sizeof(AmbienceComponent) == 8, "AmbienceComponent changed: update the scene codec");
_Static_assert(sizeof(SunComponent) == 16, "SunComponent changed: update the scene codec");
_Static_assert(sizeof(MeshComponent) == 56, "MeshComponent changed: update the scene codec");
_Static_assert(sizeof(MatterComponent) == 672, "MatterComponent changed: update the scene codec");
_Static_assert(sizeof(MotorComponent) == 8, "MotorComponent changed: update the scene codec");
_Static_assert(sizeof(Substance) == 32, "Substance changed: update the scene codec (Scene_WriteSubstance, Scene_ReadSubstance)");
_Static_assert(sizeof(FluidComponent) == 36, "FluidComponent changed: update the scene codec");

// Outcome of parsing one component object.
typedef enum SceneParseResult
{
    SCENE_PARSE_OK = 0, // Parsed and usable.
    SCENE_PARSE_DROP,   // Well formed but unusable (invalid values): warned, the component is skipped.
    SCENE_PARSE_CONVERTED, // Read as a different component (an old FILL sprite becomes a material): skipped silently.
    SCENE_PARSE_BAD     // Malformed JSON: the whole file is rejected.
} SceneParseResult;

// One row of the codec table.
typedef struct SceneComponentCodec
{
    const char *key;                                               // JSON key under "components" (NULL = not saved).
    void (*write)(SceneWriteCtx *ctx, const void *component);      // Writes the {...} body.
    SceneParseResult (*parse)(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set, EntityComponent *out);
    bool (*bind)(SceneLoadCtx *ctx, SceneComponentSet *set, EntityComponent *component); // NULL = nothing to bind.
    const char *legacy_key; // An older name for the key that is still read when key is absent (NULL = none); never written.
} SceneComponentCodec;

// Text of a boolean for the writer.
static const char *SceneBoolText(bool value)
{
    return value ? "true" : "false";
}

// Live id of a saved id stored in an EntityId field by the parser.
static EntityId SceneRemap(const SceneLoadCtx *ctx, EntityId saved)
{
    return SceneLoad_IdOfSid(ctx, (int)saved);
}

// Template id for a saved template name: unknown or empty falls back to the built-in bolt with a warning.
static ProjectileType SceneResolveTemplate(SceneLoadCtx *ctx, const char *name)
{
    ProjectileType type = PROJECTILE_TEMPLATE_BOLT;
    if (name && name[0] != '\0' && !Projectile_TypeFromName(name, &type))
    {
        SceneLoad_Warn(ctx, "Unknown projectile template '%s'; using the bolt", name);
        type = PROJECTILE_TEMPLATE_BOLT;
    }
    return type;
}

// Shorthand for the parsers: a malformed value rejects the whole file.
#define SCENE_REQUIRE(expression) \
    do                            \
    {                             \
        if (!(expression))        \
        {                         \
            return SCENE_PARSE_BAD; \
        }                         \
    } while (0)

//----------------------------------------------------------------------------------
// Portal
//----------------------------------------------------------------------------------

// Write a portal body. The cooldown entity and remaining frames are transient and not saved.
static void Scene_WritePortal(SceneWriteCtx *ctx, const void *data)
{
    const PortalComponent *portal = (const PortalComponent *)data;
    const char *names[16];
    size_t count = EntityRoleFlags_ToNames(portal->entrant_roles, names, sizeof names / sizeof names[0]);
    SceneWrite_Printf(ctx, "{\"entrant_roles\":");
    SceneWrite_NameArray(ctx, names, count);
    SceneWrite_Printf(ctx, ",\"cooldown_frames\":%d,\"lock_position\":%s,\"owner\":%d,\"destination\":%d}",
                      portal->cooldown_frames, SceneBoolText(portal->lock_position),
                      SceneSid_Of(ctx, portal->owner_id), SceneSid_Of(ctx, portal->portal_destination_id));
}

// Parse a portal. owner and destination stay SAVED ids until bound.
static SceneParseResult Scene_ParsePortal(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                          EntityComponent *out)
{
    (void)set;
    unsigned roles = 0u;
    int unknown = 0, frames = 0, owner = 0, destination = 0;
    bool lock_position = true;
    SCENE_REQUIRE(SceneJson_Flags(json, "entrant_roles", SceneFlag_Role, 0u, &roles, &unknown));
    SCENE_REQUIRE(SceneJson_Int(json, "cooldown_frames", &frames, 0, 0, 100000000));
    SCENE_REQUIRE(SceneJson_Bool(json, "lock_position", &lock_position, true));
    SCENE_REQUIRE(SceneJson_Int(json, "owner", &owner, 0, 0, SCENE_MAX_SID));
    SCENE_REQUIRE(SceneJson_Int(json, "destination", &destination, 0, 0, SCENE_MAX_SID));
    if (unknown > 0)
    {
        SceneLoad_Warn(ctx, "Portal has %d unknown entrant role name(s)", unknown);
    }

    PortalComponentParams params = {.entrant_roles = (EntityRoleFlags)roles, .cooldown_frames = frames,
                                    .lock_position = lock_position};
    if (!PortalComponent_Initialise(&out->data.portal, &params))
    {
        return SCENE_PARSE_DROP;
    }
    out->data.portal.owner_id = (EntityId)owner;
    out->data.portal.portal_destination_id = (EntityId)destination;
    return SCENE_PARSE_OK;
}

// Remap a portal's saved ids to live ids (an unresolved id becomes INVALID_ENTITY_ID).
static bool Scene_BindPortal(SceneLoadCtx *ctx, SceneComponentSet *set, EntityComponent *component)
{
    (void)set;
    component->data.portal.owner_id = SceneRemap(ctx, component->data.portal.owner_id);
    component->data.portal.portal_destination_id = SceneRemap(ctx, component->data.portal.portal_destination_id);
    return true;
}

//----------------------------------------------------------------------------------
// Rotor
//----------------------------------------------------------------------------------

// Write a rotor body.
static void Scene_WriteRotor(SceneWriteCtx *ctx, const void *data)
{
    const RotorComponent *rotor = (const RotorComponent *)data;
    SceneWrite_Printf(ctx, "{\"lock_position\":%s}", SceneBoolText(rotor->lock_position));
}

// Parse a rotor. (Schema 5 files' auto_spin / spin_rate keys are turned into a motor by the migration before this runs.)
static SceneParseResult Scene_ParseRotor(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                         EntityComponent *out)
{
    (void)ctx;
    (void)set;
    RotorComponentParams params = {.lock_position = true};
    SCENE_REQUIRE(SceneJson_Bool(json, "lock_position", &params.lock_position, true));
    return RotorComponent_Initialise(&out->data.rotor, &params) ? SCENE_PARSE_OK : SCENE_PARSE_DROP;
}

//----------------------------------------------------------------------------------
// Gear
//----------------------------------------------------------------------------------

// Write a gear body. pitch_radius is derived and the mesh partners are rebuilt by GearSystem_Update.
static void Scene_WriteGear(SceneWriteCtx *ctx, const void *data)
{
    const GearComponent *gear = (const GearComponent *)data;
    SceneWrite_Printf(ctx, "{\"tooth_count\":%d,\"module\":", gear->tooth_count);
    SceneWrite_Float(ctx, gear->module);
    SceneWrite_Printf(ctx, ",\"lock_position\":%s,\"rotation_sign\":%d}", SceneBoolText(gear->lock_position),
                      gear->rotation_sign < 0 ? -1 : 1);
}

// Parse a gear: authored identity through GearComponent_Initialise (which derives pitch_radius and clears the
// mesh partners), then the saved handedness.
static SceneParseResult Scene_ParseGear(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                        EntityComponent *out)
{
    (void)ctx;
    (void)set;
    GearComponentParams params = {.lock_position = true};
    int rotation_sign = 1;
    SCENE_REQUIRE(SceneJson_Int(json, "tooth_count", &params.tooth_count, 0, 0, 100000));
    SCENE_REQUIRE(SceneJson_Float(json, "module", &params.module, 0.0f));
    SCENE_REQUIRE(SceneJson_Bool(json, "lock_position", &params.lock_position, true));
    SCENE_REQUIRE(SceneJson_Int(json, "rotation_sign", &rotation_sign, 1, -1, 1));
    if (!GearComponent_Initialise(&out->data.gear, &params))
    {
        return SCENE_PARSE_DROP;
    }
    out->data.gear.rotation_sign = rotation_sign < 0 ? -1 : 1;
    return SCENE_PARSE_OK;
}

//----------------------------------------------------------------------------------
// Health
//----------------------------------------------------------------------------------

// Write a health body.
static void Scene_WriteHealth(SceneWriteCtx *ctx, const void *data)
{
    const HealthComponent *health = (const HealthComponent *)data;
    SceneWrite_Printf(ctx, "{\"current\":");
    SceneWrite_Float(ctx, health->current_health);
    SceneWrite_Printf(ctx, ",\"max\":");
    SceneWrite_Float(ctx, health->max_health);
    SceneWrite_Printf(ctx, "}");
}

// Parse health. Current health is restored as saved (not reset to max), then validated.
static SceneParseResult Scene_ParseHealth(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                          EntityComponent *out)
{
    (void)ctx;
    (void)set;
    HealthComponent health = {0};
    SCENE_REQUIRE(SceneJson_Float(json, "max", &health.max_health, HEALTH_DEFAULT_MAX));
    SCENE_REQUIRE(SceneJson_Float(json, "current", &health.current_health, health.max_health));
    if (!HealthComponent_IsValid(&health))
    {
        return SCENE_PARSE_DROP;
    }
    out->data.health = health;
    return SCENE_PARSE_OK;
}

//----------------------------------------------------------------------------------
// Sprite
//----------------------------------------------------------------------------------

// Write a sprite body. Only the texture PATH is saved: texture handles are per run. A sprite with no texture writes an
// empty path, which loads back as a sprite with no texture.
static void Scene_WriteSprite(SceneWriteCtx *ctx, const void *data)
{
    const SpriteComponent *sprite = (const SpriteComponent *)data;
    const char *path = TextureRegistry_GetPath(sprite->texture_id);
    if (!path)
    {
        if (SpriteComponent_HasTexture(sprite))
        {
            ctx->warnings++; // A loaded texture with no recorded path: it cannot be restored.
        }
        path = "";
    }
    SceneWrite_Printf(ctx, "{\"texture\":");
    SceneWrite_String(ctx, path);
    SceneWrite_Printf(ctx, ",\"size\":");
    SceneWrite_Vec2(ctx, sprite->size);
    SceneWrite_Printf(ctx, ",\"offset\":");
    SceneWrite_Vec2(ctx, sprite->offset);
    SceneWrite_Printf(ctx, ",\"tint\":");
    SceneWrite_Colour(ctx, sprite->tint);
    SceneWrite_Printf(ctx, ",\"upright\":%s}", SceneBoolText(sprite->upright));
}

// Copy a texture path into an inline params buffer. Returns false (with a warning) when it is too long to store.
static bool SceneCopyTexturePath(SceneLoadCtx *ctx, const char *path, char *out, size_t out_bytes, const char *what)
{
    if (path && strlen(path) >= out_bytes)
    {
        SceneLoad_Warn(ctx, "A %s texture path is too long; dropped", what);
        return false;
    }
    snprintf(out, out_bytes, "%s", path ? path : "");
    return true;
}

// Parse a sprite into its params (the texture is loaded later, by the binder).
//
// Files saved while sprites had a FILL mode may hold "mode": "fill". That look is now a TEXTURES component, so such a sprite is
// converted: one textures slot (its texture, tint, mapping and tile size) covering TOP and ALL WALLS, and no sprite.
// An explicit "textures" in the same entity is parsed afterwards and replaces it.
static SceneParseResult Scene_ParseSprite(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                          EntityComponent *out)
{
    (void)out;
    const char *path = SceneJson_String(json, "texture");
    SCENE_REQUIRE(SceneJson_Item(json, "texture") == NULL || path != NULL);
    const cJSON *mode_item = SceneJson_Item(json, "mode");
    SCENE_REQUIRE(mode_item == NULL || cJSON_IsString(mode_item));

    if (mode_item && strcmp(mode_item->valuestring, "fill") == 0)
    {
        TexturesSlotParams slot = TexturesSlot_DefaultParams();
        SCENE_REQUIRE(SceneJson_Colour(json, "tint", &slot.tint, slot.tint));
        SCENE_REQUIRE(SceneJson_Float(json, "tile_size", &slot.tile_size, slot.tile_size));
        const cJSON *mapping_item = SceneJson_Item(json, "mapping");
        SCENE_REQUIRE(mapping_item == NULL || cJSON_IsString(mapping_item));
        if (mapping_item && !TexturesMapping_FromName(mapping_item->valuestring, &slot.mapping))
        {
            SceneLoad_Warn(ctx, "Unknown sprite mapping '%s'; using stretch", mapping_item->valuestring);
        }
        if (!SceneCopyTexturePath(ctx, path, slot.texture_path, sizeof slot.texture_path, "sprite"))
        {
            return SCENE_PARSE_DROP;
        }
        set->textures_params = (TexturesComponentParams){.slot_count = 1};
        set->textures_params.slots[0] = slot;
        set->items[ENTITY_COMPONENT_TEXTURES].type = ENTITY_COMPONENT_TEXTURES;
        set->present |= 1u << ENTITY_COMPONENT_TEXTURES;
        return SCENE_PARSE_CONVERTED;
    }

    SpriteComponentParams *params = &set->sprite_params;
    *params = (SpriteComponentParams){0};
    SCENE_REQUIRE(SceneJson_Vec2(json, "size", &params->size, (Vector2d){1.0f, 1.0f}));
    SCENE_REQUIRE(SceneJson_Vec2(json, "offset", &params->offset, (Vector2d){0.0f, 0.0f}));
    SCENE_REQUIRE(SceneJson_Colour(json, "tint", &params->tint, (ColourRgba){255, 255, 255, 255}));
    SCENE_REQUIRE(SceneJson_Bool(json, "upright", &params->upright, false));
    // An empty (or absent) path is a sprite with no texture yet, kept as such; an over-long one cannot be stored.
    return SceneCopyTexturePath(ctx, path, params->texture_path, sizeof params->texture_path, "sprite")
               ? SCENE_PARSE_OK
               : SCENE_PARSE_DROP;
}
// Load the sprite's texture through the registry and build the component. A texture that fails to load drops the
// sprite; a sprite with no texture path is kept without one.
static bool Scene_BindSprite(SceneLoadCtx *ctx, SceneComponentSet *set, EntityComponent *component)
{
    if (!SpriteComponent_Initialise(&component->data.sprite, &set->sprite_params) ||
        !SpriteComponent_IsValid(&component->data.sprite))
    {
        SceneLoad_Warn(ctx, "Sprite texture '%s' could not be loaded; sprite dropped", set->sprite_params.texture_path);
        return false;
    }
    return true;
}

//----------------------------------------------------------------------------------
// Material
//----------------------------------------------------------------------------------

// Write a material: one object per slot. Texture PATHS are saved (handles are per run); a slot with no texture writes
// an empty path and loads back without one.
static void Scene_WriteTextures(SceneWriteCtx *ctx, const void *data)
{
    const TexturesComponent *textures = (const TexturesComponent *)data;
    SceneWrite_Printf(ctx, "{\"slots\":[");
    for (int i = 0; i < textures->slot_count; i++)
    {
        const TexturesSlot *slot = &textures->slots[i];
        const char *path = TextureRegistry_GetPath(slot->texture_id);
        if (!path)
        {
            if (slot->texture_id != INVALID_TEXTURE_ID)
            {
                ctx->warnings++; // A loaded texture with no recorded path: it cannot be restored.
            }
            path = "";
        }
        const char *mapping_name = TexturesMapping_ToName((TexturesMapping)slot->mapping);
        SceneWrite_Printf(ctx, "%s{\"texture\":", i > 0 ? "," : "");
        SceneWrite_String(ctx, path);
        SceneWrite_Printf(ctx, ",\"mapping\":");
        SceneWrite_String(ctx, mapping_name ? mapping_name : "stretch");
        SceneWrite_Printf(ctx, ",\"tile_size\":");
        SceneWrite_Float(ctx, slot->tile_size);
        SceneWrite_Printf(ctx, ",\"tint\":");
        SceneWrite_Colour(ctx, slot->tint);
        if (slot->colour.a > 0) // A slot with no colour writes none (it shows the entity's fill colour)
        {
            SceneWrite_Printf(ctx, ",\"colour\":");
            SceneWrite_Colour(ctx, slot->colour);
        }
        SceneWrite_Printf(ctx, ",\"top\":%s,\"all_walls\":%s,\"walls\":[",
                          SceneBoolText((slot->covers & TEXTURES_COVERS_TOP) != 0),
                          SceneBoolText((slot->covers & TEXTURES_COVERS_ALL_WALLS) != 0));
        bool first_wall = true;
        for (int wall = 0; wall < 64; wall++)
        {
            if ((slot->walls >> wall) & 1u)
            {
                SceneWrite_Printf(ctx, first_wall ? "%d" : ",%d", wall);
                first_wall = false;
            }
        }
        SceneWrite_Printf(ctx, "]}");
    }
    SceneWrite_Printf(ctx, "]}");
}

// Parse one textures slot object into params. Every key is optional; an unknown mapping warns and uses STRETCH, and a
// wall number outside 0 .. 63 warns and is ignored.
static SceneParseResult Scene_ParseTexturesSlot(SceneLoadCtx *ctx, const cJSON *json, TexturesSlotParams *out)
{
    SCENE_REQUIRE(cJSON_IsObject(json));
    TexturesSlotParams slot = TexturesSlot_DefaultParams();
    const char *path = SceneJson_String(json, "texture");
    SCENE_REQUIRE(SceneJson_Item(json, "texture") == NULL || path != NULL);
    SCENE_REQUIRE(SceneJson_Colour(json, "tint", &slot.tint, slot.tint));
    SCENE_REQUIRE(SceneJson_Colour(json, "colour", &slot.colour, slot.colour)); // absent = none
    SCENE_REQUIRE(SceneJson_Float(json, "tile_size", &slot.tile_size, slot.tile_size));
    bool top = true;
    bool all_walls = true;
    SCENE_REQUIRE(SceneJson_Bool(json, "top", &top, true));
    SCENE_REQUIRE(SceneJson_Bool(json, "all_walls", &all_walls, true));
    slot.covers = (uint8_t)((top ? TEXTURES_COVERS_TOP : 0u) | (all_walls ? TEXTURES_COVERS_ALL_WALLS : 0u));

    const cJSON *mapping_item = SceneJson_Item(json, "mapping");
    SCENE_REQUIRE(mapping_item == NULL || cJSON_IsString(mapping_item));
    if (mapping_item && !TexturesMapping_FromName(mapping_item->valuestring, &slot.mapping))
    {
        SceneLoad_Warn(ctx, "Unknown texture mapping '%s'; using stretch", mapping_item->valuestring);
    }

    const cJSON *walls_item = SceneJson_Item(json, "walls");
    SCENE_REQUIRE(walls_item == NULL || cJSON_IsArray(walls_item));
    const cJSON *wall_item = NULL;
    cJSON_ArrayForEach(wall_item, walls_item)
    {
        SCENE_REQUIRE(cJSON_IsNumber(wall_item));
        double wall = wall_item->valuedouble;
        if (wall < 0.0 || wall > 63.0 || wall != floor(wall))
        {
            SceneLoad_Warn(ctx, "A wall number in a textures component must be a whole number 0 to 63; ignored");
            continue;
        }
        slot.walls |= (uint64_t)1u << (int)wall;
    }

    if (!SceneCopyTexturePath(ctx, path, slot.texture_path, sizeof slot.texture_path, "textures"))
    {
        return SCENE_PARSE_DROP;
    }
    *out = slot;
    return SCENE_PARSE_OK;
}

// Parse a textures component into its params (the textures are loaded later, by the binder). Slots past TEXTURES_MAX_SLOTS are
// dropped with a warning; a slot with an over-long path drops the whole material.
static SceneParseResult Scene_ParseTextures(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                            EntityComponent *out)
{
    (void)out;
    const cJSON *slots = SceneJson_Item(json, "slots");
    SCENE_REQUIRE(slots == NULL || cJSON_IsArray(slots));
    TexturesComponentParams params = {0};
    const cJSON *slot_json = NULL;
    cJSON_ArrayForEach(slot_json, slots)
    {
        if (params.slot_count == TEXTURES_MAX_SLOTS)
        {
            SceneLoad_Warn(ctx, "A textures component has more than %d slots; the rest were dropped", TEXTURES_MAX_SLOTS);
            break;
        }
        SceneParseResult result = Scene_ParseTexturesSlot(ctx, slot_json, &params.slots[params.slot_count]);
        if (result != SCENE_PARSE_OK)
        {
            return result;
        }
        params.slot_count++;
    }
    set->textures_params = params;
    return SCENE_PARSE_OK;
}

// Load the slots' textures through the registry and build the component. A texture that fails to load keeps its slot
// (and settings) without a texture, with a warning.
static bool Scene_BindTextures(SceneLoadCtx *ctx, SceneComponentSet *set, EntityComponent *component)
{
    int failed = 0;
    if (!TexturesComponent_Initialise(&component->data.textures, &set->textures_params, &failed))
    {
        SceneLoad_Warn(ctx, "A textures component could not be built; dropped");
        return false;
    }
    if (failed > 0)
    {
        SceneLoad_Warn(ctx, "%d texture(s) could not be loaded; those slots have no texture", failed);
    }
    return true;
}

//----------------------------------------------------------------------------------
// Damage
//----------------------------------------------------------------------------------

// Write a damage body.
static void Scene_WriteDamage(SceneWriteCtx *ctx, const void *data)
{
    const DamageComponent *damage = (const DamageComponent *)data;
    const char *type_name = DamageType_ToName(damage->type);
    SceneWrite_Printf(ctx, "{\"amount\":");
    SceneWrite_Float(ctx, damage->amount);
    SceneWrite_Printf(ctx, ",\"type\":");
    SceneWrite_String(ctx, type_name ? type_name : "physical");
    SceneWrite_Printf(ctx, "}");
}

// Parse a damage component.
static SceneParseResult Scene_ParseDamage(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                          EntityComponent *out)
{
    (void)set;
    DamageComponentParams params = {.amount = 0.0f, .type = DAMAGE_TYPE_PHYSICAL};
    SCENE_REQUIRE(SceneJson_Float(json, "amount", &params.amount, 0.0f));
    const cJSON *type_item = SceneJson_Item(json, "type");
    SCENE_REQUIRE(type_item == NULL || cJSON_IsString(type_item));
    if (type_item && !DamageType_FromName(type_item->valuestring, &params.type))
    {
        SceneLoad_Warn(ctx, "Unknown damage type '%s'; using physical", type_item->valuestring);
        params.type = DAMAGE_TYPE_PHYSICAL;
    }
    return DamageComponent_Initialise(&out->data.damage, &params) ? SCENE_PARSE_OK : SCENE_PARSE_DROP;
}

//----------------------------------------------------------------------------------
// Projectile
//----------------------------------------------------------------------------------

// Write a projectile body. The template is saved by NAME (the table index is only stable within a run), and
// lifetime_remaining is saved so a bolt in flight keeps its remaining life. recent_hits is transient.
static void Scene_WriteProjectile(SceneWriteCtx *ctx, const void *data)
{
    const ProjectileComponent *projectile = (const ProjectileComponent *)data;
    SceneWrite_Printf(ctx, "{\"owner\":%d,\"pierce\":%d,\"lifetime\":", SceneSid_Of(ctx, projectile->owner_id),
                      projectile->pierce_remaining);
    SceneWrite_Float(ctx, projectile->lifetime_remaining);
    SceneWrite_Printf(ctx, ",\"template\":");
    SceneWrite_String(ctx, Projectile_TemplateName(projectile->template_id));
    SceneWrite_Printf(ctx, "}");
}

// Parse a projectile. The owner stays a SAVED id until bound.
static SceneParseResult Scene_ParseProjectile(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                              EntityComponent *out)
{
    (void)set;
    ProjectileComponentParams params = {0};
    int owner = 0;
    SCENE_REQUIRE(SceneJson_Int(json, "owner", &owner, 0, 0, SCENE_MAX_SID));
    SCENE_REQUIRE(SceneJson_Int(json, "pierce", &params.pierce_count, 0, 0, 1000000));
    SCENE_REQUIRE(SceneJson_Float(json, "lifetime", &params.lifetime_seconds, 0.0f));
    const cJSON *template_item = SceneJson_Item(json, "template");
    SCENE_REQUIRE(template_item == NULL || cJSON_IsString(template_item));
    params.template_id = SceneResolveTemplate(ctx, template_item ? template_item->valuestring : NULL);
    params.owner_id = (EntityId)owner;
    return ProjectileComponent_Initialise(&out->data.projectile, &params) ? SCENE_PARSE_OK : SCENE_PARSE_DROP;
}

// Remap a projectile's owner.
static bool Scene_BindProjectile(SceneLoadCtx *ctx, SceneComponentSet *set, EntityComponent *component)
{
    (void)set;
    component->data.projectile.owner_id = SceneRemap(ctx, component->data.projectile.owner_id);
    return true;
}

//----------------------------------------------------------------------------------
// Launcher
//----------------------------------------------------------------------------------

// Write a launcher body (template by name; cooldown_remaining saved so a shot in progress is not skipped).
static void Scene_WriteLauncher(SceneWriteCtx *ctx, const void *data)
{
    const LauncherComponent *launcher = (const LauncherComponent *)data;
    const char *mode_name = LauncherAimMode_ToName(launcher->aim_mode);
    SceneWrite_Printf(ctx, "{\"aim_mode\":");
    SceneWrite_String(ctx, mode_name ? mode_name : "local");
    SceneWrite_Printf(ctx, ",\"aim_angle\":");
    SceneWrite_Float(ctx, launcher->aim_angle);
    SceneWrite_Printf(ctx, ",\"muzzle_distance\":");
    SceneWrite_Float(ctx, launcher->muzzle_distance);
    SceneWrite_Printf(ctx, ",\"template\":");
    SceneWrite_String(ctx, Projectile_TemplateName(launcher->projectile_type));
    SceneWrite_Printf(ctx, ",\"cooldown\":");
    SceneWrite_Float(ctx, launcher->cooldown);
    SceneWrite_Printf(ctx, ",\"cooldown_remaining\":");
    SceneWrite_Float(ctx, launcher->cooldown_remaining);
    SceneWrite_Printf(ctx, ",\"recoil_factor\":");
    SceneWrite_Float(ctx, launcher->recoil_factor);
    SceneWrite_Printf(ctx, ",\"muzzle_energy\":");
    SceneWrite_Float(ctx, launcher->muzzle_energy);
    SceneWrite_Printf(ctx, ",\"elevation\":");
    SceneWrite_Float(ctx, launcher->elevation);
    SceneWrite_Printf(ctx, ",\"pitch_limit\":");
    SceneWrite_Float(ctx, launcher->pitch_limit);
    const char *fire_mode_name = LauncherFireMode_ToName(launcher->fire_mode);
    SceneWrite_Printf(ctx, ",\"fire_mode\":");
    SceneWrite_String(ctx, fire_mode_name ? fire_mode_name : "single");
    SceneWrite_Printf(ctx, ",\"muzzle_offset\":");
    SceneWrite_Vec3(ctx, launcher->muzzle_offset);
    SceneWrite_Printf(ctx, ",\"target\":%d}", SceneSid_Of(ctx, launcher->target_id));
}

// Parse a launcher. The target stays a SAVED id until bound.
static SceneParseResult Scene_ParseLauncher(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                            EntityComponent *out)
{
    (void)set;
    LauncherComponentParams params = LauncherComponent_DefaultParams();
    float cooldown_remaining = 0.0f;
    int target = 0;
    SCENE_REQUIRE(SceneJson_Float(json, "aim_angle", &params.aim_angle, params.aim_angle));
    SCENE_REQUIRE(SceneJson_Float(json, "muzzle_distance", &params.muzzle_distance, params.muzzle_distance));
    SCENE_REQUIRE(SceneJson_Float(json, "cooldown", &params.cooldown, params.cooldown));
    SCENE_REQUIRE(SceneJson_Float(json, "cooldown_remaining", &cooldown_remaining, 0.0f));
    SCENE_REQUIRE(SceneJson_Float(json, "recoil_factor", &params.recoil_factor, params.recoil_factor));
    SCENE_REQUIRE(SceneJson_Float(json, "muzzle_energy", &params.muzzle_energy, params.muzzle_energy));
    SCENE_REQUIRE(SceneJson_Float(json, "elevation", &params.elevation, params.elevation)); // absent = flat (older files)
    SCENE_REQUIRE(SceneJson_Float(json, "pitch_limit", &params.pitch_limit, params.pitch_limit)); // absent = aims freely
    SCENE_REQUIRE(SceneJson_Int(json, "target", &target, 0, 0, SCENE_MAX_SID));
    const cJSON *mode_item = SceneJson_Item(json, "aim_mode");
    const cJSON *template_item = SceneJson_Item(json, "template");
    SCENE_REQUIRE(mode_item == NULL || cJSON_IsString(mode_item));
    SCENE_REQUIRE(template_item == NULL || cJSON_IsString(template_item));
    if (mode_item && !LauncherAimMode_FromName(mode_item->valuestring, &params.aim_mode))
    {
        SceneLoad_Warn(ctx, "Unknown launcher aim mode '%s'; using local", mode_item->valuestring);
        params.aim_mode = LAUNCHER_AIM_LOCAL;
    }
    SCENE_REQUIRE(SceneJson_Vec3Checked(json, "muzzle_offset", &params.muzzle_offset, params.muzzle_offset, false)); // absent = none
    const cJSON *fire_mode_item = SceneJson_Item(json, "fire_mode"); // Absent = single
    SCENE_REQUIRE(fire_mode_item == NULL || cJSON_IsString(fire_mode_item));
    if (fire_mode_item && !LauncherFireMode_FromName(fire_mode_item->valuestring, &params.fire_mode))
    {
        SceneLoad_Warn(ctx, "Unknown launcher fire mode '%s'; using single", fire_mode_item->valuestring);
        params.fire_mode = LAUNCHER_FIRE_SINGLE;
    }
    params.projectile_type = SceneResolveTemplate(ctx, template_item ? template_item->valuestring : NULL);
    params.target_id = (EntityId)target;

    if (!LauncherComponent_Initialise(&out->data.launcher, &params))
    {
        return SCENE_PARSE_DROP;
    }
    // Initialise starts the runtime cooldown at zero; restore the saved value, then re-validate.
    out->data.launcher.cooldown_remaining = cooldown_remaining;
    return LauncherComponent_IsValid(&out->data.launcher) ? SCENE_PARSE_OK : SCENE_PARSE_DROP;
}

// Remap a launcher's target (TARGET aim mode).
static bool Scene_BindLauncher(SceneLoadCtx *ctx, SceneComponentSet *set, EntityComponent *component)
{
    (void)set;
    component->data.launcher.target_id = SceneRemap(ctx, component->data.launcher.target_id);
    return true;
}

//----------------------------------------------------------------------------------
// Extrusion
//----------------------------------------------------------------------------------

// Write an extrusion body: its height and profile (box, taper, dome, sphere) with the taper's top scale and the curved
// profiles' segment count.
static void Scene_WriteExtrusion(SceneWriteCtx *ctx, const void *data)
{
    const ExtrusionComponent *extrusion = (const ExtrusionComponent *)data;
    const char *profile_name = ExtrusionProfile_ToName((ExtrusionProfile)extrusion->profile);
    SceneWrite_Printf(ctx, "{\"height\":");
    SceneWrite_Float(ctx, extrusion->height);
    SceneWrite_Printf(ctx, ",\"profile\":");
    SceneWrite_String(ctx, profile_name ? profile_name : "box");
    SceneWrite_Printf(ctx, ",\"top_scale\":");
    SceneWrite_Float(ctx, extrusion->top_scale);
    SceneWrite_Printf(ctx, ",\"segments\":%d}", (int)extrusion->segments);
}

// Parse an extrusion. Older files hold only the height: they load as a BOX (straight walls), as they always drew. An
// unknown profile name warns and uses BOX.
static SceneParseResult Scene_ParseExtrusion(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                             EntityComponent *out)
{
    (void)set;
    ExtrusionComponentParams params = {.top_scale = EXTRUSION_DEFAULT_TOP_SCALE,
                                       .profile = EXTRUSION_PROFILE_BOX,
                                       .segments = EXTRUSION_DEFAULT_SEGMENTS};
    SCENE_REQUIRE(SceneJson_Float(json, "height", &params.height, 0.0f));
    SCENE_REQUIRE(SceneJson_Float(json, "top_scale", &params.top_scale, params.top_scale));
    SCENE_REQUIRE(SceneJson_Int(json, "segments", &params.segments, params.segments, EXTRUSION_MIN_SEGMENTS,
                                EXTRUSION_MAX_SEGMENTS));
    const cJSON *profile_item = SceneJson_Item(json, "profile");
    SCENE_REQUIRE(profile_item == NULL || cJSON_IsString(profile_item));
    if (profile_item && !ExtrusionProfile_FromName(profile_item->valuestring, &params.profile))
    {
        SceneLoad_Warn(ctx, "Unknown extrusion profile '%s'; using box", profile_item->valuestring);
    }
    return ExtrusionComponent_Initialise(&out->data.extrusion, &params) ? SCENE_PARSE_OK : SCENE_PARSE_DROP;
}

//----------------------------------------------------------------------------------
// Light
//----------------------------------------------------------------------------------

// Write a light body (a point light).
static void Scene_WriteLight(SceneWriteCtx *ctx, const void *data)
{
    const LightComponent *light = (const LightComponent *)data;
    SceneWrite_Printf(ctx, "{\"colour\":");
    SceneWrite_Colour(ctx, light->colour);
    SceneWrite_Printf(ctx, ",\"radius\":");
    SceneWrite_Float(ctx, light->radius);
    SceneWrite_Printf(ctx, ",\"intensity\":");
    SceneWrite_Float(ctx, light->intensity);
    const char *anchor_name = LightAnchor_ToName(light->anchor);
    SceneWrite_Printf(ctx, ",\"anchor\":");
    SceneWrite_String(ctx, anchor_name ? anchor_name : "base");
    SceneWrite_Printf(ctx, ",\"height\":");
    SceneWrite_Float(ctx, light->height_offset);
    // Written only when it is not 0: a light saved before falloff existed has no key and loads as 0, the straight-line
    // fade it always had (a NEW light starts at LightComponent_DefaultParams, softer).
    if (light->falloff != 0.0f)
    {
        SceneWrite_Printf(ctx, ",\"falloff\":");
        SceneWrite_Float(ctx, light->falloff);
    }
    // A spot light's cone, only when it has one (a point light has no cone and a file without the keys loads as a point
    // light).
    if (LightComponent_IsSpot(light))
    {
        SceneWrite_Printf(ctx, ",\"cone_angle\":");
        SceneWrite_Float(ctx, light->cone_angle);
        SceneWrite_Printf(ctx, ",\"cone_softness\":");
        SceneWrite_Float(ctx, light->cone_softness);
        SceneWrite_Printf(ctx, ",\"heading\":");
        SceneWrite_Float(ctx, light->heading);
        SceneWrite_Printf(ctx, ",\"pitch\":");
        SceneWrite_Float(ctx, light->pitch);
    }
    SceneWrite_Printf(ctx, "}");
}

// Parse a light. A missing key takes the lamp default (except "falloff": absent means 0); values outside their range
// drop the component. Keys a point
// light does not have (an older file's type, heading and other sun values) are ignored.
static SceneParseResult Scene_ParseLight(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                         EntityComponent *out)
{
    (void)ctx;
    (void)set;
    LightComponentParams params = LightComponent_DefaultParams();
    SCENE_REQUIRE(SceneJson_Colour(json, "colour", &params.colour, params.colour));
    SCENE_REQUIRE(SceneJson_Float(json, "radius", &params.radius, params.radius));
    SCENE_REQUIRE(SceneJson_Float(json, "intensity", &params.intensity, params.intensity));
    // Where a point light sits: absent in older files, whose lights are on the ground (BASE, no offset).
    const char *anchor_name = SceneJson_String(json, "anchor");
    if (anchor_name && !LightAnchor_FromName(anchor_name, &params.anchor))
    {
        return SCENE_PARSE_DROP;
    }
    SCENE_REQUIRE(SceneJson_Float(json, "height", &params.height_offset, params.height_offset));
    // Falloff: a file written before it existed has no key, and its lights must keep the straight-line fade they had.
    SCENE_REQUIRE(SceneJson_Float(json, "falloff", &params.falloff, 0.0f));
    // A spot light's cone: absent keys mean a point light (angle 0), then the defaults of a cone.
    SCENE_REQUIRE(SceneJson_Float(json, "cone_angle", &params.cone_angle, params.cone_angle));
    SCENE_REQUIRE(SceneJson_Float(json, "cone_softness", &params.cone_softness, params.cone_softness));
    SCENE_REQUIRE(SceneJson_Float(json, "heading", &params.heading, params.heading));
    SCENE_REQUIRE(SceneJson_Float(json, "pitch", &params.pitch, params.pitch));
    // An older file's "glow" (the light's own emissive core, since replaced by the body's "emissive") is ignored.
    return LightComponent_Initialise(&out->data.light, &params) ? SCENE_PARSE_OK : SCENE_PARSE_DROP;
}
// Write an ambience body (a world's ambient light).
static void Scene_WriteAmbience(SceneWriteCtx *ctx, const void *data)
{
    const AmbienceComponent *ambience = (const AmbienceComponent *)data;
    SceneWrite_Printf(ctx, "{\"darkness\":");
    SceneWrite_Float(ctx, ambience->darkness);
    SceneWrite_Printf(ctx, ",\"colour\":");
    SceneWrite_Colour(ctx, ambience->colour);
    SceneWrite_Printf(ctx, "}");
}

// Parse an ambience. A missing key takes the default; a darkness outside 0 .. 1 drops the component.
static SceneParseResult Scene_ParseAmbience(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                            EntityComponent *out)
{
    (void)ctx;
    (void)set;
    AmbienceComponentParams params = AmbienceComponent_DefaultParams();
    SCENE_REQUIRE(SceneJson_Float(json, "darkness", &params.darkness, params.darkness));
    SCENE_REQUIRE(SceneJson_Colour(json, "colour", &params.colour, params.colour));
    return AmbienceComponent_Initialise(&out->data.ambience, &params) ? SCENE_PARSE_OK : SCENE_PARSE_DROP;
}

// Write a sun body (a world's directional light; heading in radians, as stored).
static void Scene_WriteSun(SceneWriteCtx *ctx, const void *data)
{
    const SunComponent *sun = (const SunComponent *)data;
    SceneWrite_Printf(ctx, "{\"heading\":");
    SceneWrite_Float(ctx, sun->heading);
    SceneWrite_Printf(ctx, ",\"elevation\":");
    SceneWrite_Float(ctx, sun->elevation);
    SceneWrite_Printf(ctx, ",\"strength\":");
    SceneWrite_Float(ctx, sun->strength);
    SceneWrite_Printf(ctx, ",\"ambient\":");
    SceneWrite_Float(ctx, sun->ambient);
    SceneWrite_Printf(ctx, "}");
}

// Parse a sun. A missing key takes the default; a value outside its range drops the component. (Files saved before
// elevation existed are given an elevation by the schema 2 to 3 migration, so the parser needs no special case.)
static SceneParseResult Scene_ParseSun(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                       EntityComponent *out)
{
    (void)ctx;
    (void)set;
    SunComponentParams params = SunComponent_DefaultParams();
    SCENE_REQUIRE(SceneJson_Float(json, "heading", &params.heading, params.heading));
    SCENE_REQUIRE(SceneJson_Float(json, "elevation", &params.elevation, params.elevation));
    SCENE_REQUIRE(SceneJson_Float(json, "strength", &params.strength, params.strength));
    SCENE_REQUIRE(SceneJson_Float(json, "ambient", &params.ambient, params.ambient));
    return SunComponent_Initialise(&out->data.sun, &params) ? SCENE_PARSE_OK : SCENE_PARSE_DROP;
}

//----------------------------------------------------------------------------------
// Mesh
//----------------------------------------------------------------------------------

// Read the [x,y,z] member `key` into *out (`fallback` when absent). False when it is present but not three numbers.
// Lenient about non-finite values (the mode this codec has always had); see SceneJson_Vec3Checked.
static bool Scene_ReadVec3(const cJSON *json, const char *key, Vector3d *out, Vector3d fallback)
{
    return SceneJson_Vec3Checked(json, key, out, fallback, false);
}

// Write a mesh body. Only the mesh's PATH is saved (handles are per run); one with no mesh writes an empty path.
static void Scene_WriteMesh(SceneWriteCtx *ctx, const void *data)
{
    const MeshComponent *mesh = (const MeshComponent *)data;
    const char *path = MeshRegistry_GetPath(mesh->mesh_id);
    if (!path)
    {
        if (MeshComponent_HasMesh(mesh))
        {
            ctx->warnings++; // A loaded mesh with no recorded path: it cannot be restored.
        }
        path = "";
    }
    SceneWrite_Printf(ctx, "{\"path\":");
    SceneWrite_String(ctx, path);
    SceneWrite_Printf(ctx, ",\"scale\":");
    SceneWrite_Vec3(ctx, mesh->scale);
    SceneWrite_Printf(ctx, ",\"offset\":");
    SceneWrite_Vec3(ctx, mesh->offset);
    SceneWrite_Printf(ctx, ",\"tint\":");
    SceneWrite_Colour(ctx, mesh->tint);
    SceneWrite_Printf(ctx, ",\"y_up\":%s", SceneBoolText(mesh->y_up));
    SceneWrite_Printf(ctx, ",\"forward\":\"%s\"", MeshForward_Name(mesh->forward));
    // The animation: the clip by name (handles are per run; "" for none), where it is and how it plays.
    const MeshComponentParams params = MeshComponent_ParamsOf(mesh);
    SceneWrite_Printf(ctx, ",\"clip\":");
    SceneWrite_String(ctx, params.clip);
    SceneWrite_Printf(ctx, ",\"time\":");
    SceneWrite_Float(ctx, mesh->time);
    SceneWrite_Printf(ctx, ",\"speed\":");
    SceneWrite_Float(ctx, mesh->speed);
    SceneWrite_Printf(ctx, ",\"playing\":%s}", SceneBoolText(mesh->playing));
}

// Parse a mesh into its params (the file is loaded later, by the binder). A missing key takes the default.
static SceneParseResult Scene_ParseMesh(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                        EntityComponent *out)
{
    (void)out;
    MeshComponentParams *params = &set->mesh_params;
    *params = MeshComponent_DefaultParams();
    const char *path = SceneJson_String(json, "path");
    SCENE_REQUIRE(SceneJson_Item(json, "path") == NULL || path != NULL);
    SCENE_REQUIRE(Scene_ReadVec3(json, "scale", &params->scale, params->scale));
    SCENE_REQUIRE(Scene_ReadVec3(json, "offset", &params->offset, params->offset));
    SCENE_REQUIRE(SceneJson_Colour(json, "tint", &params->tint, params->tint));
    SCENE_REQUIRE(SceneJson_Bool(json, "y_up", &params->y_up, params->y_up));
    // A missing "forward" keeps the default (+x, the engine's forward).
    const char *forward = SceneJson_String(json, "forward");
    SCENE_REQUIRE(SceneJson_Item(json, "forward") == NULL || (forward != NULL && MeshForward_Parse(forward, &params->forward)));
    const char *clip = SceneJson_String(json, "clip");
    SCENE_REQUIRE(SceneJson_Item(json, "clip") == NULL || clip != NULL);
    snprintf(params->clip, sizeof params->clip, "%s", clip ? clip : ""); // A longer name is cut (and then not found)
    SCENE_REQUIRE(SceneJson_Float(json, "time", &params->time, params->time));
    SCENE_REQUIRE(SceneJson_Float(json, "speed", &params->speed, params->speed));
    SCENE_REQUIRE(SceneJson_Bool(json, "playing", &params->playing, params->playing));
    if (path && strlen(path) >= sizeof params->path)
    {
        SceneLoad_Warn(ctx, "A mesh path is too long; dropped");
        return SCENE_PARSE_DROP;
    }
    snprintf(params->path, sizeof params->path, "%s", path ? path : "");
    return SCENE_PARSE_OK;
}

// Load the mesh through the registry and build the component. A mesh that fails to load (or bad numbers) drops the
// component, so the body draws its own shape.
static bool Scene_BindMesh(SceneLoadCtx *ctx, SceneComponentSet *set, EntityComponent *component)
{
    if (!MeshComponent_Initialise(&component->data.mesh, &set->mesh_params))
    {
        SceneLoad_Warn(ctx, "Mesh '%s' could not be loaded; mesh dropped", set->mesh_params.path);
        return false;
    }
    return true;
}

//----------------------------------------------------------------------------------
// Matter
//----------------------------------------------------------------------------------
// A matter body's cell runs are written through this small buffer rather than one formatted print per run: a large,
// damaged body has tens of thousands of runs, and each print formats twice (to measure, then to write). The pairs are
// built here with a plain decimal writer and handed to the output a block at a time (SceneWrite_Text), as the exact
// text "%d,%d" with commas between pairs would give.
typedef struct MatterRunWriter
{
    SceneWriteCtx *ctx;
    char text[4096];
    size_t length;
    bool first; // No pair written yet (no comma before it)
} MatterRunWriter;

// Write `value` (not negative) in decimal at `out`; returns the digits written.
static size_t MatterRun_Decimal(char *out, unsigned int value)
{
    char reversed[10]; // An unsigned int has at most 10 decimal digits
    size_t count = 0;
    do
    {
        reversed[count++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u);
    for (size_t i = 0; i < count; i++)
    {
        out[i] = reversed[count - 1u - i];
    }
    return count;
}

// Append one (material, length) pair, flushing the buffer first when it may not hold it (a pair is at most 22 bytes).
static void MatterRun_Pair(MatterRunWriter *writer, int material, int length)
{
    if (writer->length + 24u > sizeof writer->text)
    {
        SceneWrite_Text(writer->ctx, writer->text, writer->length);
        writer->length = 0;
    }
    if (!writer->first)
    {
        writer->text[writer->length++] = ',';
    }
    writer->first = false;
    writer->length += MatterRun_Decimal(&writer->text[writer->length], (unsigned int)material);
    writer->text[writer->length++] = ',';
    writer->length += MatterRun_Decimal(&writer->text[writer->length], (unsigned int)length);
}

// Write one substance as an object: its eight values (a matter palette entry, or a SUBSTANCE component).
static void Scene_WriteSubstance(SceneWriteCtx *ctx, const Substance *substance)
{
    SceneWrite_Printf(ctx, "{\"density\":");
    SceneWrite_Float(ctx, substance->density);
    SceneWrite_Printf(ctx, ",\"hardness\":");
    SceneWrite_Float(ctx, substance->hardness);
    SceneWrite_Printf(ctx, ",\"brittleness\":");
    SceneWrite_Float(ctx, substance->brittleness);
    SceneWrite_Printf(ctx, ",\"cohesion\":");
    SceneWrite_Float(ctx, substance->cohesion);
    SceneWrite_Printf(ctx, ",\"melting_point\":");
    SceneWrite_Float(ctx, substance->melting_point);
    SceneWrite_Printf(ctx, ",\"variation\":");
    SceneWrite_Float(ctx, substance->variation);
    SceneWrite_Printf(ctx, ",\"grip\":");
    SceneWrite_Float(ctx, substance->grip);
    SceneWrite_Printf(ctx, ",\"bounce\":");
    SceneWrite_Float(ctx, substance->bounce);
    SceneWrite_Printf(ctx, "}");
}
// Write a matter body: its cell size, grid origin and dimensions, the cells as run lengths, its substance and its break
// count ("breaks", which seeds its next break, so a scene and an undo step break the same way again). The cells
// ("cells") are run-length encoded over the linear cell index (x fastest, then y, then z) as (material, length) pairs,
// material 0 being empty, which keeps a block of one material to a few numbers. The body's collider is derived from the
// cells, so it is not saved.
static void Scene_WriteMatter(SceneWriteCtx *ctx, const void *data)
{
    const MatterComponent *matter = (const MatterComponent *)data;
    const MatterGrid *grid = MatterGrid_Get(matter->grid);
    if (!grid)
    {
        ctx->warnings++; // A matter component with no grid cannot be restored; an empty record is dropped on load.
        SceneWrite_Printf(ctx, "{}");
        return;
    }
    SceneWrite_Printf(ctx, "{\"cell_size\":");
    SceneWrite_Float(ctx, grid->cell_size);
    SceneWrite_Printf(ctx, ",\"origin\":");
    SceneWrite_Vec3(ctx, grid->origin);
    SceneWrite_Printf(ctx, ",\"dims\":[%d,%d,%d],\"cells\":[", grid->dim_x, grid->dim_y, grid->dim_z);
    int run_material = MatterGrid_MaterialAt(grid, 0, 0, 0); // The material the current run holds (0 empty)
    int run_length = 0;
    static MatterRunWriter runs; // 4 KB: kept off the stack (the writer runs on one thread)
    runs = (MatterRunWriter){.ctx = ctx, .length = 0, .first = true};
    // Visited in linear index order (x fastest, then y, then z), as the runs are defined; each run is written as a
    // (material, length) pair. Where a row crosses an EMPTY or UNIFORM chunk (no per-cell bits), every cell of that row
    // segment holds the chunk's one material, so the whole segment (up to 16 cells) is taken in one step instead of
    // cell by cell: most of a large, lightly damaged body is such chunks.
    for (int z = 0; z < grid->dim_z; z++)
    {
        for (int y = 0; y < grid->dim_y; y++)
        {
            for (int x = 0; x < grid->dim_x;)
            {
                const MatterChunk *chunk = MatterGrid_ChunkOf(grid, x, y, z);
                int span = 1;
                int material;
                if (!chunk->cells)
                {
                    // To the end of the chunk's row, or of the grid's for an edge chunk.
                    const int chunk_end = (x | MATTER_CHUNK_MASK) + 1;
                    span = ((chunk_end < grid->dim_x) ? chunk_end : grid->dim_x) - x;
                    material = chunk->material;
                }
                else
                {
                    material = MatterGrid_MaterialAt(grid, x, y, z);
                }
                if (material != run_material)
                {
                    MatterRun_Pair(&runs, run_material, run_length); // The run that ended
                    run_material = material;
                    run_length = 0;
                }
                run_length += span;
                x += span;
            }
        }
    }
    MatterRun_Pair(&runs, run_material, run_length); // The last run
    SceneWrite_Text(ctx, runs.text, runs.length);
    // The palette: one substance object per material, material 1 first.
    SceneWrite_Printf(ctx, "],\"palette\":[");
    for (int i = 0; i < matter->palette.count; i++)
    {
        SceneWrite_Printf(ctx, (i == 0) ? "" : ",");
        Scene_WriteSubstance(ctx, &matter->palette.entries[i]);
    }
    // The looks, one per material in the same order: the texture by its path ("" for none), the colour (alpha 0: the
    // object's fill colour) and the variety.
    SceneWrite_Printf(ctx, "],\"looks\":[");
    for (int i = 0; i < matter->palette.count; i++)
    {
        const MatterLook *look = &matter->palette.looks[i];
        const char *path = TextureRegistry_GetPath(look->texture_id);
        if (!path)
        {
            ctx->warnings += (look->texture_id != INVALID_TEXTURE_ID) ? 1 : 0; // A texture with no path cannot be restored
            path = "";
        }
        SceneWrite_Printf(ctx, (i == 0) ? "{\"texture\":" : ",{\"texture\":");
        SceneWrite_String(ctx, path);
        SceneWrite_Printf(ctx, ",\"colour\":");
        SceneWrite_Colour(ctx, look->colour);
        SceneWrite_Printf(ctx, ",\"variety\":");
        SceneWrite_Float(ctx, look->variety);
        SceneWrite_Printf(ctx, "}");
    }
    SceneWrite_Printf(ctx, "],\"breaks\":%u}", (unsigned)matter->break_count);
}

// Read one substance object into *s (a missing key keeps the value already in *s). False for a malformed value.
static bool Scene_ReadSubstance(const cJSON *json, Substance *s)
{
    return SceneJson_Float(json, "density", &s->density, s->density) &&
           SceneJson_Float(json, "hardness", &s->hardness, s->hardness) &&
           SceneJson_Float(json, "brittleness", &s->brittleness, s->brittleness) &&
           SceneJson_Float(json, "cohesion", &s->cohesion, s->cohesion) &&
           SceneJson_Float(json, "melting_point", &s->melting_point, s->melting_point) &&
           SceneJson_Float(json, "variation", &s->variation, s->variation) &&
           SceneJson_Float(json, "grip", &s->grip, s->grip) && SceneJson_Float(json, "bounce", &s->bounce, s->bounce);
}
// Write a SUBSTANCE component: the substance object.
static void Scene_WriteSubstanceComponent(SceneWriteCtx *ctx, const void *data)
{
    Scene_WriteSubstance(ctx, (const Substance *)data);
}
// Parse a SUBSTANCE component: a missing value takes the default's; a value out of range drops the component.
static SceneParseResult Scene_ParseSubstanceComponent(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                                      EntityComponent *out)
{
    (void)ctx;
    (void)set;
    out->data.substance = Substance_Default();
    return (Scene_ReadSubstance(json, &out->data.substance) && Substance_IsValid(&out->data.substance)) ? SCENE_PARSE_OK
                                                                                                       : SCENE_PARSE_DROP;
}
// Parse a matter body into its params without allocating: the cell size, origin and dimensions are checked against the
// grid's limits, the runs must be whole numbers that add up to the dimensions' cell count with at least one matter cell,
// and the substance must be valid. The runs array itself is kept (not copied) for the binder: the JSON document is alive
// until the whole load has finished, and the binder runs inside it. A mesh parsed before it is dropped (a matter body is
// drawn from its cells).
static SceneParseResult Scene_ParseMatter(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                          EntityComponent *out)
{
    (void)out;
    MatterComponentParams *params = &set->matter_params;
    *params = (MatterComponentParams){.palette = MatterPalette_Single(Substance_Default())};
    SCENE_REQUIRE(SceneJson_Float(json, "cell_size", &params->cell_size, MATTER_DEFAULT_CELL_SIZE));
    SCENE_REQUIRE(Scene_ReadVec3(json, "origin", &params->origin, ZERO_VECTOR_3D));
    // The dimensions: three whole numbers, each at least 1, in as many cells as the grid allows.
    const cJSON *dims = SceneJson_Item(json, "dims");
    SCENE_REQUIRE(cJSON_IsArray(dims) && cJSON_GetArraySize(dims) == 3);
    int *dim[3] = {&params->dim_x, &params->dim_y, &params->dim_z};
    long long cell_count = 1;
    for (int i = 0; i < 3; i++)
    {
        const cJSON *number = cJSON_GetArrayItem(dims, i);
        SCENE_REQUIRE(cJSON_IsNumber(number) && number->valuedouble >= 1.0 && number->valuedouble <= MATTER_MAX_CELLS);
        *dim[i] = (int)number->valuedouble;
        cell_count *= *dim[i];
    }
    const bool in_range = params->cell_size >= MATTER_MIN_CELL_SIZE && params->cell_size <= MATTER_MAX_CELL_SIZE &&
                          isfinite(params->origin.x) && isfinite(params->origin.y) && isfinite(params->origin.z);
    // The materials: "palette" (one substance per material, 1 .. MATTER_MAX_MATERIALS of them), or the single
    // "substance" of scenes saved before materials (material 1). A missing key in a substance takes the default.
    const cJSON *palette = SceneJson_Item(json, "palette");
    const cJSON *substance = SceneJson_Item(json, "substance");
    SCENE_REQUIRE(!palette || (cJSON_IsArray(palette) && cJSON_GetArraySize(palette) >= 1 &&
                               cJSON_GetArraySize(palette) <= MATTER_MAX_MATERIALS));
    SCENE_REQUIRE(!substance || cJSON_IsObject(substance));
    if (palette)
    {
        params->palette.count = 0;
        const cJSON *entry = NULL;
        cJSON_ArrayForEach(entry, palette)
        {
            SCENE_REQUIRE(cJSON_IsObject(entry));
            Substance *s = &params->palette.entries[params->palette.count++];
            *s = Substance_Default();
            SCENE_REQUIRE(Scene_ReadSubstance(entry, s));
        }
    }
    else if (substance)
    {
        SCENE_REQUIRE(Scene_ReadSubstance(substance, &params->palette.entries[0]));
    }
    // The looks (absent in scenes saved before looks: every material keeps the default). The textures are only named
    // here; the binder loads them.
    const cJSON *looks = SceneJson_Item(json, "looks");
    SCENE_REQUIRE(!looks || (cJSON_IsArray(looks) && cJSON_GetArraySize(looks) <= params->palette.count));
    int look_index = 0;
    const cJSON *look_json = NULL;
    cJSON_ArrayForEach(look_json, looks)
    {
        SCENE_REQUIRE(cJSON_IsObject(look_json));
        MatterLook *look = &params->palette.looks[look_index];
        *look = MatterLook_Default();
        const char *path = SceneJson_String(look_json, "texture");
        if (!SceneCopyTexturePath(ctx, path ? path : "", params->look_paths[look_index], sizeof params->look_paths[0],
                                  "matter look"))
        {
            return SCENE_PARSE_DROP;
        }
        SCENE_REQUIRE(SceneJson_Colour(look_json, "colour", &look->colour, look->colour));
        SCENE_REQUIRE(SceneJson_Float(look_json, "variety", &look->variety, look->variety));
        SCENE_REQUIRE(MatterLook_IsValid(look));
        look_index++;
    }
    // The breaks so far (a missing key, as in scenes saved before it existed, is 0): a whole number.
    const cJSON *breaks = SceneJson_Item(json, "breaks");
    SCENE_REQUIRE(!breaks || (cJSON_IsNumber(breaks) && breaks->valuedouble >= 0.0 &&
                              breaks->valuedouble <= (double)UINT32_MAX && breaks->valuedouble == floor(breaks->valuedouble)));
    params->break_count = breaks ? (uint32_t)breaks->valuedouble : 0u;
    // The cells, in one of two forms (both over the linear cell index, x fastest):
    //  - "cells" (current): (material, length) pairs; material 0 .. MATTER_MAX_MATERIALS (0 empty).
    //  - "runs" (scenes saved before materials): alternating empty and matter run lengths from empty; matter is
    //    material 1.
    // Every length is whole and non-negative, and they sum to the cell count.
    params->runs = SceneJson_Item(json, "cells");
    params->runs_have_materials = params->runs != NULL;
    if (!params->runs)
    {
        params->runs = SceneJson_Item(json, "runs");
    }
    SCENE_REQUIRE(cJSON_IsArray(params->runs));
    SCENE_REQUIRE(!params->runs_have_materials || cJSON_GetArraySize(params->runs) % 2 == 0);
    long long total = 0;
    long long matter_cells = 0;
    int index = 0;
    int material = MATTER_NO_MATERIAL; // The material of the run whose length comes next
    int highest_material = MATTER_NO_MATERIAL; // The highest material any cell holds
    const cJSON *run = NULL;
    cJSON_ArrayForEach(run, params->runs)
    {
        SCENE_REQUIRE(cJSON_IsNumber(run) && run->valuedouble == floor(run->valuedouble));
        if (params->runs_have_materials && index % 2 == 0)
        {
            SCENE_REQUIRE(run->valuedouble >= 0.0 && run->valuedouble <= MATTER_MAX_MATERIALS);
            material = (int)run->valuedouble;
            index++;
            continue;
        }
        SCENE_REQUIRE(run->valuedouble >= 0.0 && run->valuedouble <= (double)cell_count);
        if (!params->runs_have_materials)
        {
            material = (index % 2 == 1) ? 1 : MATTER_NO_MATERIAL; // Old form: every second run is matter
        }
        total += (long long)run->valuedouble;
        matter_cells += (material != MATTER_NO_MATERIAL) ? (long long)run->valuedouble : 0;
        if (run->valuedouble > 0.0 && material > highest_material)
        {
            highest_material = material;
        }
        index++;
        SCENE_REQUIRE(total <= cell_count);
    }
    SCENE_REQUIRE(total == cell_count);
    // Every cell's material must name a palette entry (checked as the runs were read: highest_material).
    if (!in_range || cell_count > MATTER_MAX_CELLS || matter_cells == 0 || !MatterPalette_IsValid(&params->palette) ||
        highest_material > params->palette.count)
    {
        return SCENE_PARSE_DROP;
    }
    if (set->present & (1u << ENTITY_COMPONENT_MESH))
    {
        SceneLoad_Warn(ctx, "A matter body cannot also have a mesh; the mesh was dropped");
        set->present &= ~(1u << ENTITY_COMPONENT_MESH);
    }
    return SCENE_PARSE_OK;
}
// Allocate the grid and decode the runs into it (they were validated at parse). A grid that cannot be made drops the
// component.
static bool Scene_BindMatter(SceneLoadCtx *ctx, SceneComponentSet *set, EntityComponent *component)
{
    const MatterComponentParams *params = &set->matter_params;
    const MatterGridId id = MatterGrid_Create(params->dim_x, params->dim_y, params->dim_z, params->cell_size, params->origin);
    MatterGrid *grid = MatterGrid_Get(id);
    if (!grid)
    {
        SceneLoad_Warn(ctx, "A matter grid could not be made; matter dropped");
        return false;
    }
    int cell = 0;
    int index = 0;
    int material = MATTER_NO_MATERIAL; // The material of the run being decoded
    const cJSON *run = NULL;
    cJSON_ArrayForEach(run, params->runs)
    {
        if (params->runs_have_materials && index % 2 == 0)
        {
            material = (int)run->valuedouble; // A pair's first number: the run's material
            index++;
            continue;
        }
        if (!params->runs_have_materials)
        {
            material = (index % 2 == 1) ? 1 : MATTER_NO_MATERIAL; // Old form: every second run is matter
        }
        const int length = (int)run->valuedouble;
        for (int i = 0; i < length; i++, cell++)
        {
            if (material != MATTER_NO_MATERIAL)
            {
                MatterGrid_SetMaterial(grid, cell % grid->dim_x, (cell / grid->dim_x) % grid->dim_y,
                                       cell / (grid->dim_x * grid->dim_y), material);
            }
        }
        index++;
    }
    component->data.matter =
        (MatterComponent){.grid = id, .palette = params->palette, .break_count = params->break_count};
    // The looks' textures, through the registry; one that fails to load leaves that look plain, with a warning.
    for (int i = 0; i < component->data.matter.palette.count; i++)
    {
        MatterLook *look = &component->data.matter.palette.looks[i];
        look->texture_id = INVALID_TEXTURE_ID;
        if (params->look_paths[i][0] != '\0')
        {
            look->texture_id = TextureRegistry_LoadOrGet(params->look_paths[i]);
            if (look->texture_id == INVALID_TEXTURE_ID)
            {
                SceneLoad_Warn(ctx, "Matter look texture '%s' could not be loaded; that material is drawn plain",
                               params->look_paths[i]);
            }
        }
    }
    return true;
}
//----------------------------------------------------------------------------------
// Motor
//----------------------------------------------------------------------------------

// Write a motor body: the target speed (rad/s) and the torque limit (N m).
static void Scene_WriteMotor(SceneWriteCtx *ctx, const void *data)
{
    const MotorComponent *motor = (const MotorComponent *)data;
    SceneWrite_Printf(ctx, "{\"speed\":");
    SceneWrite_Float(ctx, motor->speed);
    SceneWrite_Printf(ctx, ",\"max_torque\":");
    SceneWrite_Float(ctx, motor->max_torque);
    SceneWrite_Printf(ctx, "}");
}

// Parse a motor. A missing key takes the new-motor default; a value out of range drops the component (the warning
// comes from the caller).
static SceneParseResult Scene_ParseMotor(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                        EntityComponent *out)
{
    (void)ctx;
    (void)set;
    MotorComponentParams params = MotorComponent_DefaultParams();
    SCENE_REQUIRE(SceneJson_Float(json, "speed", &params.speed, params.speed));
    SCENE_REQUIRE(SceneJson_Float(json, "max_torque", &params.max_torque, params.max_torque));
    return MotorComponent_Initialise(&out->data.motor, &params) ? SCENE_PARSE_OK : SCENE_PARSE_DROP;
}

//----------------------------------------------------------------------------------
// Fluid
//----------------------------------------------------------------------------------

// Write a container's contents: the fluid by name (entities/fluid_catalogue.h), then its amounts as stored.
static void Scene_WriteFluid(SceneWriteCtx *ctx, const void *data)
{
    const FluidComponent *fluid = (const FluidComponent *)data;
    const FluidType *type = FluidCatalogue_Get(fluid->fluid_type);
    SceneWrite_Printf(ctx, "{\"type\":");
    SceneWrite_String(ctx, type ? type->name : "");
    SceneWrite_Printf(ctx, ",\"capacity\":");
    SceneWrite_Float(ctx, fluid->capacity);
    SceneWrite_Printf(ctx, ",\"liquid\":");
    SceneWrite_Float(ctx, fluid->liquid_volume);
    SceneWrite_Printf(ctx, ",\"gas\":");
    SceneWrite_Float(ctx, fluid->gas_amount);
    SceneWrite_Printf(ctx, ",\"temperature\":");
    SceneWrite_Float(ctx, fluid->temperature);
    if (fluid->burst_pressure > 0.0f) // Only a container that can burst says so
    {
        SceneWrite_Printf(ctx, ",\"burst\":");
        SceneWrite_Float(ctx, fluid->burst_pressure);
    }
    if (fluid->pipe_area > 0.0f) // Only a container with a pipe says where it leads (by sid), its bore and its valve
    {
        SceneWrite_Printf(ctx, ",\"pipe_to\":%d,\"pipe_area\":", SceneSid_Of(ctx, fluid->pipe_to));
        SceneWrite_Float(ctx, fluid->pipe_area);
        SceneWrite_Printf(ctx, ",\"valve\":");
        SceneWrite_Float(ctx, fluid->valve);
    }
    SceneWrite_Printf(ctx, "}");
}
//----------------------------------------------------------------------------------
// Label
//----------------------------------------------------------------------------------
// Write a body's name: "label":{"text":"<name>"} (an object, like every component).
static void Scene_WriteLabel(SceneWriteCtx *ctx, const void *data)
{
    SceneWrite_Printf(ctx, "{\"text\":");
    SceneWrite_String(ctx, ((const LabelComponent *)data)->text);
    SceneWrite_Printf(ctx, "}");
}
// Parse a body's name: {"text":"<name>"}, or the bare string "<name>" that builds before this one wrote (the loader lets
// a LABEL through as a string for that). One that is empty, too long or not printable ASCII drops the component.
static SceneParseResult Scene_ParseLabel(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set, EntityComponent *out)
{
    (void)ctx;
    (void)set;
    const char *text = cJSON_IsString(json) ? json->valuestring : SceneJson_String(json, "text");
    return (text && LabelComponent_Initialise(&out->data.label, text)) ? SCENE_PARSE_OK : SCENE_PARSE_DROP;
}
// Remap a container's pipe (a saved sid) to the live id of the container it leads to (none: no pipe).
static bool Scene_BindFluid(SceneLoadCtx *ctx, SceneComponentSet *set, EntityComponent *component)
{
    (void)set;
    const EntityId saved = component->data.fluid.pipe_to;
    component->data.fluid.pipe_to = (saved > 0) ? SceneRemap(ctx, saved) : INVALID_ENTITY_ID;
    return true;
}
// Parse a container's contents. A missing amount takes the new component's default; a fluid this build does not know
// reads as the first fluid, with a warning; values out of range drop the component (the warning comes from the caller).
static SceneParseResult Scene_ParseFluid(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                        EntityComponent *out)
{
    (void)set;
    FluidComponentParams params = FluidComponent_DefaultParams();
    const char *name = SceneJson_String(json, "type");
    if (name && !FluidCatalogue_IndexFromName(name, &params.fluid_type))
    {
        SceneLoad_Warn(ctx, "Unknown fluid '%s'; the container holds the first fluid", name);
        params.fluid_type = 0;
    }
    SCENE_REQUIRE(SceneJson_Float(json, "capacity", &params.capacity, params.capacity));
    SCENE_REQUIRE(SceneJson_Float(json, "liquid", &params.liquid_volume, params.liquid_volume));
    SCENE_REQUIRE(SceneJson_Float(json, "gas", &params.gas_amount, params.gas_amount));
    SCENE_REQUIRE(SceneJson_Float(json, "temperature", &params.temperature, params.temperature));
    SCENE_REQUIRE(SceneJson_Float(json, "burst", &params.burst_pressure, params.burst_pressure)); // Absent: never bursts
    int pipe_to = 0; // A saved sid (0: none), made the live id by Scene_BindFluid
    SCENE_REQUIRE(SceneJson_Int(json, "pipe_to", &pipe_to, 0, 0, SCENE_MAX_SID));
    SCENE_REQUIRE(SceneJson_Float(json, "pipe_area", &params.pipe_area, params.pipe_area));
    SCENE_REQUIRE(SceneJson_Float(json, "valve", &params.valve, params.valve));
    params.pipe_to = (EntityId)pipe_to;
    return FluidComponent_Initialise(&out->data.fluid, &params) ? SCENE_PARSE_OK : SCENE_PARSE_DROP;
}

//----------------------------------------------------------------------------------
// Table
//----------------------------------------------------------------------------------

// Codec per component type. NONE and WORLD are not saved (a world's tag is recreated with the world). The same table
// serves entity records and world records (a world's components are keyed by its id).
static const SceneComponentCodec s_codecs[] = {
    [ENTITY_COMPONENT_NONE] = {NULL, NULL, NULL, NULL},
    [ENTITY_COMPONENT_PORTAL] = {"portal", Scene_WritePortal, Scene_ParsePortal, Scene_BindPortal},
    [ENTITY_COMPONENT_ROTOR] = {"rotor", Scene_WriteRotor, Scene_ParseRotor, NULL},
    [ENTITY_COMPONENT_GEAR] = {"gear", Scene_WriteGear, Scene_ParseGear, NULL},
    [ENTITY_COMPONENT_HEALTH] = {"health", Scene_WriteHealth, Scene_ParseHealth, NULL},
    [ENTITY_COMPONENT_WORLD] = {NULL, NULL, NULL, NULL},
    [ENTITY_COMPONENT_SPRITE] = {"sprite", Scene_WriteSprite, Scene_ParseSprite, Scene_BindSprite},
    [ENTITY_COMPONENT_DAMAGE] = {"damage", Scene_WriteDamage, Scene_ParseDamage, NULL},
    [ENTITY_COMPONENT_PROJECTILE] = {"projectile", Scene_WriteProjectile, Scene_ParseProjectile, Scene_BindProjectile},
    [ENTITY_COMPONENT_LAUNCHER] = {"launcher", Scene_WriteLauncher, Scene_ParseLauncher, Scene_BindLauncher},
    [ENTITY_COMPONENT_EXTRUSION] = {"extrusion", Scene_WriteExtrusion, Scene_ParseExtrusion, NULL},
    [ENTITY_COMPONENT_LIGHT] = {"light", Scene_WriteLight, Scene_ParseLight, NULL},
    [ENTITY_COMPONENT_TEXTURES] = {"textures", Scene_WriteTextures, Scene_ParseTextures, Scene_BindTextures, "material"},
    [ENTITY_COMPONENT_AMBIENCE] = {"ambience", Scene_WriteAmbience, Scene_ParseAmbience, NULL},
    [ENTITY_COMPONENT_MESH] = {"mesh", Scene_WriteMesh, Scene_ParseMesh, Scene_BindMesh},
    [ENTITY_COMPONENT_SUN] = {"sun", Scene_WriteSun, Scene_ParseSun, NULL},
    [ENTITY_COMPONENT_MATTER] = {"matter", Scene_WriteMatter, Scene_ParseMatter, Scene_BindMatter},
    [ENTITY_COMPONENT_MOTOR] = {"motor", Scene_WriteMotor, Scene_ParseMotor, NULL},
    [ENTITY_COMPONENT_FLUID] = {"fluid", Scene_WriteFluid, Scene_ParseFluid, Scene_BindFluid},
    [ENTITY_COMPONENT_LABEL] = {"label", Scene_WriteLabel, Scene_ParseLabel, NULL},
    [ENTITY_COMPONENT_SUBSTANCE] = {"substance", Scene_WriteSubstanceComponent, Scene_ParseSubstanceComponent, NULL},
};
// Every component type needs a row (a new type added to the enum fails the build here until it has one).
_Static_assert(sizeof(s_codecs) / sizeof(s_codecs[0]) == ENTITY_COMPONENT_MAX + 1,
               "Scene component codec table is out of step with EntityComponentType");

//----------------------------------------------------------------------------------
// Public entry points
//----------------------------------------------------------------------------------

// Write ,"components":{...} for the entity or world with `id`, or nothing when it has no serialised component.
void SceneComponentCodec_Write(SceneWriteCtx *ctx, EntityId id)
{
    bool first = true;
    for (int type = 1; type <= ENTITY_COMPONENT_MAX; type++)
    {
        const SceneComponentCodec *codec = &s_codecs[type];
        if (!codec->key)
        {
            continue;
        }
        // A prefab is a template: components that hold the ids of other objects have no meaning outside the scene.
        if (ctx->prefab && type == ENTITY_COMPONENT_PROJECTILE)
        {
            continue;
        }
        const void *component = EntityRegistry_GetComponent(id, (EntityComponentType)type);
        if (!component)
        {
            continue;
        }
        SceneWrite_Printf(ctx, first ? ",\"components\":{\"%s\":" : ",\"%s\":", codec->key);
        codec->write(ctx, component);
        first = false;
    }
    if (!first)
    {
        SceneWrite_Printf(ctx, "}");
    }
}

// Parse the "components" object of an entity. A missing object means "no components". Unknown keys are ignored so
// a newer file still loads, and so does an older one holding a retired component (the removed "relation").
// Returns false only for malformed JSON.
bool SceneComponentCodec_Parse(SceneLoadCtx *ctx, const cJSON *components, SceneComponentSet *out)
{
    memset(out, 0, sizeof *out);
    if (!components)
    {
        return true;
    }
    if (!cJSON_IsObject(components))
    {
        return SceneLoad_Fail(ctx, "A components value is not an object");
    }
    for (int type = 1; type <= ENTITY_COMPONENT_MAX; type++)
    {
        const SceneComponentCodec *codec = &s_codecs[type];
        const cJSON *json = codec->key ? cJSON_GetObjectItemCaseSensitive(components, codec->key) : NULL;
        if (!json && codec->legacy_key)
        {
            json = cJSON_GetObjectItemCaseSensitive(components, codec->legacy_key); // A scene written before the rename
        }
        if (!json)
        {
            continue;
        }
        // Every component is an object, except a LABEL that an earlier build saved as a bare string (Scene_ParseLabel).
        if (!cJSON_IsObject(json) && !(type == ENTITY_COMPONENT_LABEL && cJSON_IsString(json)))
        {
            return SceneLoad_Fail(ctx, "The %s component is not an object", codec->key);
        }
        EntityComponent *slot = &out->items[type];
        slot->type = (EntityComponentType)type;
        SceneParseResult result = codec->parse(ctx, json, out, slot);
        if (result == SCENE_PARSE_BAD)
        {
            return SceneLoad_Fail(ctx, "The %s component is malformed", codec->key);
        }
        if (result == SCENE_PARSE_DROP)
        {
            SceneLoad_Warn(ctx, "The %s component has invalid values and was dropped", codec->key);
            continue;
        }
        if (result == SCENE_PARSE_CONVERTED)
        {
            continue; // The parser stored it as another component and set that one's present bit.
        }
        out->present |= 1u << type;
    }
    return true;
}

// Bind and attach every parsed component to `id`. Runs before the entity is registered (see the file header).
void SceneComponentCodec_Attach(SceneLoadCtx *ctx, EntityId id, SceneComponentSet *set)
{
    for (int type = 1; type <= ENTITY_COMPONENT_MAX; type++)
    {
        if (!(set->present & (1u << type)))
        {
            continue;
        }
        const SceneComponentCodec *codec = &s_codecs[type];
        EntityComponent *component = &set->items[type];
        if (codec->bind && !codec->bind(ctx, set, component))
        {
            continue; // The binder already warned.
        }
        // &component->data is the address of whichever union member this type uses (all start at offset 0).
        if (!EntityRegistry_AttachComponent(id, (EntityComponentType)type, &component->data))
        {
            SceneLoad_Warn(ctx, "Could not attach the %s component", codec->key);
        }
    }
}
