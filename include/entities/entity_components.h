#ifndef ENTITY_COMPONENTS_H
#define ENTITY_COMPONENTS_H

#include <stdbool.h>
#include "entities/portal.h"
#include "entities/rotor.h"
#include "entities/gear.h"
#include "entities/health.h"
#include "entities/damage.h"
#include "entities/projectile_component.h"
#include "entities/launcher_component.h"
#include "entities/sprite.h"
#include "entities/extrusion.h"
#include "entities/light.h"
#include "entities/textures.h"
#include "entities/ambience.h"
#include "entities/sun.h"
#include "entities/mesh.h"
#include "entities/matter.h"
#include "entities/motor.h"
#include "entities/fluid.h"
#include "entities/label.h"
#include "entities/substance.h"
#include "entities/entity_id.h"

// World component: a presence tag marking an EntityId as a WORLD node rather than a plain
// entity. Worlds and plain entities share the EntityId space and both resolve to a
// Body2d via EntityRegistry_GetEntity (a world returns its GridSpace2d.object body), so
// they cannot be told apart by that call alone. This tag is the unambiguous discriminator for
// ancestry/UI classification. It stores NO world state: the owning World2d is resolved live
// via Universe_GetWorldById(id), keeping a single source of truth.
typedef struct WorldComponent
{
    // Reserved storage keeps the tag representable in the packed component store. The tag's
    // PRESENCE is the signal; no world data is duplicated here.
    unsigned char reserved;
} WorldComponent;

// ============================================================================
// Component Types
// ============================================================================

// Component type enumerator for EntityRegistry lookups.
// Each entity may hold at most one component of any type.
typedef enum EntityComponentType
{
    ENTITY_COMPONENT_NONE = 0,
    ENTITY_COMPONENT_PORTAL = 1,
    ENTITY_COMPONENT_ROTOR = 2,
    ENTITY_COMPONENT_GEAR = 3,
    ENTITY_COMPONENT_HEALTH = 4,
    ENTITY_COMPONENT_WORLD = 5,   // Presence tag: this EntityId is a world node (see WorldComponent).
    ENTITY_COMPONENT_SPRITE = 6,  // Visual sprite drawn in place of the entity polygon (see SpriteComponent).
    ENTITY_COMPONENT_DAMAGE = 7,  // Damage dealt per hit by this entity (see DamageComponent).
    ENTITY_COMPONENT_PROJECTILE = 8, // Projectile data: owner and pierce (see ProjectileComponent).
    ENTITY_COMPONENT_LAUNCHER = 9, // Fires projectiles: aim mode, muzzle, template, cooldown (see LauncherComponent).
    ENTITY_COMPONENT_EXTRUSION = 10, // Visual height: a tilted camera draws the footprint as a solid (see ExtrusionComponent).
    ENTITY_COMPONENT_LIGHT = 11, // A point light: a pool of coloured light around the entity (see LightComponent).
    ENTITY_COMPONENT_TEXTURES = 12, // Texture slots covering the entity's surfaces (see TexturesComponent).
    ENTITY_COMPONENT_AMBIENCE = 13, // A world's ambient light: darkness and colour (see AmbienceComponent).
    ENTITY_COMPONENT_MESH = 14,     // A 3D body's render mesh, drawn in place of its shape (see MeshComponent).
    ENTITY_COMPONENT_SUN = 15,      // A world's directional light: heading, elevation, strength (see SunComponent).
    ENTITY_COMPONENT_MATTER = 16,   // An object (3D body or 2D body) made of destructible matter cells; its collider and mass derive from them (see MatterComponent).
    ENTITY_COMPONENT_MOTOR = 17,    // Turns a 2D body towards a target angular velocity with a torque limit (see MotorComponent).
    ENTITY_COMPONENT_FLUID = 18,    // A container's contents: a liquid and the gas above it, with their pressure (see FluidComponent).
    ENTITY_COMPONENT_LABEL = 19,    // A body's name, shown in the panels and above it in the view (see LabelComponent).
    ENTITY_COMPONENT_SUBSTANCE = 20 // What a body is made of, physically: hardness, grip and the like (see Substance). Not with MATTER.
} EntityComponentType;

