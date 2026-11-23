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
 * cooldown_remaining, auto-spin settings). Transient state is reset: portal cooldown entity, gear
 * mesh partners (GearSystem_Update rebuilds them), projectile recent hits.
 *
 * Components are attached BEFORE the entity is registered in its world, because
 * EntityRegistry_AttachComponent only runs a lifecycle hook (auto-spin seeding, PINNED, portal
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

//----------------------------------------------------------------------------------
// Layout guards
//----------------------------------------------------------------------------------

// A field added to a component must also be added to its codec below. These sizes (measured with the debug
// build's compiler) make the build fail when a component changes, so the codec cannot silently fall behind.
_Static_assert(sizeof(PortalComponent) == 28, "PortalComponent changed: update the scene codec");
_Static_assert(sizeof(RotorComponent) == 8, "RotorComponent changed: update the scene codec");
_Static_assert(sizeof(GearComponent) == 60, "GearComponent changed: update the scene codec");
_Static_assert(sizeof(RelationComponent) == 12, "RelationComponent changed: update the scene codec");
_Static_assert(sizeof(HealthComponent) == 8, "HealthComponent changed: update the scene codec");
_Static_assert(sizeof(SpriteComponent) == 32, "SpriteComponent changed: update the scene codec");
_Static_assert(sizeof(DamageComponent) == 8, "DamageComponent changed: update the scene codec");
_Static_assert(sizeof(ProjectileComponent) == 32, "ProjectileComponent changed: update the scene codec");
_Static_assert(sizeof(LauncherComponent) == 40, "LauncherComponent changed: update the scene codec");
_Static_assert(sizeof(ExtrusionComponent) == 4, "ExtrusionComponent changed: update the scene codec");
_Static_assert(sizeof(LightComponent) == 12, "LightComponent changed: update the scene codec");

// Outcome of parsing one component object.
typedef enum SceneParseResult
{
    SCENE_PARSE_OK = 0, // Parsed and usable.
    SCENE_PARSE_DROP,   // Well formed but unusable (invalid values): warned, the component is skipped.
    SCENE_PARSE_BAD     // Malformed JSON: the whole file is rejected.
} SceneParseResult;

// One row of the codec table.
typedef struct SceneComponentCodec
{
    const char *key;                                               // JSON key under "components" (NULL = not saved).
    void (*write)(SceneWriteCtx *ctx, const void *component);      // Writes the {...} body.
    SceneParseResult (*parse)(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set, EntityComponent *out);
    bool (*bind)(SceneLoadCtx *ctx, SceneComponentSet *set, EntityComponent *component); // NULL = nothing to bind.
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
    SceneWrite_Printf(ctx, "{\"lock_position\":%s,\"auto_spin\":%s,\"spin_rate\":", SceneBoolText(rotor->lock_position),
                      SceneBoolText(rotor->auto_spin));
    SceneWrite_Float(ctx, rotor->spin_rate);
    SceneWrite_Printf(ctx, "}");
}

// Parse a rotor. The saved auto_spin / spin_rate are restored as saved and never re-seeded.
static SceneParseResult Scene_ParseRotor(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                         EntityComponent *out)
{
    (void)ctx;
    (void)set;
    RotorComponentParams params = {.lock_position = true, .auto_spin = true, .spin_rate = 0.0f};
    SCENE_REQUIRE(SceneJson_Bool(json, "lock_position", &params.lock_position, true));
    SCENE_REQUIRE(SceneJson_Bool(json, "auto_spin", &params.auto_spin, true));
    SCENE_REQUIRE(SceneJson_Float(json, "spin_rate", &params.spin_rate, 0.0f));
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
    SceneWrite_Printf(ctx, ",\"is_driver\":%s,\"drive_angular_velocity\":", SceneBoolText(gear->is_driver));
    SceneWrite_Float(ctx, gear->drive_angular_velocity);
    SceneWrite_Printf(ctx, ",\"lock_position\":%s,\"auto_spin\":%s,\"spin_rate\":", SceneBoolText(gear->lock_position),
                      SceneBoolText(gear->auto_spin));
    SceneWrite_Float(ctx, gear->spin_rate);
    SceneWrite_Printf(ctx, ",\"rotation_sign\":%d}", gear->rotation_sign < 0 ? -1 : 1);
}

// Parse a gear: authored identity through GearComponent_Initialise (which derives pitch_radius and clears the
// mesh partners), then the saved handedness.
static SceneParseResult Scene_ParseGear(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                        EntityComponent *out)
{
    (void)ctx;
    (void)set;
    GearComponentParams params = {.lock_position = true, .auto_spin = true};
    int rotation_sign = 1;
    SCENE_REQUIRE(SceneJson_Int(json, "tooth_count", &params.tooth_count, 0, 0, 100000));
    SCENE_REQUIRE(SceneJson_Float(json, "module", &params.module, 0.0f));
    SCENE_REQUIRE(SceneJson_Bool(json, "is_driver", &params.is_driver, false));
    SCENE_REQUIRE(SceneJson_Float(json, "drive_angular_velocity", &params.drive_angular_velocity, 0.0f));
    SCENE_REQUIRE(SceneJson_Bool(json, "lock_position", &params.lock_position, true));
    SCENE_REQUIRE(SceneJson_Bool(json, "auto_spin", &params.auto_spin, true));
    SCENE_REQUIRE(SceneJson_Float(json, "spin_rate", &params.spin_rate, 0.0f));
    SCENE_REQUIRE(SceneJson_Int(json, "rotation_sign", &rotation_sign, 1, -1, 1));
    if (!GearComponent_Initialise(&out->data.gear, &params))
    {
        return SCENE_PARSE_DROP;
    }
    out->data.gear.rotation_sign = rotation_sign < 0 ? -1 : 1;
    return SCENE_PARSE_OK;
}

//----------------------------------------------------------------------------------
// Relation
//----------------------------------------------------------------------------------

// Write a relation body.
static void Scene_WriteRelation(SceneWriteCtx *ctx, const void *data)
{
    const RelationComponent *relation = (const RelationComponent *)data;
    const char *type_name = RelationType_ToName(relation->type);
    SceneWrite_Printf(ctx, "{\"type\":");
    SceneWrite_String(ctx, type_name ? type_name : "none");
    SceneWrite_Printf(ctx, ",\"target\":%d,\"active\":%s}", SceneSid_Of(ctx, relation->target_entity),
                      SceneBoolText(relation->is_active));
}

// Parse a relation. The target stays a SAVED id until bound.
static SceneParseResult Scene_ParseRelation(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                            EntityComponent *out)
{
    (void)set;
    RelationComponent *relation = &out->data.relation;
    int target = 0;
    bool active = false;
    SCENE_REQUIRE(SceneJson_Int(json, "target", &target, 0, 0, SCENE_MAX_SID));
    SCENE_REQUIRE(SceneJson_Bool(json, "active", &active, false));
    const cJSON *type_item = SceneJson_Item(json, "type");
    SCENE_REQUIRE(type_item == NULL || cJSON_IsString(type_item));

    relation->type = RELATION_NONE;
    if (type_item && !RelationType_FromName(type_item->valuestring, &relation->type))
    {
        SceneLoad_Warn(ctx, "Unknown relation type '%s'", type_item->valuestring);
        relation->type = RELATION_NONE;
        active = false;
    }
    relation->target_entity = (EntityId)target;
    relation->is_active = active;
    return SCENE_PARSE_OK;
}

// Remap a relation's target. An unresolved target deactivates the relation (RelationSystem would drop it anyway).
static bool Scene_BindRelation(SceneLoadCtx *ctx, SceneComponentSet *set, EntityComponent *component)
{
    (void)set;
    RelationComponent *relation = &component->data.relation;
    relation->target_entity = SceneRemap(ctx, relation->target_entity);
    if (relation->target_entity == INVALID_ENTITY_ID)
    {
        relation->is_active = false;
    }
    return true;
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
    const char *mode_name = SpriteMode_ToName((SpriteMode)sprite->mode);
    const char *mapping_name = SpriteMapping_ToName((SpriteMapping)sprite->mapping);
    SceneWrite_Printf(ctx, "{\"texture\":");
    SceneWrite_String(ctx, path);
    SceneWrite_Printf(ctx, ",\"size\":");
    SceneWrite_Vec2(ctx, sprite->size);
    SceneWrite_Printf(ctx, ",\"offset\":");
    SceneWrite_Vec2(ctx, sprite->offset);
    SceneWrite_Printf(ctx, ",\"tint\":");
    SceneWrite_Colour(ctx, sprite->tint);
    SceneWrite_Printf(ctx, ",\"upright\":%s,\"mode\":", SceneBoolText(sprite->upright));
    SceneWrite_String(ctx, mode_name ? mode_name : "rect");
    SceneWrite_Printf(ctx, ",\"mapping\":");
    SceneWrite_String(ctx, mapping_name ? mapping_name : "stretch");
    SceneWrite_Printf(ctx, ",\"tile_size\":");
    SceneWrite_Float(ctx, sprite->tile_size);
    SceneWrite_Printf(ctx, "}");
}

// Parse a sprite into its params (the texture is loaded later, by the binder).
static SceneParseResult Scene_ParseSprite(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                          EntityComponent *out)
{
    (void)out;
    SpriteComponentParams *params = &set->sprite_params;
    *params = (SpriteComponentParams){0};
    const char *path = SceneJson_String(json, "texture");
    SCENE_REQUIRE(SceneJson_Item(json, "texture") == NULL || path != NULL);
    SCENE_REQUIRE(SceneJson_Vec2(json, "size", &params->size, (Vector2d){1.0f, 1.0f}));
    SCENE_REQUIRE(SceneJson_Vec2(json, "offset", &params->offset, (Vector2d){0.0f, 0.0f}));
    SCENE_REQUIRE(SceneJson_Colour(json, "tint", &params->tint, (ColourRgba){255, 255, 255, 255}));
    SCENE_REQUIRE(SceneJson_Bool(json, "upright", &params->upright, false));
    // mode, mapping and tile_size are absent in older files: a rect sprite, stretched, one-unit tiles.
    params->tile_size = SPRITE_DEFAULT_TILE_SIZE;
    SCENE_REQUIRE(SceneJson_Float(json, "tile_size", &params->tile_size, params->tile_size));
    const cJSON *mode_item = SceneJson_Item(json, "mode");
    const cJSON *mapping_item = SceneJson_Item(json, "mapping");
    SCENE_REQUIRE(mode_item == NULL || cJSON_IsString(mode_item));
    SCENE_REQUIRE(mapping_item == NULL || cJSON_IsString(mapping_item));
    if (mode_item && !SpriteMode_FromName(mode_item->valuestring, &params->mode))
    {
        SceneLoad_Warn(ctx, "Unknown sprite mode '%s'; using rect", mode_item->valuestring);
    }
    if (mapping_item && !SpriteMapping_FromName(mapping_item->valuestring, &params->mapping))
    {
        SceneLoad_Warn(ctx, "Unknown sprite mapping '%s'; using stretch", mapping_item->valuestring);
    }
    if (!(params->tile_size > 0.0f))
    {
        SceneLoad_Warn(ctx, "A sprite tile size must be positive; using %.1f", SPRITE_DEFAULT_TILE_SIZE);
        params->tile_size = SPRITE_DEFAULT_TILE_SIZE;
    }
    // An empty (or absent) path is a sprite with no texture yet, kept as such; an over-long one cannot be stored.
    if (path && strlen(path) >= sizeof params->texture_path)
    {
        SceneLoad_Warn(ctx, "A sprite texture path is too long; dropped");
        return SCENE_PARSE_DROP;
    }
    snprintf(params->texture_path, sizeof params->texture_path, "%s", path ? path : "");
    return SCENE_PARSE_OK;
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

// Write an extrusion body.
static void Scene_WriteExtrusion(SceneWriteCtx *ctx, const void *data)
{
    SceneWrite_Printf(ctx, "{\"height\":");
    SceneWrite_Float(ctx, ((const ExtrusionComponent *)data)->height);
    SceneWrite_Printf(ctx, "}");
}

// Parse an extrusion.
static SceneParseResult Scene_ParseExtrusion(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                             EntityComponent *out)
{
    (void)ctx;
    (void)set;
    ExtrusionComponentParams params = {0};
    SCENE_REQUIRE(SceneJson_Float(json, "height", &params.height, 0.0f));
    return ExtrusionComponent_Initialise(&out->data.extrusion, &params) ? SCENE_PARSE_OK : SCENE_PARSE_DROP;
}

//----------------------------------------------------------------------------------
// Light
//----------------------------------------------------------------------------------

// Write a light body (heading in radians, as stored).
static void Scene_WriteLight(SceneWriteCtx *ctx, const void *data)
{
    const LightComponent *light = (const LightComponent *)data;
    SceneWrite_Printf(ctx, "{\"heading\":");
    SceneWrite_Float(ctx, light->heading);
    SceneWrite_Printf(ctx, ",\"strength\":");
    SceneWrite_Float(ctx, light->strength);
    SceneWrite_Printf(ctx, ",\"ambient\":");
    SceneWrite_Float(ctx, light->ambient);
    SceneWrite_Printf(ctx, "}");
}

// Parse a light. A missing key takes the built-in sun's value; values outside their range drop the component.
static SceneParseResult Scene_ParseLight(SceneLoadCtx *ctx, const cJSON *json, SceneComponentSet *set,
                                         EntityComponent *out)
{
    (void)ctx;
    (void)set;
    LightComponentParams params = LightComponent_DefaultParams();
    SCENE_REQUIRE(SceneJson_Float(json, "heading", &params.heading, params.heading));
    SCENE_REQUIRE(SceneJson_Float(json, "strength", &params.strength, params.strength));
    SCENE_REQUIRE(SceneJson_Float(json, "ambient", &params.ambient, params.ambient));
    return LightComponent_Initialise(&out->data.light, &params) ? SCENE_PARSE_OK : SCENE_PARSE_DROP;
}

//----------------------------------------------------------------------------------
// Table
//----------------------------------------------------------------------------------

// Codec per component type. NONE and WORLD are not saved per entity (a world's tag is recreated with the world).
static const SceneComponentCodec s_codecs[] = {
    [ENTITY_COMPONENT_NONE] = {NULL, NULL, NULL, NULL},
    [ENTITY_COMPONENT_PORTAL] = {"portal", Scene_WritePortal, Scene_ParsePortal, Scene_BindPortal},
    [ENTITY_COMPONENT_ROTOR] = {"rotor", Scene_WriteRotor, Scene_ParseRotor, NULL},
    [ENTITY_COMPONENT_GEAR] = {"gear", Scene_WriteGear, Scene_ParseGear, NULL},
    [ENTITY_COMPONENT_RELATION] = {"relation", Scene_WriteRelation, Scene_ParseRelation, Scene_BindRelation},
    [ENTITY_COMPONENT_HEALTH] = {"health", Scene_WriteHealth, Scene_ParseHealth, NULL},
    [ENTITY_COMPONENT_WORLD] = {NULL, NULL, NULL, NULL},
    [ENTITY_COMPONENT_SPRITE] = {"sprite", Scene_WriteSprite, Scene_ParseSprite, Scene_BindSprite},
    [ENTITY_COMPONENT_DAMAGE] = {"damage", Scene_WriteDamage, Scene_ParseDamage, NULL},
    [ENTITY_COMPONENT_PROJECTILE] = {"projectile", Scene_WriteProjectile, Scene_ParseProjectile, Scene_BindProjectile},
    [ENTITY_COMPONENT_LAUNCHER] = {"launcher", Scene_WriteLauncher, Scene_ParseLauncher, Scene_BindLauncher},
    [ENTITY_COMPONENT_EXTRUSION] = {"extrusion", Scene_WriteExtrusion, Scene_ParseExtrusion, NULL},
    [ENTITY_COMPONENT_LIGHT] = {"light", Scene_WriteLight, Scene_ParseLight, NULL},
};
// Every component type needs a row (a new type added to the enum fails the build here until it has one).
_Static_assert(sizeof(s_codecs) / sizeof(s_codecs[0]) == ENTITY_COMPONENT_MAX + 1,
               "Scene component codec table is out of step with EntityComponentType");

//----------------------------------------------------------------------------------
// Public entry points
//----------------------------------------------------------------------------------

// Write ,"components":{...} for the entity with `id`, or nothing when it has no serialised component.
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
// a newer file still loads. Returns false only for malformed JSON.
bool SceneComponentCodec_Parse(SceneLoadCtx *ctx, const cJSON *components, SceneComponentSet *out)
{
    memset(out, 0, sizeof *out);
    if (!components)
    {
        return true;
    }
    if (!cJSON_IsObject(components))
    {
        return SceneLoad_Fail(ctx, "An entity's components value is not an object");
    }
    for (int type = 1; type <= ENTITY_COMPONENT_MAX; type++)
    {
        const SceneComponentCodec *codec = &s_codecs[type];
        const cJSON *json = codec->key ? cJSON_GetObjectItemCaseSensitive(components, codec->key) : NULL;
        if (!json)
        {
            continue;
        }
        if (!cJSON_IsObject(json))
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
