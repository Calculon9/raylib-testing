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

// Record or update the world storage location for an active entity (-1 for world root, >= 0 for world->objects).
bool EntityRegistry_SetLocation(EntityId entity_id, EntityId world_id, int array_index);

// Record or update the location of a 3D body (world/world3d.h): its world and its index in that world's bodies. A 3D
// body's id is an entity id like any other (components attach to it), but EntityRegistry_GetEntity returns NULL for it
// (it is not a Newtonoid2d); World3d_BodyOfId resolves it.
bool EntityRegistry_SetBody3dLocation(EntityId entity_id, EntityId world_id, int body_index);

// Read the location of a 3D body; false when the id is not a located 3D body.
bool EntityRegistry_GetBody3dLocation(EntityId entity_id, EntityId *out_world_id, int *out_body_index);

// Clear an entity location while preserving the ID for a world transfer.
bool EntityRegistry_ClearLocation(EntityId entity_id);

// Resolve an active ID to its current Newtonoid storage.
Newtonoid2d *EntityRegistry_GetEntity(EntityId entity_id);

// Resolve the world currently owning an active ID.
World2d *EntityRegistry_GetEntityWorld(EntityId entity_id);

// Resolve the world ID currently owning an active entity ID.
EntityId EntityRegistry_GetEntityWorldId(EntityId entity_id);

// Read the storage location associated with an active ID.
bool EntityRegistry_GetLocation(EntityId entity_id, EntityId *out_world_id, int *out_array_index);

// Capture the current component state of an entity into a description struct.
EntityDescription EntityRegistry_Describe(const Newtonoid2d *object);

// ============================================================================
// Generic Component Dispatchers
// ============================================================================

// Attach component data of the specified EntityComponentType to an EntityId.
// Returns false if parameters are invalid, or if a component of this type is already attached.
bool EntityRegistry_AttachComponent(EntityId entity_id, EntityComponentType type, const void *component_data);

// The kind of target an id is, for EntityComponent_AppliesTo: a WORLD (its id carries the WORLD tag), a located 3D
// BODY, a placed 2D ENTITY, or OBJECT (either) for an id not yet placed in a world, which the factory and the scene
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
bool EntityRegistry_AttachToPendingEntity(Newtonoid2d *entity, EntityComponentType type, const void *component_data);

// Allocate an id for a pending entity and attach the default health component to it (one place for
// the allocate/attach/unwind sequence). On failure the id is released and false is returned. After
// a later AddObjectToWorld failure the caller releases entity->id.
bool EntityRegistry_AssignIdWithDefaultHealth(Newtonoid2d *entity);

// ============================================================================
// Component Lifecycle Hooks
// ============================================================================

// Synchronise an entity's physical state (flags, velocity, sensor rules) when a component is attached.
void EntityLifecycle_ApplyAttachedComponent(Newtonoid2d *entity, EntityComponentType type, const void *component_data);

// Synchronise an entity's physical state (reverting flags, velocity, sensor rules) when a component is detached.
void EntityLifecycle_ApplyDetachedComponent(Newtonoid2d *entity, EntityComponentType type);

// ============================================================================
// Component Accessors - Rotor Component
// ============================================================================

// Attach a RotorComponent to an EntityId. Returns false if entity already has a component.
bool EntityRegistry_AttachRotor(EntityId entity_id, const RotorComponent *rotor);

// Retrieve the RotorComponent attached to an EntityId, or NULL if not attached.
RotorComponent *EntityRegistry_GetRotor(EntityId entity_id);

// Remove the RotorComponent from an EntityId. Returns false if no rotor was attached.
bool EntityRegistry_RemoveRotor(EntityId entity_id);

// ============================================================================
// Component Accessors - Gear Component
// ============================================================================

// Attach a GearComponent to an EntityId. Returns false if entity already has a component.
bool EntityRegistry_AttachGear(EntityId entity_id, const GearComponent *gear);