// Highest valid component type, for iteration bounds (e.g. EntityRegistry_Describe).
#define ENTITY_COMPONENT_MAX ENTITY_COMPONENT_SUBSTANCE

// What a component can be attached to: a plain 2D body, a world (its EntityId), a 3D body (world3d.h), or a mix.
typedef enum EntityComponentTarget
{
    COMPONENT_TARGET_ENTITY = 1 << 0,
    COMPONENT_TARGET_WORLD = 1 << 1,
    COMPONENT_TARGET_BODY = 1 << 2,
    COMPONENT_TARGET_OBJECT = COMPONENT_TARGET_ENTITY | COMPONENT_TARGET_BODY, // A 2D body or a 3D body
    COMPONENT_TARGET_BOTH = COMPONENT_TARGET_ENTITY | COMPONENT_TARGET_WORLD,
    COMPONENT_TARGET_ALL = COMPONENT_TARGET_OBJECT | COMPONENT_TARGET_WORLD
} EntityComponentTarget;

// Which targets a component type applies to. Worlds are entities too (their id carries the WORLD tag), so a world can
// hold components; this table keeps each kind to what makes sense for it. SUN is a world's directional light and
// AMBIENCE its ambient light (worlds only); LIGHT is a point light (entities and bodies only). ROTOR, GEAR and MOTOR are 2D
// mechanisms (the motor system drives 2D bodies only), and EXTRUSION is a 2D body's solid (a body's solid is its own shape, edited as its Size on the PHYS tab), so a
// body takes none of them; an EXTRUSION an
// entity already had stays with its id as data, for when it becomes an entity again. MESH is a 3D body's render mesh
// (in place of its shape), so only a body takes it; like EXTRUSION, one a body had stays with the id while it is an
// entity. MATTER is an object's destructible cells (its collider, mass and, for a 2D body, its outline derive from
// them): a 3D body (not with a MESH) or a 2D body (world/matter_body2d.h).
// The COMP views list only what applies to their target (EntityRegistry_TargetOf), and
// EntityRegistry_AttachComponent refuses the rest.
static inline EntityComponentTarget EntityComponent_AppliesTo(EntityComponentType type)
{
    switch (type)
    {
    case ENTITY_COMPONENT_WORLD:
    case ENTITY_COMPONENT_AMBIENCE:
    case ENTITY_COMPONENT_SUN:
        return COMPONENT_TARGET_WORLD;
    case ENTITY_COMPONENT_MESH:
    case ENTITY_COMPONENT_FLUID: // A container's contents: the 3D bodies' (a 2D body has no inside to hold them)
        return COMPONENT_TARGET_BODY;
    case ENTITY_COMPONENT_ROTOR:
    case ENTITY_COMPONENT_GEAR:
    case ENTITY_COMPONENT_MOTOR:
    case ENTITY_COMPONENT_EXTRUSION:
        return COMPONENT_TARGET_ENTITY;
    default:
        return COMPONENT_TARGET_OBJECT;
    }
}

// Runtime component payload used by command_system to route attachments to registry stores.
typedef struct EntityComponent
{
    EntityComponentType type;
    union
    {
        RotorComponent rotor;
        GearComponent gear;
        PortalComponent portal;
        HealthComponent health;
        WorldComponent world;
        SpriteComponent sprite;
        DamageComponent damage;
        ProjectileComponent projectile;
        LauncherComponent launcher;
        ExtrusionComponent extrusion;
        LightComponent light;
        TexturesComponent textures;
        AmbienceComponent ambience;
        SunComponent sun;
        MeshComponent mesh;
        MatterComponent matter;
        MotorComponent motor;
        FluidComponent fluid;
        LabelComponent label;
        Substance substance;
    } data;
} EntityComponent;

#endif
