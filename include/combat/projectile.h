/**********************************************************************************************
 *
 * PROJECTILE MODULE
 *
 * Projectile definitions, spawning and the spawn-along-a-direction primitive. Damage and ownership live in the DamageComponent and
 * ProjectileComponent attached at spawn; the hit rules live in system/entities/damage_system.h.
 *
 **********************************************************************************************/
#ifndef PROJECTILE_H
#define PROJECTILE_H

#include "entities/damage.h"
#include "entities/entity_flags.h"
#include "entities/projectile_component.h"
#include "physics/newtonoid.h"

typedef struct World2d World2d;

typedef enum ProjectileType
{
    PROJECTILE_TYPE_BOLT,
    PROJECTILE_TYPE_COUNT
} ProjectileType;

typedef struct ProjectileDefinition
{
    ShapeType shape_type;
    NewtonoidPrimitiveParams primitive_params;
    float mass;
    float speed;
    DamageComponentParams damage;         // Damage component attached to each spawned projectile
    ProjectileComponentParams projectile; // Projectile component params (owner_id is filled at spawn)
    int lifetime_frames;
    EntityRoleFlags collision_role_mask;
    EntityCapabilityFlags capabilities;
    EntityConstraintFlags constraints;
    ColourRgba line_colour;
    ColourRgba fill_colour;
} ProjectileDefinition;

typedef struct ProjectileSpawnParams
{
    ProjectileType type;
    EntityId owner_id;
    Vector2d position;
    Vector2d direction;
    Vector2d inherited_velocity; // Added to direction * template speed (the shooter's muzzle-point velocity)
} ProjectileSpawnParams;

// Return whether an entity is configured as a projectile.
bool IsProjectile(const Newtonoid2d *entity);

// Return the immutable definition for a projectile type, or NULL when invalid.
const ProjectileDefinition *Projectile_GetDefinition(ProjectileType type);

// Create and register a projectile in the supplied world.
EntityId SpawnProjectile(World2d *world, const ProjectileSpawnParams *params);

// Return the default muzzle distance (half the largest AABB dimension plus a gap).
float Projectile_DefaultMuzzleDistance(const Newtonoid2d *shooter);

// Spawn a projectile along a direction, muzzle_distance from the shooter's anchor, adding inherited_velocity.
// The aim, cooldown and recoil rules live in combat/launcher.h (Launcher_Fire).
EntityId Projectile_FireAlong(World2d *world, const Newtonoid2d *shooter, ProjectileType type,
                              Vector2d direction, float muzzle_distance, Vector2d inherited_velocity);

#endif
