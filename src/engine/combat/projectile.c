/**********************************************************************************************
 *
 * PROJECTILE MODULE
 *
 **********************************************************************************************/
#include <math.h>

#include "combat/projectile.h"
#include "common/common.h"
#include "entities/entity_registry.h"
#include "world/world2d.h"
#include "world/world3d.h"
#include "world/world.h"
#include "world/world2d_internal.h"

#define PROJECTILE_MUZZLE_GAP 0.15f

// Return whether an entity has the projectile type flag.
bool IsProjectile(const Body2d *entity)
{
    return entity && (entity->roles & ENTITY_ROLE_PROJECTILE) != 0;
}

// Return the launch speed sqrt(2E / m) of a template fired with muzzle_energy joules. From the kinetic
// energy E = 1/2 m v^2 solved for v. Returns 0 for a NULL template, a mass <= 0 (division by zero) or an
// energy that is not positive and finite (no real speed).
float Projectile_LaunchSpeed(const ProjectileDefinition *definition, float muzzle_energy)
{
    if (!definition || !(definition->mass > 0.0f) || !isfinite(muzzle_energy) || muzzle_energy <= 0.0f)
    {
        return 0.0f;
    }
    return sqrtf(2.0f * muzzle_energy / definition->mass);
}

// Create a projectile Body2d and register it with the world. Its expiry is ticked by ProjectileSystem_Update.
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

    // Normalise first so the speed is independent of the caller's input length:
    // velocity = unit_direction * launch_speed.
    Vector2d direction = VectorNormalize_2d(params->direction);
    if (VectorMagnitude_2d(direction) <= 0.0001f)
    {
        LOG_WARN("Cannot spawn projectile without a direction.\n");
        return INVALID_ENTITY_ID;
    }

    // Lend the template's inline polygon to the builder (a local copy, so the table is never pointed into).
    Body2dPrimitiveParams primitive_params = definition->primitive_params;
    primitive_params.polygon = &definition->hitbox;
    Body2d projectile = Body2d_MakePrimitive(
        definition->shape_type, primitive_params,
        definition->mass, params->position,
        VectorSum_2d(params->inherited_velocity, VectorScale_2d(direction, params->launch_speed)), ZERO_VECTOR_2D);
    if (!projectile.surface.surface_vectors.items || projectile.surface.surface_vectors.count < 3)
    {
        LOG_WARN("Cannot spawn projectile: projectile geometry could not be created.\n");
        ClearLArray(&projectile.surface.surface_vectors);
        return INVALID_ENTITY_ID;
    }

    projectile.vz = params->vertical_speed; // An arcing shot leaves the ground; IntegrateHeight brings it down
    projectile.gravity_scale = definition->gravity_scale; // A template may fly flat (0) or float (below 1)
    projectile.line_width = definition->line_width;
    projectile.rotation = VectorRadians_2d(direction);
    Body2d_SyncRotation(&projectile);
    Body2d_ConfigureMetadata(&projectile, ENTITY_ROLE_PROJECTILE,
                                definition->collision_role_mask,
                                definition->capabilities | ENTITY_CAPABILITY_VELOCITY_ALIGNED,
                                definition->constraints,
                                ENTITY_STATUS_FLAG_ALIVE,
                                definition->line_colour, definition->fill_colour);
    projectile.status_flags &= ~definition->status_clear; // template "visible" / "selectable": false

    EntityId projectile_id = World2d_AddBody(world, &projectile, world->base.grid_space.object.id);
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
    projectile_params.template_id = params->type; // Remember the template so the projectile's kind is known after spawn
    if (!DamageComponent_Initialise(&damage, &definition->damage) ||
        !EntityRegistry_AttachDamage(projectile_id, &damage) ||
        !ProjectileComponent_Initialise(&projectile_data, &projectile_params) ||
        !EntityRegistry_AttachProjectile(projectile_id, &projectile_data) ||
        // Optional visual: copy the sprite resolved at load (a handle copy, no texture load here).
        (definition->has_sprite && !EntityRegistry_AttachSprite(projectile_id, &definition->sprite)))
    {
        LOG_WARN("Cannot spawn projectile: components could not be attached.\n");
        ScheduleEntityDeletion(&world->scheduled_world_cmds, projectile_id, 0, 0, 1, 1);
        return INVALID_ENTITY_ID;
    }

    LOG_INFO("Spawned projectile id=%d type=%d owner=%d world=%p\n",
             projectile_id, params->type, params->owner_id, (void *)world);
    return projectile_id;
}

// Whether the projectile's template persists through impacts (see projectile.h).
bool Projectile_PersistsOnImpact(EntityId projectile_id)
{
    const ProjectileComponent *projectile = EntityRegistry_GetProjectile(projectile_id);
    const ProjectileDefinition *definition =
        projectile ? Projectile_GetDefinition((ProjectileType)projectile->template_id) : NULL;
    return definition && definition->impact == PROJECTILE_IMPACT_PERSIST;
}
// Return the default muzzle distance: half the largest AABB dimension (a conservative radius) plus a gap,
// so the projectile starts outside the shooter.
float Projectile_DefaultMuzzleDistance(const Body2d *shooter)
{
    if (!shooter)
    {
        return PROJECTILE_MUZZLE_GAP;
    }

    return (fmaxf(shooter->bounds_size.x, shooter->bounds_size.y) * 0.5f) + PROJECTILE_MUZZLE_GAP;
}

// Spawn a projectile of the given type along a direction, muzzle_distance from the shooter's anchor.
// The projectile leaves at launch_speed along direction, plus inherited_velocity (the muzzle-point velocity).
EntityId Projectile_FireAlong(World2d *world, const Body2d *shooter, ProjectileType type, Vector2d origin,
                              Vector2d direction, float launch_speed, float muzzle_distance, Vector2d inherited_velocity,
                              float vertical_speed)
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
        .position = VectorSum_2d(origin, VectorScale_2d(direction, muzzle_distance)),
        .direction = direction,
        .launch_speed = launch_speed,
        .inherited_velocity = inherited_velocity,
        .vertical_speed = vertical_speed};
    return SpawnProjectile(world, &params);
}
