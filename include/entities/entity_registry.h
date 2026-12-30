/**********************************************************************************************
 *
 * ENTITY REGISTRY MODULE
 *
 * Provides centralised EntityId allocation and component attachment storage.
 *
 **********************************************************************************************/
#ifndef ENTITY_REGISTRY_H
#define ENTITY_REGISTRY_H

#include <stdbool.h>
#include "entities/entity_id.h"
#include "entities/entity_components.h"

typedef struct World2d World2d;

// Entity description: snapshot of an entity's component state for UI inspection.
typedef struct
{
    EntityId id;
    // Components indexed by EntityComponentType. NULL if not attached.
    void *components[ENTITY_COMPONENT_MAX + 1];
} EntityDescription;

// Initialise the entity ID sequence and component storage.
void EntityRegistry_Init(void);

// Release all resources and component storage held by the registry.
void EntityRegistry_Shutdown(void);

// Allocate a globally unique EntityId.
EntityId EntityRegistry_AllocateId(void);

// Release an ID and advance its generation so stale handles cannot resolve.
void EntityRegistry_ReleaseId(EntityId entity_id);

// Return whether an ID currently refers to an allocated slot.
bool EntityRegistry_IsIdActive(EntityId entity_id);

// Inspect the next slot-based EntityId that would be allocated.
EntityId EntityRegistry_GetNextId(void);

// Record or update the world storage location for an active entity (-1 for world root, >= 0 for world->bodies).
bool EntityRegistry_SetLocation(EntityId entity_id, EntityId world_id, int array_index);

// Record or update the location of a 3D body (world/world3d.h): its world and its index in that world's bodies. A 3D
// body's id is an entity id like any other (components attach to it), but EntityRegistry_GetEntity returns NULL for it
// (it is not a Body2d); World3d_GetBody resolves it.
bool EntityRegistry_SetBody3dLocation(EntityId entity_id, EntityId world_id, int body_index);

// Read the location of a 3D body; false when the id is not a located 3D body.
bool EntityRegistry_GetBody3dLocation(EntityId entity_id, EntityId *out_world_id, int *out_body_index);

// Clear an entity location while preserving the ID for a world transfer.
bool EntityRegistry_ClearLocation(EntityId entity_id);

// Resolve an active ID to its current Body2d storage.
Body2d *EntityRegistry_GetEntity(EntityId entity_id);

// Resolve the world ID currently owning an active entity ID.
EntityId EntityRegistry_GetEntityWorldId(EntityId entity_id);

// Read the storage location associated with an active ID.
bool EntityRegistry_GetLocation(EntityId entity_id, EntityId *out_world_id, int *out_array_index);

// Capture the current component state of an entity into a description struct.
EntityDescription EntityRegistry_Describe(const Body2d *object);

// ============================================================================
// Generic Component Dispatchers
// ============================================================================

// Attach component data of the specified EntityComponentType to an EntityId.
// Returns false if parameters are invalid, or if a component of this type is already attached.
bool EntityRegistry_AttachComponent(EntityId entity_id, EntityComponentType type, const void *component_data);

// The kind of target an id is, for EntityComponent_AppliesTo: a WORLD (its id carries the WORLD tag), a located 3D
// BODY, a placed 2D BODY, or OBJECT (either) for an id not yet placed in a world, which the factory and the scene
// loader attach components to before placing it.
EntityComponentTarget EntityRegistry_TargetOf(EntityId entity_id);

// Retrieve a pointer to the component data attached to an EntityId, or NULL if not attached.
void *EntityRegistry_GetComponent(EntityId entity_id, EntityComponentType type);

// Remove the component of the specified EntityComponentType from an EntityId.
// Returns false if no component of this type was attached.
bool EntityRegistry_RemoveComponent(EntityId entity_id, EntityComponentType type);

// Check whether an EntityId currently has a component of the specified EntityComponentType attached.
bool EntityRegistry_HasComponent(EntityId entity_id, EntityComponentType type);

// Attach a component to an entity that has an id but is not yet stored in a world, then apply its
// lifecycle hook to the supplied struct (the registry cannot resolve a pending entity itself).
// Returns false when the entity has no id or the attach is rejected.
bool EntityRegistry_AttachToPendingEntity(Body2d *entity, EntityComponentType type, const void *component_data);

// Allocate an id for a pending entity and attach the default health component to it (one place for
// the allocate/attach/unwind sequence). On failure the id is released and false is returned. After
// a later World2d_AddBody failure the caller releases entity->id.
bool EntityRegistry_AssignIdWithDefaultHealth(Body2d *entity);

// ============================================================================
// Component Lifecycle Hooks
// ============================================================================

