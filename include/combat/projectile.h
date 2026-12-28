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
#include "entities/sprite.h"
#include "physics/body2d.h"

typedef struct World2d World2d;

// Maximum number of projectile templates held in memory (the built-in bolt plus those loaded from projectiles/*.json).
#define PROJECTILE_TEMPLATE_MAX 32
// Size of a template name buffer, including the terminating NUL.
#define PROJECTILE_TEMPLATE_NAME_SIZE 32
// Directory (beside the executable, copied by CMake) holding one JSON file per template.
#define PROJECTILE_TEMPLATE_DIRECTORY "projectiles"

// Index of a template in the runtime table. Stable within a run and deterministic across runs:
// the built-in bolt is always 0, then the loaded templates sorted by name.
typedef int ProjectileType;

// Index of the built-in bolt (always present; bolt.json overrides its values).
#define PROJECTILE_TEMPLATE_BOLT 0

// What happens to a shot when it touches something (a property of the projectile, not of the launcher that sent it):
// SPENT shots (bolts, darts, slugs) are consumed on a hit, on touching a wall or block, and, in a 3D world, on landing
// on the floor; PERSIST shots (a catapult's ball) stay as physical bodies through all of that, applying their damage on
// each new touch, until their lifetime ends. Only 3D shots persist so far: a 2D shot is always spent.
typedef enum ProjectileImpact
{
    PROJECTILE_IMPACT_SPENT = 0,
    PROJECTILE_IMPACT_PERSIST
} ProjectileImpact;
typedef struct ProjectileDefinition
{
    char name[PROJECTILE_TEMPLATE_NAME_SIZE]; // Unique lower-case template name (e.g. "bolt")
    ShapeType shape_type;
    Body2dPrimitiveParams primitive_params;
    PolygonShape hitbox;    // Authored polygon for shape_type SHAPE_POLYGON (inline; count 0 otherwise). SpawnProjectile lends it to the builder
    float mass;
    DamageComponentParams damage;         // Damage component attached to each spawned projectile
    ProjectileComponentParams projectile; // Projectile component params (owner_id is filled at spawn; lifetime_seconds is the template lifetime, > 0)
    EntityRoleFlags collision_role_mask;
    EntityCapabilityFlags capabilities;
    EntityConstraintFlags constraints;
    EntityStatusFlags status_clear; // Status bits cleared on each spawned projectile (ENTITY_STATUS_FLAG_VISIBLE / _SELECTABLE)
    float gravity_scale;            // How strongly gravity pulls each spawned projectile (1 = normal, 0 = flies flat)
    ProjectileImpact impact;        // What a touch does to it (default SPENT)
    ColourRgba line_colour;
    ColourRgba fill_colour;
    float line_width;               // Outline width of each spawned projectile, in pixels (default 1)
    bool has_sprite;        // True when the template has a usable texture (otherwise the coloured triangle is drawn)
    SpriteComponent sprite; // Resolved at load: TextureId handle plus size, offset and tint. Visual only (the collider stays the shape). Valid only when has_sprite
} ProjectileDefinition;

typedef struct ProjectileSpawnParams
{
    ProjectileType type;
    EntityId owner_id;
    Vector2d position;
    Vector2d direction;
    float launch_speed;          // Speed along direction (m/s), from the launcher energy (Projectile_LaunchSpeed)
    Vector2d inherited_velocity; // Added to launch_velocity (the shooter's muzzle-point velocity)
    float vertical_speed;        // Initial vz (units/sec, + = up). 0 = a flat shot that never leaves the ground
} ProjectileSpawnParams;

// Return whether an entity is configured as a projectile.
bool IsProjectile(const Body2d *entity);

// Load the projectile template table once: the built-in bolt at index 0, then every valid
// projectiles/*.json sorted by name (a bolt.json overrides the built-in bolt). A missing or broken
// folder leaves the built-in bolt alone. Call before the prefab catalogue so prefab names resolve.
// Also resolves each template's optional sprite texture (once, via the texture registry), so it MUST
// run after InitWindow and TextureRegistry_Init. The registry stays the sole texture owner.
void Projectile_InitTemplates(void);

// Reset the table to the built-in bolt only (shutdown). Safe to call more than once.
void Projectile_DisposeTemplates(void);

// Return the number of loaded templates (always >= 1).
int Projectile_TemplateCount(void);

// Return the immutable definition for a template id (an O(1) array lookup), or NULL when out of range.
const ProjectileDefinition *Projectile_GetDefinition(ProjectileType type);

// Return the name of a template id, or "" when out of range. The pointer stays valid for the run.
const char *Projectile_TemplateName(ProjectileType type);

// Map an authored template name (lower case, e.g. "bolt") to its id. Returns false for an unknown name.
bool Projectile_TypeFromName(const char *name, ProjectileType *out_type);

// Return the launch speed sqrt(2E / m) of a template fired with muzzle_energy joules (from E = 1/2 m v^2),
// or 0 when the template is NULL, its mass is not positive, or the energy is not positive and finite.
float Projectile_LaunchSpeed(const ProjectileDefinition *definition, float muzzle_energy);

// Create and register a projectile in the supplied world.
EntityId SpawnProjectile(World2d *world, const ProjectileSpawnParams *params);

// Whether the projectile with entity id `projectile_id` persists through impacts (its template's on_impact is PERSIST);
// false for a spent shot, one with no projectile component, or an unknown template.
bool Projectile_PersistsOnImpact(EntityId projectile_id);
// Return the default muzzle distance (half the largest AABB dimension plus a gap).
float Projectile_DefaultMuzzleDistance(const Body2d *shooter);

// Spawn a projectile along a direction, muzzle_distance from `origin` (the shooter's muzzle origin: its anchor, or the
// launcher's muzzle offset from it), adding inherited_velocity.
// The projectile leaves at launch_speed (m/s) along direction, plus the shooter's muzzle-point velocity.
// vertical_speed is the initial vz (0 = a flat shot along the ground; > 0 = an arcing shot that falls and lands).
// The aim, cooldown and recoil rules live in combat/launcher.h (Launcher_Fire).
EntityId Projectile_FireAlong(World2d *world, const Body2d *shooter, ProjectileType type, Vector2d origin,
                              Vector2d direction, float launch_speed, float muzzle_distance, Vector2d inherited_velocity,
                              float vertical_speed);

#endif
