#include "entities/entity_factory.h"
#include "entities/entity_registry.h"
#include "entities/gear.h"
#include "entities/portal.h"
#include "entities/rotor.h"
#include "entities/standard.h"
#include "world/world.h"

// Helper to clean up an allocated entity's surface vectors and struct allocation.
static void FreeAllocatedEntity(Newtonoid2d *entity)
{
    if (!entity)
    {
        return;
    }

    LArray *vectors = &entity->surface.surface_vectors;
    if (vectors->items && vectors->capacity > 0 && vectors->elem_bytes > 0)
    {
        size_t bytes = (size_t)vectors->capacity * vectors->elem_bytes;
        Deallocate(&vectors->items, bytes);
        vectors->items = NULL;
        vectors->count = 0;
        vectors->capacity = 0;
    }

    Deallocate((void **)&entity, sizeof(Newtonoid2d));
}

// Construct the physics body, allocate an ID, and attach each configured component.
Newtonoid2d *EntityFactory_Create(const EntityCreateParams *params)
{
    if (!params)
    {
        return NULL;
    }

    // Allocate the EntityId upfront so components and base physics share the same ID.
    EntityId id = EntityRegistry_AllocateId();
    if (id == INVALID_ENTITY_ID)
    {
        return NULL;
    }

    // Create physics body with appropriate geometry (portal, rotor, gear, or standard).
    Newtonoid2d *entity = NULL;
    if (params->component_flags & CREATION_COMPONENT_PORTAL)
    {
        entity = PortalEntity_Create(&params->physics);
    }
    else if (params->component_flags & CREATION_COMPONENT_ROTOR)
    {
        entity = RotorEntity_Create(&params->physics);
    }
    else if (params->component_flags & CREATION_COMPONENT_GEAR)
    {
        // Single source of truth: the gear's authored tooth_count drives its geometry. Derive
        // the base body's vertice_count (the tooth count CreateVertices_Gear consumes) from it
        // so visual teeth and meshing teeth can never diverge. The gear prefab therefore does
        // NOT author physics.vertice_count. GearEntity_Create validates the resulting count
        // against the vertex budget and rejects (returns NULL) if tooth_count is too high.
        Newtonoid2dParams gear_physics = params->physics;
        gear_physics.vertice_count = params->gear_params.tooth_count;
        entity = GearEntity_Create(&gear_physics);
    }
    else
    {
        entity = StandardEntity_Create(&params->physics);
    }

    if (!entity)
    {
        EntityRegistry_ReleaseId(id);
        return NULL;
    }

    entity->id = id;
    // A prefab may set how strongly gravity pulls this body (absent keeps the default of 1 set when it was built).
    if (params->physics.has_gravity_scale)
    {
        entity->gravity_scale = params->physics.gravity_scale;
    }
    // ... and its outline width (absent keeps the default hairline).
    if (params->physics.has_line_width)
    {
        entity->line_width = Newtonoid_ClampLineWidth(params->physics.line_width);
    }
    // ... and how brightly it glows (absent keeps it lit as usual).
    if (params->physics.has_emissive)
    {
        entity->emissive = Newtonoid_ClampEmissive(params->physics.emissive);
    }
    bool component_attached = true;

    // Entity-level metadata overrides (prefab "flags" block), applied before the components attach so a
    // component's own lifecycle flags are added on top of them.
    const EntityMetadataParams *metadata = &params->metadata;
    if (metadata->override_roles)
    {
        entity->roles = metadata->roles;
    }
    if (metadata->override_collision_mask)
    {
        entity->collision_role_mask = metadata->collision_role_mask;
    }
    entity->capabilities |= metadata->capabilities;
    entity->constraints |= metadata->constraints;
    entity->status_flags &= ~metadata->status_clear;

    // Attach each component and apply its entity-level lifecycle effects.
    if (component_attached && (params->component_flags & CREATION_COMPONENT_PORTAL))
    {
        PortalComponent portal = {0};
        component_attached = PortalComponent_Initialise(&portal, &params->portal_params) && EntityRegistry_AttachPortal(id, &portal);
        if (component_attached)
        {
            EntityLifecycle_ApplyAttachedComponent(entity, ENTITY_COMPONENT_PORTAL, &portal);
        }
    }
    if (component_attached && (params->component_flags & CREATION_COMPONENT_ROTOR))
    {
        RotorComponent rotor = {0};
        component_attached = RotorComponent_Initialise(&rotor, &params->rotor_params) &&
                             EntityRegistry_AttachRotor(id, &rotor);
        if (component_attached)
        {
            EntityLifecycle_ApplyAttachedComponent(entity, ENTITY_COMPONENT_ROTOR, &rotor);
        }
    }

    if (component_attached && (params->component_flags & CREATION_COMPONENT_GEAR))
    {
        GearComponent gear = {0};
        component_attached = GearComponent_Initialise(&gear, &params->gear_params) &&
                             EntityRegistry_AttachGear(id, &gear);
        if (component_attached)
        {
            EntityLifecycle_ApplyAttachedComponent(entity, ENTITY_COMPONENT_GEAR, &gear);
        }
    }

    if (component_attached && (params->component_flags & CREATION_COMPONENT_HEALTH))
    {
        HealthComponent health = {0};
        component_attached = HealthComponent_Initialise(&health, &params->health_params) &&
                             EntityRegistry_AttachToPendingEntity(entity, ENTITY_COMPONENT_HEALTH, &health);
    }

    if (component_attached && (params->component_flags & CREATION_COMPONENT_LAUNCHER))
    {
        // Same attach helper as Health; a launcher has no lifecycle effect, so the hook is a no-op.
        // Initialise validates the params (a failure unwinds below like every other component).
        LauncherComponent launcher = {0};
        component_attached = LauncherComponent_Initialise(&launcher, &params->launcher_params) &&
                             EntityRegistry_AttachToPendingEntity(entity, ENTITY_COMPONENT_LAUNCHER, &launcher);
    }

    if (component_attached && (params->component_flags & CREATION_COMPONENT_SPRITE))
    {
        // A sprite sets no physics capability flag, so there is no EntityLifecycle_Apply* call here
        // (its lifecycle arms are no-ops). The geometry constructor selected above is also untouched.
        SpriteComponent sprite = {0};
        component_attached = SpriteComponent_Initialise(&sprite, &params->sprite_params) &&
                             EntityRegistry_AttachSprite(id, &sprite);
    }

    if (component_attached && (params->component_flags & CREATION_COMPONENT_EXTRUSION))
    {
        // A visual height sets no physics flag, so (like the sprite) there is no lifecycle hook to apply.
        ExtrusionComponent extrusion = {0};
        component_attached = ExtrusionComponent_Initialise(&extrusion, &params->extrusion_params) &&
                             EntityRegistry_AttachExtrusion(id, &extrusion);
    }

    if (component_attached && (params->component_flags & CREATION_COMPONENT_LIGHT))
    {
        // A light is plain data (no lifecycle hook), like the extrusion.
        LightComponent light = {0};
        component_attached = LightComponent_Initialise(&light, &params->light_params) &&
                             EntityRegistry_AttachLight(id, &light);
    }

    if (component_attached && (params->component_flags & CREATION_COMPONENT_MATERIAL))
    {
        // A material is plain visual data (no lifecycle hook). A slot texture that fails to load keeps the slot
        // without a texture (the registry has logged it), so the entity is still created.
        MaterialComponent material = {0};
        component_attached = MaterialComponent_Initialise(&material, &params->material_params, NULL) &&
                             EntityRegistry_AttachMaterial(id, &material);
    }

    if (!component_attached)
    {
        FreeAllocatedEntity(entity);
        EntityRegistry_ReleaseId(id);
        return NULL;
    }

    return entity;
}

// Assemble an entity and insert it into the target world.
EntityId EntityFactory_Spawn(World2d *world, const EntityCreateParams *params, EntityId parent_id)
{
    if (!world || !params)
    {
        return INVALID_ENTITY_ID;
    }

    Newtonoid2d *entity = EntityFactory_Create(params);
    if (!entity)
    {
        return INVALID_ENTITY_ID;
    }

    EntityId id = entity->id;

    // AddObjectToWorld copies the entity into world->objects and binds location in EntityRegistry.
    EntityId registered_id = AddObjectToWorld(world, entity, parent_id);
    if (registered_id == INVALID_ENTITY_ID)
    {
        // Registration failed: release the ID and clean up heap entity.
        EntityRegistry_ReleaseId(id);
        FreeAllocatedEntity(entity);
        return INVALID_ENTITY_ID;
    }

    // The world's objects array now owns the surface vector items; free the temporary struct.
    Deallocate((void **)&entity, sizeof(Newtonoid2d));
    return id;
}
