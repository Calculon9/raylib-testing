/**********************************************************************************************
 *
 * PROJECTILE MODULE
 *
 **********************************************************************************************/
#include "combat/projectile.h"
#include "common/common.h"
#include "entities/entity_registry.h"
#include "world/world.h"
#include "world/world_internal.h"

#define PROJECTILE_DEFAULT_RADIUS 0.12f
#define PROJECTILE_DEFAULT_MASS 0.01f
#define PROJECTILE_DEFAULT_LIFETIME_FRAMES 120
#define PROJECTILE_MUZZLE_GAP 0.15f

static const ProjectileDefinition projectile_definitions[PROJECTILE_TYPE_COUNT] = {
    [PROJECTILE_TYPE_BOLT] = {
        .shape_type = SHAPE_TRIANGLE_EQUILATERAL,
        .primitive_params = {
            .radius = PROJECTILE_DEFAULT_RADIUS,
            .colour = COLOUR_GAME_TERRACOTTA_RGBA},
        .mass = PROJECTILE_DEFAULT_MASS,
        .speed = 8.0f,
        .damage = {.amount = 1.0f, .type = DAMAGE_TYPE_PHYSICAL},
        .projectile = {.owner_id = INVALID_ENTITY_ID, .pierce_count = 0},
        .lifetime_frames = PROJECTILE_DEFAULT_LIFETIME_FRAMES,
        .collision_role_mask = ENTITY_ROLE_WALL | ENTITY_ROLE_NEWTONOID,
        .capabilities = ENTITY_CAPABILITY_NONE,
        .constraints = ENTITY_CONSTRAINT_NONE,
        .line_colour = COLOUR_GAME_INK_RGBA,
        .fill_colour = COLOUR_GAME_TERRACOTTA_RGBA}};

// Return whether an entity has the projectile type flag.
bool IsProjectile(const Newtonoid2d *entity)
{
    return entity && (entity->roles & ENTITY_ROLE_PROJECTILE) != 0;
}

// Return the immutable definition for a projectile type, or NULL when invalid.
const ProjectileDefinition *Projectile_GetDefinition(ProjectileType type)
{
    if (type < 0 || type >= PROJECTILE_TYPE_COUNT)
    {
        return NULL;
    }

    return &projectile_definitions[type];
}

// Create a projectile Newtonoid, register it with the world, and schedule its expiry.
EntityId SpawnProjectile(World2d *world, const ProjectileSpawnParams *params)
{
    if (!world || !params)
    {
        return INVALID_ENTITY_ID;
    }

    const ProjectileDefinition *definition = Projectile_GetDefinition(params->type);
    if (!definition)
    {
        LOG_WARN("Cannot spawn projectile: invalid projectile type %d.\n", params->type);
        return INVALID_ENTITY_ID;
    }

    // Normalise first so the configured speed is independent of the caller's
    // input length: velocity = unit_direction * projectile_speed.
    Vector2d direction = VectorNormalize_2d(params->direction);
    if (VectorMagnitude_2d(direction) <= 0.0001f)
    {
        LOG_WARN("Cannot spawn projectile without a direction.\n");
        return INVALID_ENTITY_ID;
    }

    Newtonoid2d projectile = CreateNewtonoid2d_Primitive(
        definition->shape_type, definition->primitive_params,
        definition->mass, params->position,
        VectorSum_2d(params->inherited_velocity, VectorScale_2d(direction, definition->speed)), ZERO_VECTOR_2D);
    if (!projectile.surface.surface_vectors.items || projectile.surface.surface_vectors.count < 3)
    {
        LOG_WARN("Cannot spawn projectile: projectile geometry could not be created.\n");
        ClearLArray(&projectile.surface.surface_vectors);
        return INVALID_ENTITY_ID;
    }

    projectile.rotation = VectorRadians_2d(direction);
    SyncNewtonoidRotation(&projectile);
    Newtonoid_ConfigureMetadata(&projectile, ENTITY_ROLE_PROJECTILE,
                                definition->collision_role_mask,
                                definition->capabilities | ENTITY_CAPABILITY_VELOCITY_ALIGNED,
                                definition->constraints,
                                ENTITY_STATUS_FLAG_ALIVE | ENTITY_STATUS_FLAG_CLOCKED,
                                definition->line_colour, definition->fill_colour);

    EntityId projectile_id = AddObjectToWorld(world, &projectile, world->grid_space.object.id);
    if (projectile_id == INVALID_ENTITY_ID)
    {
        ClearLArray(&projectile.surface.surface_vectors);
        return INVALID_ENTITY_ID;
    }

    // Attach the damage and projectile components now that the id exists. Unwind the whole entity
    // on failure (a component the entity cannot keep means the projectile cannot behave correctly).
    DamageComponent damage = {0};
    ProjectileComponent projectile_data = {0};
    ProjectileComponentParams projectile_params = definition->projectile;
    projectile_params.owner_id = params->owner_id;
    if (!DamageComponent_Initialise(&damage, &definition->damage) ||
        !EntityRegistry_AttachDamage(projectile_id, &damage) ||
        !ProjectileComponent_Initialise(&projectile_data, &projectile_params) ||
        !EntityRegistry_AttachProjectile(projectile_id, &projectile_data))
    {
        LOG_WARN("Cannot spawn projectile: components could not be attached.\n");
        ScheduleEntityDeletion(&world->scheduled_world_cmds, projectile_id, 0, 0, 1, 1);
        return INVALID_ENTITY_ID;
    }

    ScheduleEntityDeletion(&world->scheduled_world_cmds, projectile_id, 0,
                           definition->lifetime_frames, 1, 1);
    LOG_INFO("Spawned projectile id=%d type=%d owner=%d world=%p\n",
             projectile_id, params->type, params->owner_id, (void *)world);
    return projectile_id;
}

// Return the default muzzle distance: half the largest AABB dimension (a conservative radius) plus a gap,
// so the projectile starts outside the shooter.
float Projectile_DefaultMuzzleDistance(const Newtonoid2d *shooter)
{
    if (!shooter)
    {
        return PROJECTILE_MUZZLE_GAP;
    }

    return (fmaxf(shooter->bounds_size.x, shooter->bounds_size.y) * 0.5f) + PROJECTILE_MUZZLE_GAP;
}

// Spawn a projectile of the given type along a direction, muzzle_distance from the shooter's anchor.
// inherited_velocity is added to the template's launch velocity (direction * speed).
EntityId Projectile_FireAlong(World2d *world, const Newtonoid2d *shooter, ProjectileType type,
                              Vector2d direction, float muzzle_distance, Vector2d inherited_velocity)
{
    if (!world || !shooter)
    {
        return INVALID_ENTITY_ID;
    }

    direction = VectorNormalize_2d(direction);
    if (VectorMagnitude_2d(direction) <= 0.0001f)
    {
        LOG_WARN("Cannot fire projectile from entity %d without a direction.\n", shooter->id);
        return INVALID_ENTITY_ID;
    }

    ProjectileSpawnParams params = {
        .type = type,
        .owner_id = shooter->id,
        .position = VectorSum_2d(shooter->anchor_position, VectorScale_2d(direction, muzzle_distance)),
        .direction = direction,
        .inherited_velocity = inherited_velocity};
    return SpawnProjectile(world, &params);
}