// Retrieve the GearComponent attached to an EntityId, or NULL if not attached.
GearComponent *EntityRegistry_GetGear(EntityId entity_id);

// Remove the GearComponent from an EntityId. Returns false if no gear was attached.
bool EntityRegistry_RemoveGear(EntityId entity_id);

// ============================================================================
// Component Accessors - Portal Component
// ============================================================================

// Attach a PortalComponent to an EntityId. Returns false if entity already has a component.
bool EntityRegistry_AttachPortal(EntityId entity_id, const PortalComponent *portal);

// Retrieve the PortalComponent attached to an EntityId, or NULL if not attached.
PortalComponent *EntityRegistry_GetPortal(EntityId entity_id);

// Remove the PortalComponent from an EntityId. Returns false if no portal was attached.
bool EntityRegistry_RemovePortal(EntityId entity_id);

// ============================================================================
// Component Accessors - Relation Component
// ============================================================================

// Attach a RelationComponent to an EntityId. Returns false if entity already has a component.
bool EntityRegistry_AttachRelation(EntityId entity_id, const RelationComponent *relation);

// Retrieve the RelationComponent attached to an EntityId, or NULL if not attached.
RelationComponent *EntityRegistry_GetRelation(EntityId entity_id);

// Remove the RelationComponent from an EntityId. Returns false if no relation was attached.
bool EntityRegistry_RemoveRelation(EntityId entity_id);

// ============================================================================
// Component Accessors - World Component
// ============================================================================

// Attach a WorldComponent (presence tag) to an EntityId. Returns false if already attached.
bool EntityRegistry_AttachWorld(EntityId entity_id, const WorldComponent *world);

// Retrieve the WorldComponent attached to an EntityId, or NULL if not attached.
WorldComponent *EntityRegistry_GetWorld(EntityId entity_id);

// Remove the WorldComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveWorld(EntityId entity_id);

// ============================================================================
// Component Accessors - Health Component
// ============================================================================

// Attach a HealthComponent to an EntityId. Returns false if invalid or already attached.
bool EntityRegistry_AttachHealth(EntityId entity_id, const HealthComponent *health);

// Retrieve the HealthComponent attached to an EntityId, or NULL if not attached.
HealthComponent *EntityRegistry_GetHealth(EntityId entity_id);

// Remove the HealthComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveHealth(EntityId entity_id);

// Attach a SpriteComponent to an EntityId. Returns false if invalid or already attached.
bool EntityRegistry_AttachSprite(EntityId entity_id, const SpriteComponent *sprite);

// Retrieve the SpriteComponent attached to an EntityId, or NULL if not attached.
SpriteComponent *EntityRegistry_GetSprite(EntityId entity_id);

// Remove the SpriteComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveSprite(EntityId entity_id);

// Attach an ExtrusionComponent to an EntityId. Returns false if invalid or already attached.
bool EntityRegistry_AttachExtrusion(EntityId entity_id, const ExtrusionComponent *extrusion);

// Retrieve the ExtrusionComponent attached to an EntityId, or NULL if not attached.
ExtrusionComponent *EntityRegistry_GetExtrusion(EntityId entity_id);

// Remove the ExtrusionComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveExtrusion(EntityId entity_id);

// Attach a LightComponent to an EntityId. Returns false if invalid or already attached.
bool EntityRegistry_AttachLight(EntityId entity_id, const LightComponent *light);

// Retrieve the LightComponent attached to an EntityId, or NULL if not attached.
LightComponent *EntityRegistry_GetLight(EntityId entity_id);

// Remove the LightComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveLight(EntityId entity_id);

// Attach a MaterialComponent to an EntityId. Returns false if invalid or already attached.
bool EntityRegistry_AttachMaterial(EntityId entity_id, const MaterialComponent *material);

// Retrieve the MaterialComponent attached to an EntityId, or NULL if not attached.
MaterialComponent *EntityRegistry_GetMaterial(EntityId entity_id);

