#ifndef ENTITY_FACTORY_H
#define ENTITY_FACTORY_H

#include "entities/entity_components.h"
#include "entities/portal.h"
#include "entities/rotor.h"
#include "entities/gear.h"
#include "physics/newtonoid.h"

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
} EntityCreationComponentFlags;

// Optional overrides of the entity-level metadata a new entity starts with (roles, collision mask, capabilities,
// constraints and the presentation flags). All-zero, the default, changes nothing, so every existing caller that
// zero-initialises EntityCreateParams keeps today's behaviour. Applied before the components attach, so a component's
// own lifecycle flags (a portal's pin and sensor, a health's damageable) are added on top.
typedef struct EntityMetadataParams
{
    bool override_roles;                   // True: `roles` replaces the entity's roles (default: newtonoid)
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
    Newtonoid2dParams physics;
    PortalComponentParams portal_params;
    RotorComponentParams rotor_params;
    GearComponentParams gear_params;
    HealthComponentParams health_params;
    SpriteComponentParams sprite_params;
    LauncherComponentParams launcher_params;
    ExtrusionComponentParams extrusion_params;
    LightComponentParams light_params;
    MaterialComponentParams material_params;
    EntityMetadataParams metadata;   // Optional entity-level flag overrides (prefab "flags" block)
    // The shape the entity takes as a 3D body (EntityFactory_SpawnBody3d; prefab "shape3d": "hull" | "box" | "sphere";
    // absent: hull). HULL: its footprint extruded to its extrusion height; BOX: the footprint's bounding box at that
    // height; SPHERE: a ball as wide as the footprint's smaller extent.
    int shape3d;      // Body3dShape; used only when has_shape3d (else a hull)
    bool has_shape3d;
    // Bitmask indicating which components to attach (EntityCreationComponentFlags).
    unsigned int component_flags;
} EntityCreateParams;

// Forward declaration of World2d.
typedef struct World2d World2d;
struct Body3dParams; // physics/body3d.h

// Create an entity with allocated EntityId and attach any preset components.
// Returns an allocated Newtonoid2d with its ID assigned, or NULL on failure.
// The caller is responsible for either spawning it into a world or releasing it.
Newtonoid2d *EntityFactory_Create(const EntityCreateParams *params);

// Create an entity with attached components and register it in the specified world.
// Returns the allocated EntityId on success, or INVALID_ENTITY_ID on failure.
EntityId EntityFactory_Spawn(World2d *world, const EntityCreateParams *params, EntityId parent_id);

// Create the entity of `params` as a 3D body in the 3D world `world`, standing on the floor at the world-local point
// `ground_point` (the 2D-to-3D mapping): its id and components are the entity's (made by EntityFactory_Create), its
// shape comes from its footprint and extrusion height (params->shape3d; no extrusion: as tall as the footprint's
// smaller extent), turned by its rotation about z, with its mass, materials, colours and SENSOR capability. Returns
// the id, or INVALID_ENTITY_ID (nothing left behind) on failure.
EntityId EntityFactory_SpawnBody3d(World2d *world, const EntityCreateParams *params, Vector2d ground_point);

// The 2D-to-3D mapping on its own: the params of the 3D body `entity` becomes standing on the floor at the
// world-local point `ground_point` (shape `shape3d`, a Body3dShape; see EntityFactory_SpawnBody3d). False when its
// outline is unusable. Shared by the spawn path and moving an entity into a 3D world (MoveObjectIntoWorld3d).
bool EntityFactory_Body3dParamsOf(const Newtonoid2d *entity, int shape3d, Vector2d ground_point, struct Body3dParams *out);

#endif