// Synchronise an entity's physical state (flags, velocity, sensor rules) when a component is attached.
void EntityLifecycle_ApplyAttachedComponent(Body2d *entity, EntityComponentType type, const void *component_data);

// Synchronise an entity's physical state (reverting flags, velocity, sensor rules) when a component is detached.
void EntityLifecycle_ApplyDetachedComponent(Body2d *entity, EntityComponentType type);

// ============================================================================
// Typed Component Accessors
// ============================================================================

// Declares the three typed wrappers of one component type (they forward to the generic table-driven code in
// entity_registry.c, so callers keep type checking without a cast):
//   bool  EntityRegistry_Attach<Name>(EntityId, const <Type> *)  Attach a copy. False if the id is inactive, the data is
//                                                               NULL or invalid, or the type is already attached (or
//                                                               excluded: see the notes below).
//   <Type> *EntityRegistry_Get<Name>(EntityId)                  The attached component, or NULL. The pointer is
//                                                               invalidated by any attach or remove of this type.
//   bool  EntityRegistry_Remove<Name>(EntityId)                 Remove it (running the type's detach hook). False if
//                                                               none was attached.
// Component lifecycle: Rotor, Gear, Portal and Health also sync the owning entity's flags (EntityLifecycle_*; a 3D
// body takes Portal and Health through World3d_Apply*Component). Mesh and Matter exclude one another on a body, and so do Substance and Matter (a matter body's palette holds its substances). A
// Matter removal does not free its grid: the caller releases it, or the grid store's collection does. Ambience and Sun
// belong to a world's id, Mesh and Matter to a 3D body's (see EntityComponent_AppliesTo).
#define ENTITY_REGISTRY_DECLARE_ACCESSORS(Name, Type)                          \
    bool EntityRegistry_Attach##Name(EntityId entity_id, const Type *component); \
    Type *EntityRegistry_Get##Name(EntityId entity_id);                          \
    bool EntityRegistry_Remove##Name(EntityId entity_id);

ENTITY_REGISTRY_DECLARE_ACCESSORS(Rotor, RotorComponent)
ENTITY_REGISTRY_DECLARE_ACCESSORS(Gear, GearComponent)
ENTITY_REGISTRY_DECLARE_ACCESSORS(Portal, PortalComponent)
ENTITY_REGISTRY_DECLARE_ACCESSORS(World, WorldComponent) // A presence tag marking the id as a world node
ENTITY_REGISTRY_DECLARE_ACCESSORS(Health, HealthComponent)
ENTITY_REGISTRY_DECLARE_ACCESSORS(Sprite, SpriteComponent)
ENTITY_REGISTRY_DECLARE_ACCESSORS(Extrusion, ExtrusionComponent)
ENTITY_REGISTRY_DECLARE_ACCESSORS(Light, LightComponent)
ENTITY_REGISTRY_DECLARE_ACCESSORS(Textures, TexturesComponent)
ENTITY_REGISTRY_DECLARE_ACCESSORS(Ambience, AmbienceComponent)
ENTITY_REGISTRY_DECLARE_ACCESSORS(Sun, SunComponent)
ENTITY_REGISTRY_DECLARE_ACCESSORS(Mesh, MeshComponent)
ENTITY_REGISTRY_DECLARE_ACCESSORS(Matter, MatterComponent)
ENTITY_REGISTRY_DECLARE_ACCESSORS(Fluid, FluidComponent) // A container's contents (FluidSystem_UpdateWorld3d)
ENTITY_REGISTRY_DECLARE_ACCESSORS(Label, LabelComponent) // A body's name
ENTITY_REGISTRY_DECLARE_ACCESSORS(Substance, Substance) // What a body is made of (a matter body's palette holds its own)
ENTITY_REGISTRY_DECLARE_ACCESSORS(Motor, MotorComponent) // A 2D body's target angular velocity and torque limit (MotorSystem_Update)
ENTITY_REGISTRY_DECLARE_ACCESSORS(Damage, DamageComponent)
ENTITY_REGISTRY_DECLARE_ACCESSORS(Projectile, ProjectileComponent)
ENTITY_REGISTRY_DECLARE_ACCESSORS(Launcher, LauncherComponent)

// Mark the grid of every matter component as held (between MatterGrid_BeginCollect and MatterGrid_EndCollect).
void EntityRegistry_MarkMatterGrids(void);

// Copy the ids of every entity carrying a light into out_ids (up to capacity); returns the total count, which can exceed
// capacity. Used to find the light that applies to a world.
int EntityRegistry_GetLightEntities(EntityId *out_ids, int capacity);

#endif