// Remove the MaterialComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveMaterial(EntityId entity_id);

// Attach an AmbienceComponent to an EntityId (a world's id: see EntityComponent_AppliesTo). Returns false if invalid or
// already attached.
bool EntityRegistry_AttachAmbience(EntityId entity_id, const AmbienceComponent *ambience);

// Retrieve the AmbienceComponent attached to an EntityId, or NULL if not attached.
AmbienceComponent *EntityRegistry_GetAmbience(EntityId entity_id);

// Remove the AmbienceComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveAmbience(EntityId entity_id);

// Attach a SunComponent to an EntityId (a world's id: see EntityComponent_AppliesTo). Returns false if invalid or
// already attached.
bool EntityRegistry_AttachSun(EntityId entity_id, const SunComponent *sun);

// Retrieve the SunComponent attached to an EntityId, or NULL if not attached.
SunComponent *EntityRegistry_GetSun(EntityId entity_id);

// Remove the SunComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveSun(EntityId entity_id);
// Attach a MeshComponent to an EntityId (a 3D body's id: see EntityComponent_AppliesTo). Returns false if invalid or
// already attached.
bool EntityRegistry_AttachMesh(EntityId entity_id, const MeshComponent *mesh);

// Retrieve the MeshComponent attached to an EntityId, or NULL if not attached.
MeshComponent *EntityRegistry_GetMesh(EntityId entity_id);

// Remove the MeshComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveMesh(EntityId entity_id);
// Attach a MatterComponent to an EntityId (a 3D body's id). Returns false if invalid, already attached, or the body has a
// mesh (and EntityRegistry_AttachMesh refuses a body that has this).
bool EntityRegistry_AttachMatter(EntityId entity_id, const MatterComponent *matter);
// Retrieve the MatterComponent attached to an EntityId, or NULL if not attached.
MatterComponent *EntityRegistry_GetMatter(EntityId entity_id);
// Remove the MatterComponent from an EntityId. Returns false if none was attached. Its grid is left to the caller or the
// grid store's collection.
bool EntityRegistry_RemoveMatter(EntityId entity_id);
// Mark the grid of every matter component as held (between MatterGrid_BeginCollect and MatterGrid_EndCollect).
void EntityRegistry_MarkMatterGrids(void);

// Copy the ids of every entity carrying a light into out_ids (up to capacity); returns the total count, which can exceed
// capacity. Used to find the light that applies to a world.
int EntityRegistry_GetLightEntities(EntityId *out_ids, int capacity);

// Attach a DamageComponent to an EntityId. Returns false if invalid or already attached.
bool EntityRegistry_AttachDamage(EntityId entity_id, const DamageComponent *damage);

// Retrieve the DamageComponent attached to an EntityId, or NULL if not attached.
DamageComponent *EntityRegistry_GetDamage(EntityId entity_id);

// Remove the DamageComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveDamage(EntityId entity_id);

// Attach a ProjectileComponent to an EntityId. Returns false if invalid or already attached.
bool EntityRegistry_AttachProjectile(EntityId entity_id, const ProjectileComponent *projectile);

// Retrieve the ProjectileComponent attached to an EntityId, or NULL if not attached.
ProjectileComponent *EntityRegistry_GetProjectile(EntityId entity_id);

// Remove the ProjectileComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveProjectile(EntityId entity_id);

// Attach a LauncherComponent to an EntityId. Returns false if invalid or already attached.
bool EntityRegistry_AttachLauncher(EntityId entity_id, const LauncherComponent *launcher);

// Retrieve the LauncherComponent attached to an EntityId, or NULL if not attached.
// The pointer is invalidated by any Launcher attach or remove.
LauncherComponent *EntityRegistry_GetLauncher(EntityId entity_id);

// Remove the LauncherComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveLauncher(EntityId entity_id);

#endif
