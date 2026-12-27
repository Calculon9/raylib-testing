#ifndef ENTITY_FACTORY_H
#define ENTITY_FACTORY_H

#include "entities/entity_components.h"
#include "entities/portal.h"
#include "entities/rotor.h"
#include "entities/gear.h"
#include "physics/body2d.h"

// Component creation flags for EntityCreateParams.
// Bitmask values indicating which components to attach during entity creation.
typedef enum EntityCreationComponentFlags
{
    CREATION_COMPONENT_NONE = 0,
    CREATION_COMPONENT_PORTAL = (1U << 0),
    CREATION_COMPONENT_ROTOR = (1U << 1),
    CREATION_COMPONENT_GEAR = (1U << 2),
    CREATION_COMPONENT_HEALTH = (1U << 3),
    CREATION_COMPONENT_SPRITE = (1U << 4),
    CREATION_COMPONENT_LAUNCHER = (1U << 5),
    CREATION_COMPONENT_EXTRUSION = (1U << 6),
    CREATION_COMPONENT_LIGHT = (1U << 7),
    CREATION_COMPONENT_MATERIAL = (1U << 8),
    CREATION_COMPONENT_MOTOR = (1U << 9),
} EntityCreationComponentFlags;

// Optional overrides of the entity-level metadata a new entity starts with (roles, collision mask, capabilities,
// constraints and the presentation flags). All-zero, the default, changes nothing, so every existing caller that
// zero-initialises EntityCreateParams keeps today's behaviour. Applied before the components attach, so a component's
// own lifecycle flags (a portal's pin and sensor, a health's damageable) are added on top.
typedef struct EntityMetadataParams
{
    bool override_roles;                   // True: `roles` replaces the entity's roles (default: body)
    EntityRoleFlags roles;
    bool override_collision_mask;          // True: `collision_role_mask` replaces the default collision mask
    EntityRoleFlags collision_role_mask;
    EntityCapabilityFlags capabilities;    // OR-ed into the entity's capabilities
    EntityConstraintFlags constraints;     // OR-ed into the entity's constraints
    EntityStatusFlags status_clear;        // Status bits to CLEAR (ENTITY_STATUS_FLAG_VISIBLE / _SELECTABLE); both start on
} EntityMetadataParams;

// Entity creation parameters with optional component configuration.
// Component parameters are embedded; use component_flags to indicate which should be attached.
typedef struct EntityCreateParams
{
    Body2dParams physics;
    PortalComponentParams portal_params;
    RotorComponentParams rotor_params;
    GearComponentParams gear_params;
    HealthComponentParams health_params;
    SpriteComponentParams sprite_params;
    LauncherComponentParams launcher_params;
    ExtrusionComponentParams extrusion_params;
    LightComponentParams light_params;
    MaterialComponentParams material_params;
    MotorComponentParams motor_params;
    EntityMetadataParams metadata;   // Optional entity-level flag overrides (prefab "flags" block)
    // Bitmask indicating which components to attach (EntityCreationComponentFlags).
    unsigned int component_flags;
} EntityCreateParams;

// Forward declaration of World2d.
typedef struct World2d World2d;
struct Body3dParams; // physics/body3d.h
struct Body3d;       // physics/body3d.h

// Create an entity with allocated EntityId and attach any preset components.
// Returns an allocated Body2d with its ID assigned, or NULL on failure.
// The caller is responsible for either spawning it into a world or releasing it.
Body2d *EntityFactory_Create(const EntityCreateParams *params);

// Create an entity with attached components and register it in the specified world.
// Returns the allocated EntityId on success, or INVALID_ENTITY_ID on failure.
EntityId EntityFactory_Spawn(World2d *world, const EntityCreateParams *params, EntityId parent_id);

// The 2D-to-3D mapping: the params of the 3D body `entity` becomes standing on the floor at the world-local point
// `ground_point`. Its shape follows its extrusion (a SPHERE profile: a ball as wide as the footprint's smaller extent;
// otherwise its footprint as a hull at its extrusion height, or as tall as the footprint's smaller extent without
// one); its rotation is a turn about z, its velocity and spin carry over in the floor plane, and its mass, materials,
// colours and flags (all five sets, less the transient sleep and landing state) are kept. False when its outline is unusable. Used when an entity is moved into a 3D
// world (World_MoveBody), the one way an entity becomes a body.
bool EntityFactory_Body3dParamsOf(const Body2d *entity, Vector2d ground_point, struct Body3dParams *out);

// The 3D-to-2D mapping (the reverse of EntityFactory_Body3dParamsOf): an allocated entity with the body's id, at the
// world-local point `anchor`. Its outline is the body's own footprint turned by its turn about z while the body is
// upright (a ball: a 32-sided circle), else the body's outline seen from above; its velocity and spin in the floor
// plane, mass (a static body: a STATIC entity), restitution, friction, colours, glow and SENSOR carry over.
// *out_extrusion receives the solid it was (its height; a ball: a SPHERE profile), for the caller to give the entity's
// extrusion (a body takes no EXTRUSION of its own: its shape is its solid). Nothing is registered: the caller adds the entity to a world (World2d_AddBody) or
// frees it. NULL when the outline is unusable.
Body2d *EntityFactory_EntityOfBody3d(const struct Body3d *body, Vector2d anchor,
                                          ExtrusionComponentParams *out_extrusion);

#endif
