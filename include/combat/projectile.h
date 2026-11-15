/**********************************************************************************************
 *
 * PROJECTILE MODULE
 *
 * Projectile definitions, spawning and firing. Damage and ownership live in the DamageComponent and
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
} ProjectileSpawnParams;

// Return whether an entity is configured as a projectile.
bool IsProjectile(const Newtonoid2d *entity);

// Return the immutable definition for a projectile type, or NULL when invalid.
const ProjectileDefinition *Projectile_GetDefinition(ProjectileType type);

// Create and register a projectile in the supplied world.
EntityId SpawnProjectile(World2d *world, const ProjectileSpawnParams *params);

// Fire a projectile type along the shooter's forward axis.
EntityId FireProjectile(World2d *world, const Newtonoid2d *shooter, ProjectileType type);

#endif
