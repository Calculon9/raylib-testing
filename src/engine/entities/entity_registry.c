/**********************************************************************************************
 *
 * ENTITY REGISTRY MODULE
 *
 * Provides centralised EntityId allocation, location tracking, and component attachment
 * storage using the generic SlotMap collection. Both entity locations and optional gameplay
 * components are stored in dense packed stores with sparse EntityId lookup tables.
 
 ENTITIES ARRAY (Sparse Handles)
  Entity 3 (ID: 3, Gen: 1) --------+
  Entity 8 (ID: 8, Gen: 1) -----+  |
                                |  |
 ROTOR COMPONENT STORE           |  |
  Dense Data Array:             v  v
    data[0] = Rotor for Entity 8  (Index 0)
    data[1] = Rotor for Entity 3  (Index 1)  <-- Packed contiguously!
 **********************************************************************************************/

#include "entities/entity_registry.h"
#include "common/common.h"
#include "world/world.h"
#include "world/universe.h"
#include "world/world3d.h" // The body side of component lifecycles (a portal on a 3D body)

// Stored record for an entity slot: world location tracking only.
// Component storage is separated into dedicated type-specific SlotMaps.
typedef struct EntitySlotRecord
{
    EntityId world_id;          // Owning world entity ID, or INVALID_ENTITY_ID if none.
    int array_index;            // -1 for world root, >= 0 for index in world->objects (or in world3d->bodies).
    bool has_location;          // Flag indicating whether location data is currently bound.
    bool is_body3d;             // The location is a 3D body (world3d->bodies), not a Newtonoid2d in world->objects.
} EntitySlotRecord;

// Dense component storage with a sparse EntityId -> dense index lookup table.
typedef struct ComponentStore
{
    void *dense_items;
    EntityId *dense_entities;
    int *sparse_indices;
    uint32_t *sparse_generations;
    int count;
    int dense_capacity;
    int sparse_capacity;
    size_t elem_bytes;
} ComponentStore;

// Central registry holding generational ID records and packed component stores.
typedef struct EntityRegistry
{
    SlotMap id_slots;           // Allocates/validates EntityIds (stores EntitySlotRecord).
    ComponentStore rotor_components;
    ComponentStore gear_components;
    ComponentStore portal_components;
    ComponentStore relation_components;
    ComponentStore health_components;
    ComponentStore world_components;
    ComponentStore sprite_components;
    ComponentStore damage_components;
    ComponentStore projectile_components;
    ComponentStore launcher_components;
    ComponentStore extrusion_components;
    ComponentStore light_components;
    ComponentStore material_components;
    ComponentStore ambience_components;
    ComponentStore sun_components;
    ComponentStore mesh_components;
    ComponentStore matter_components;
    bool is_initialised;        // Initialisation state flag.
} EntityRegistry;

static EntityRegistry registry = {0};

// Calculate the next packed-store capacity without depending on collection internals.
static int ComponentStore_NextCapacity(int capacity)
{
    int next_capacity = capacity > 0 ? (int)((float)capacity * 1.4f) + 1 : 4;
    return next_capacity > capacity ? next_capacity : capacity + 1;
}

// Initialise a dense component store and its sparse lookup table.
static bool ComponentStore_Init(ComponentStore *store, size_t elem_bytes, int initial_capacity)
{
    if (!store || elem_bytes == 0 || initial_capacity <= 0)
    {
        return false;
    }

    *store = (ComponentStore){0};
    store->elem_bytes = elem_bytes;
    store->dense_capacity = initial_capacity;
    store->sparse_capacity = initial_capacity;
    store->dense_items = AllocateBytes((size_t)initial_capacity * elem_bytes);
    store->dense_entities = AllocateBytes((size_t)initial_capacity * sizeof(EntityId));
    store->sparse_indices = AllocateBytes((size_t)initial_capacity * sizeof(int));
    store->sparse_generations = AllocateBytes((size_t)initial_capacity * sizeof(uint32_t));
    if (!store->dense_items || !store->dense_entities ||
        !store->sparse_indices || !store->sparse_generations)
    {
        if (store->dense_items) Deallocate(&store->dense_items, (size_t)initial_capacity * elem_bytes);
        if (store->dense_entities) Deallocate((void **)&store->dense_entities, (size_t)initial_capacity * sizeof(EntityId));
        if (store->sparse_indices) Deallocate((void **)&store->sparse_indices, (size_t)initial_capacity * sizeof(int));
        if (store->sparse_generations) Deallocate((void **)&store->sparse_generations, (size_t)initial_capacity * sizeof(uint32_t));
        *store = (ComponentStore){0};
        return false;
    }

    for (int i = 0; i < initial_capacity; i++)
    {
        store->sparse_indices[i] = -1;
        store->sparse_generations[i] = 0;
    }
    return true;
}

// Release all dense and sparse buffers owned by a component store.
static void ComponentStore_Clear(ComponentStore *store)
{
    if (!store)
    {
        return;
    }

    if (store->dense_items) Deallocate(&store->dense_items, (size_t)store->dense_capacity * store->elem_bytes);
    if (store->dense_entities) Deallocate((void **)&store->dense_entities, (size_t)store->dense_capacity * sizeof(EntityId));
    if (store->sparse_indices) Deallocate((void **)&store->sparse_indices, (size_t)store->sparse_capacity * sizeof(int));
    if (store->sparse_generations) Deallocate((void **)&store->sparse_generations, (size_t)store->sparse_capacity * sizeof(uint32_t));
    *store = (ComponentStore){0};
}

// Grow the sparse lookup table to cover an EntityId slot index.
static bool ComponentStore_GrowSparse(ComponentStore *store, uint32_t slot_index)
{
    if (slot_index < (uint32_t)store->sparse_capacity)
    {
        return true;
    }

    int new_capacity = store->sparse_capacity;
    while (slot_index >= (uint32_t)new_capacity)
    {
        new_capacity = ComponentStore_NextCapacity(new_capacity);
    }

    int *new_indices = AllocateBytes((size_t)new_capacity * sizeof(int));
    uint32_t *new_generations = AllocateBytes((size_t)new_capacity * sizeof(uint32_t));
    if (!new_indices || !new_generations)
    {
        if (new_indices) Deallocate((void **)&new_indices, (size_t)new_capacity * sizeof(int));
        if (new_generations) Deallocate((void **)&new_generations, (size_t)new_capacity * sizeof(uint32_t));
        return false;
    }

    MemoryCopy(new_indices, store->sparse_indices, (size_t)store->sparse_capacity * sizeof(int));
    MemoryCopy(new_generations, store->sparse_generations, (size_t)store->sparse_capacity * sizeof(uint32_t));
    for (int i = store->sparse_capacity; i < new_capacity; i++)
    {
        new_indices[i] = -1;
        new_generations[i] = 0;
    }
    Deallocate((void **)&store->sparse_indices, (size_t)store->sparse_capacity * sizeof(int));
    Deallocate((void **)&store->sparse_generations, (size_t)store->sparse_capacity * sizeof(uint32_t));
    store->sparse_indices = new_indices;
    store->sparse_generations = new_generations;
    store->sparse_capacity = new_capacity;
    return true;
}

// Grow dense component payload and owner arrays to contain one more item.
static bool ComponentStore_GrowDense(ComponentStore *store)
{
    if (store->count < store->dense_capacity)
    {
        return true;
    }

    int new_capacity = ComponentStore_NextCapacity(store->dense_capacity);
    void *new_items = AllocateBytes((size_t)new_capacity * store->elem_bytes);
    EntityId *new_entities = AllocateBytes((size_t)new_capacity * sizeof(EntityId));
    if (!new_items || !new_entities)
    {
        if (new_items) Deallocate(&new_items, (size_t)new_capacity * store->elem_bytes);
        if (new_entities) Deallocate((void **)&new_entities, (size_t)new_capacity * sizeof(EntityId));
        return false;
    }

    MemoryCopy(new_items, store->dense_items, (size_t)store->count * store->elem_bytes);
    MemoryCopy(new_entities, store->dense_entities, (size_t)store->count * sizeof(EntityId));
    Deallocate(&store->dense_items, (size_t)store->dense_capacity * store->elem_bytes);
    Deallocate((void **)&store->dense_entities, (size_t)store->dense_capacity * sizeof(EntityId));
    store->dense_items = new_items;
    store->dense_entities = new_entities;
    store->dense_capacity = new_capacity;
    return true;
}

// Return the dense index for an EntityId, or -1 when the component is absent/stale.
static int ComponentStore_Find(const ComponentStore *store, EntityId entity_id)
{
    if (!store || entity_id == INVALID_ENTITY_ID)
    {
        return -1;
    }

    uint32_t slot_index = EntityId_GetSlotIndex(entity_id);
    uint32_t generation = EntityId_GetGeneration(entity_id);
    if (slot_index >= (uint32_t)store->sparse_capacity)
    {
        return -1;
    }

    int dense_index = store->sparse_indices[slot_index];
    if (dense_index < 0 || dense_index >= store->count ||
        store->sparse_generations[slot_index] != generation ||
        store->dense_entities[dense_index] != entity_id)
    {
        return -1;
    }
    return dense_index;
}

// Attach a component to the dense store in O(1).
static bool ComponentStore_Attach(ComponentStore *store, EntityId entity_id, const void *component)
{
    if (!store || !component || entity_id == INVALID_ENTITY_ID ||
        !ComponentStore_GrowSparse(store, EntityId_GetSlotIndex(entity_id)) ||
        ComponentStore_Find(store, entity_id) >= 0 || !ComponentStore_GrowDense(store))
    {
        return false;
    }

    int dense_index = store->count++;
    MemoryCopy((char *)store->dense_items + ((size_t)dense_index * store->elem_bytes), component, store->elem_bytes);
    store->dense_entities[dense_index] = entity_id;
    store->sparse_indices[EntityId_GetSlotIndex(entity_id)] = dense_index;
    store->sparse_generations[EntityId_GetSlotIndex(entity_id)] = EntityId_GetGeneration(entity_id);
    return true;
}

// Retrieve a component from the dense store in O(1).
static void *ComponentStore_Get(const ComponentStore *store, EntityId entity_id)
{
    int dense_index = ComponentStore_Find(store, entity_id);
    return dense_index >= 0
               ? (char *)store->dense_items + ((size_t)dense_index * store->elem_bytes)
               : NULL;
}

// Remove a component with swap-pop in O(1).
static bool ComponentStore_Remove(ComponentStore *store, EntityId entity_id)
{
    int dense_index = ComponentStore_Find(store, entity_id);
    if (dense_index < 0)
    {
        return false;
    }

    int last_index = store->count - 1;
    uint32_t slot_index = EntityId_GetSlotIndex(entity_id);
    if (dense_index != last_index)
    {
        EntityId moved_entity = store->dense_entities[last_index];
        MemoryCopy((char *)store->dense_items + ((size_t)dense_index * store->elem_bytes),
                   (char *)store->dense_items + ((size_t)last_index * store->elem_bytes),
                   store->elem_bytes);
        store->dense_entities[dense_index] = moved_entity;
        store->sparse_indices[EntityId_GetSlotIndex(moved_entity)] = dense_index;
    }

    MemorySet((char *)store->dense_items + ((size_t)last_index * store->elem_bytes), 0, store->elem_bytes);
    store->dense_entities[last_index] = INVALID_ENTITY_ID;
    store->sparse_indices[slot_index] = -1;
    store->sparse_generations[slot_index] = 0;
    store->count--;
    return true;
}

// Initialise the entity registry and backing slot storage.
void EntityRegistry_Init(void)
{
    if (registry.is_initialised)
    {
        EntityRegistry_Shutdown();
    }

    // Allocate entity ID slot storage with initial capacity of 8 slots.
    registry.id_slots = MakeSlotMap(8, sizeof(EntitySlotRecord));

    // Allocate compact component stores; storage grows with attached component count.
    bool component_stores_ready =
        ComponentStore_Init(&registry.rotor_components, sizeof(RotorComponent), 8) &&
        ComponentStore_Init(&registry.gear_components, sizeof(GearComponent), 8) &&
        ComponentStore_Init(&registry.portal_components, sizeof(PortalComponent), 8) &&
        ComponentStore_Init(&registry.relation_components, sizeof(RelationComponent), 8) &&
        ComponentStore_Init(&registry.health_components, sizeof(HealthComponent), 8) &&
        ComponentStore_Init(&registry.world_components, sizeof(WorldComponent), 8) &&
        ComponentStore_Init(&registry.sprite_components, sizeof(SpriteComponent), 8) &&
        ComponentStore_Init(&registry.damage_components, sizeof(DamageComponent), 8) &&
        ComponentStore_Init(&registry.projectile_components, sizeof(ProjectileComponent), 8) &&
        ComponentStore_Init(&registry.launcher_components, sizeof(LauncherComponent), 8) &&
        ComponentStore_Init(&registry.extrusion_components, sizeof(ExtrusionComponent), 8) &&
        ComponentStore_Init(&registry.light_components, sizeof(LightComponent), 8) &&
        ComponentStore_Init(&registry.material_components, sizeof(MaterialComponent), 8) &&
        ComponentStore_Init(&registry.ambience_components, sizeof(AmbienceComponent), 4) &&
        ComponentStore_Init(&registry.sun_components, sizeof(SunComponent), 4) &&
        ComponentStore_Init(&registry.mesh_components, sizeof(MeshComponent), 4) &&
        ComponentStore_Init(&registry.matter_components, sizeof(MatterComponent), 4);

    if (!component_stores_ready)
    {
        LOG_ERROR("Entity registry component-store initialization failed.\n");
        ComponentStore_Clear(&registry.rotor_components);
        ComponentStore_Clear(&registry.gear_components);
        ComponentStore_Clear(&registry.portal_components);
        ComponentStore_Clear(&registry.relation_components);
        ComponentStore_Clear(&registry.health_components);
        ComponentStore_Clear(&registry.world_components);
        ComponentStore_Clear(&registry.sprite_components);
        ComponentStore_Clear(&registry.damage_components);
        ComponentStore_Clear(&registry.projectile_components);
        ComponentStore_Clear(&registry.launcher_components);
        ComponentStore_Clear(&registry.extrusion_components);
        ComponentStore_Clear(&registry.light_components);
        ComponentStore_Clear(&registry.material_components);
        ComponentStore_Clear(&registry.ambience_components);
        ComponentStore_Clear(&registry.sun_components);
        ComponentStore_Clear(&registry.mesh_components);
        ComponentStore_Clear(&registry.matter_components);
        ClearSlotMap(&registry.id_slots);
        return;
    }

    registry.is_initialised = true;
}

// Release all resources held by the registry and reset internal state.
void EntityRegistry_Shutdown(void)
{
    if (!registry.is_initialised)
    {
        return;
    }

    ClearSlotMap(&registry.id_slots);
    ComponentStore_Clear(&registry.rotor_components);
    ComponentStore_Clear(&registry.gear_components);
    ComponentStore_Clear(&registry.portal_components);
    ComponentStore_Clear(&registry.relation_components);
    ComponentStore_Clear(&registry.health_components);
    ComponentStore_Clear(&registry.world_components);
    ComponentStore_Clear(&registry.sprite_components);
    ComponentStore_Clear(&registry.damage_components);
    ComponentStore_Clear(&registry.projectile_components);
    ComponentStore_Clear(&registry.launcher_components);
    ComponentStore_Clear(&registry.extrusion_components);
    ComponentStore_Clear(&registry.light_components);
    ComponentStore_Clear(&registry.material_components);
    ComponentStore_Clear(&registry.ambience_components);
    ComponentStore_Clear(&registry.sun_components);
    ComponentStore_Clear(&registry.mesh_components);
    ComponentStore_Clear(&registry.matter_components);
    registry.is_initialised = false;
}

// Allocate a slot-based ID whose generation detects stale references.
EntityId EntityRegistry_AllocateId(void)
{
    if (!registry.is_initialised)
    {
        EntityRegistry_Init();
    }

    // Insert an empty location record with no world attachment.
    EntitySlotRecord empty_record = {
        .world_id = INVALID_ENTITY_ID,
        .array_index = -1,
        .has_location = false
    };
    SlotHandle handle = SlotMap_Insert(&registry.id_slots, &empty_record);
    return (EntityId)handle;
}

// Release an ID, clear its attached state, and advance generation to invalidate live handles.
void EntityRegistry_ReleaseId(EntityId entity_id)
{
    if (!registry.is_initialised || entity_id == INVALID_ENTITY_ID)
    {
        return;
    }

    // Also remove any attached components before invalidating the ID. Bound is ENTITY_COMPONENT_MAX
    // (not ENTITY_COMPONENT_HEALTH): the old bound stopped at HEALTH and so leaked the WORLD slot on
    // every release; extending it covers WORLD and the new SPRITE slot in one edit.
    for (int type = 1; type <= ENTITY_COMPONENT_MAX; type++)
    {
        EntityRegistry_RemoveComponent(entity_id, (EntityComponentType)type);
    }

    // Removing the slot from the slot map recycles it and advances its generation automatically.
    SlotMap_Remove(&registry.id_slots, (SlotHandle)entity_id);
}

// Return whether an ID currently refers to an active, valid slot.
bool EntityRegistry_IsIdActive(EntityId entity_id)
{
    if (!registry.is_initialised || entity_id == INVALID_ENTITY_ID)
    {
        return false;
    }

    return SlotMap_Contains(&registry.id_slots, (SlotHandle)entity_id);
}

// Inspect the next slot-based ID that would be allocated without advancing state.
EntityId EntityRegistry_GetNextId(void)
{
    if (!registry.is_initialised)
    {
        EntityRegistry_Init();
    }

    return (EntityId)SlotMap_GetNextHandle(&registry.id_slots);
}

// Record or update the world storage location for an active entity.
bool EntityRegistry_SetLocation(EntityId entity_id, EntityId world_id, int array_index)
{
    EntitySlotRecord *record = (EntitySlotRecord *)SlotMap_Get(&registry.id_slots, (SlotHandle)entity_id);
    if (!record || world_id == INVALID_ENTITY_ID || array_index < -1)
    {
        return false;
    }

    record->world_id = world_id;
    record->array_index = array_index;
    record->has_location = true;
    record->is_body3d = false;
    return true;
}

// Record or update the location of a 3D body: its world and its index in that world's World3d bodies.
bool EntityRegistry_SetBody3dLocation(EntityId entity_id, EntityId world_id, int body_index)
{
    if (body_index < 0 || !EntityRegistry_SetLocation(entity_id, world_id, body_index))
    {
        return false;
    }
    EntitySlotRecord *record = (EntitySlotRecord *)SlotMap_Get(&registry.id_slots, (SlotHandle)entity_id);
    record->is_body3d = true;
    return true;
}

// Read the location of a 3D body; false when the id is not a located 3D body.
bool EntityRegistry_GetBody3dLocation(EntityId entity_id, EntityId *out_world_id, int *out_body_index)
{
    EntitySlotRecord *record = (EntitySlotRecord *)SlotMap_Get(&registry.id_slots, (SlotHandle)entity_id);
    if (!record || !record->has_location || !record->is_body3d)
    {
        return false;
    }
    if (out_world_id)
    {
        *out_world_id = record->world_id;
    }
    if (out_body_index)
    {
        *out_body_index = record->array_index;
    }
    return true;
}

// Clear an entity location while preserving the ID and attached components (e.g. across a world transfer).
bool EntityRegistry_ClearLocation(EntityId entity_id)
{
    EntitySlotRecord *record = (EntitySlotRecord *)SlotMap_Get(&registry.id_slots, (SlotHandle)entity_id);
    if (!record)
    {
        return false;
    }

    record->world_id = INVALID_ENTITY_ID;
    record->array_index = -1;
    record->has_location = false;
    record->is_body3d = false;
    return true;
}

// Read the storage location associated with an active ID.
bool EntityRegistry_GetLocation(EntityId entity_id, EntityId *out_world_id, int *out_array_index)
{
    EntitySlotRecord *record = (EntitySlotRecord *)SlotMap_Get(&registry.id_slots, (SlotHandle)entity_id);
    if (!record || !record->has_location)
    {
        return false;
    }

    if (out_world_id)
    {
        *out_world_id = record->world_id;
    }
    if (out_array_index)
    {
        *out_array_index = record->array_index;
    }
    return true;
}

// Resolve the world ID currently owning an active entity ID.
EntityId EntityRegistry_GetEntityWorldId(EntityId entity_id)
{
    EntityId world_id = INVALID_ENTITY_ID;
    return EntityRegistry_GetLocation(entity_id, &world_id, NULL) ? world_id : INVALID_ENTITY_ID;
}

// Resolve an active ID to its current Newtonoid storage pointer.
Newtonoid2d *EntityRegistry_GetEntity(EntityId entity_id)
{
    EntityId world_id = INVALID_ENTITY_ID;
    int array_index = -1;
    if (!EntityRegistry_GetLocation(entity_id, &world_id, &array_index) ||
        EntityRegistry_GetBody3dLocation(entity_id, NULL, NULL))
    {
        return NULL; // Unplaced, or a 3D body (world3d.h: World3d_BodyOfId), which is not a Newtonoid2d
    }

    World2d *world = Universe_GetWorldById(&G_Universe, world_id);
    if (!world)
    {
        return NULL;
    }

    // An array index of -1 designates the root world bounding body.
    if (array_index < 0)
    {
        return &world->grid_space.object;
    }

    return (Newtonoid2d *)LArray_Get(&world->objects, array_index);
}

// Resolve the world currently owning an active ID.
World2d *EntityRegistry_GetEntityWorld(EntityId entity_id)
{
    EntityId world_id = EntityRegistry_GetEntityWorldId(entity_id);
    return Universe_GetWorldById(&G_Universe, world_id);
}

// ============================================================================
// Entity Description
// ============================================================================

// Capture the current component state of an entity into a description struct.
EntityDescription EntityRegistry_Describe(const Newtonoid2d *object)
{
    EntityDescription desc = {0};
    if (!object || object->id == INVALID_ENTITY_ID)
    {
        return desc;
    }

    desc.id = object->id;
    for (int type = 1; type <= ENTITY_COMPONENT_MAX; type++)
    {
        desc.components[type] = EntityRegistry_GetComponent(object->id, (EntityComponentType)type);
    }

    return desc;
}

// ============================================================================
// Generic Component Dispatchers
// ============================================================================

EntityComponentTarget EntityRegistry_TargetOf(EntityId entity_id)
{
    if (EntityRegistry_HasComponent(entity_id, ENTITY_COMPONENT_WORLD))
    {
        return COMPONENT_TARGET_WORLD;
    }
    // A located 3D body, or a placed 2D entity. An id not placed yet (the factory and the scene loader attach before
    // placing, a body's components included) may become either, so it takes what applies to either kind.
    if (EntityRegistry_GetBody3dLocation(entity_id, NULL, NULL))
    {
        return COMPONENT_TARGET_BODY;
    }
    return EntityRegistry_GetEntity(entity_id) ? COMPONENT_TARGET_ENTITY : COMPONENT_TARGET_OBJECT;
}

// Attach component data of the specified EntityComponentType to an EntityId. A component that does not apply to the
// id's kind (a world, which carries the WORLD tag, or a plain entity; see EntityComponent_AppliesTo) is refused. The
// WORLD tag itself is attached directly by world creation and is exempt.
bool EntityRegistry_AttachComponent(EntityId entity_id, EntityComponentType type, const void *component_data)
{
    if (!component_data)
    {
        return false;
    }
    if (type != ENTITY_COMPONENT_WORLD)
    {
        if (!(EntityComponent_AppliesTo(type) & EntityRegistry_TargetOf(entity_id)))
        {
            return false;
        }
    }

    switch (type)
    {
    case ENTITY_COMPONENT_PORTAL:
        return EntityRegistry_AttachPortal(entity_id, (const PortalComponent *)component_data);
    case ENTITY_COMPONENT_ROTOR:
        return EntityRegistry_AttachRotor(entity_id, (const RotorComponent *)component_data);
    case ENTITY_COMPONENT_GEAR:
        return EntityRegistry_AttachGear(entity_id, (const GearComponent *)component_data);
    case ENTITY_COMPONENT_RELATION:
        return EntityRegistry_AttachRelation(entity_id, (const RelationComponent *)component_data);
    case ENTITY_COMPONENT_HEALTH:
        return EntityRegistry_AttachHealth(entity_id, (const HealthComponent *)component_data);
    case ENTITY_COMPONENT_WORLD:
        return EntityRegistry_AttachWorld(entity_id, (const WorldComponent *)component_data);
    case ENTITY_COMPONENT_SPRITE:
        return EntityRegistry_AttachSprite(entity_id, (const SpriteComponent *)component_data);
    case ENTITY_COMPONENT_DAMAGE:
        return EntityRegistry_AttachDamage(entity_id, (const DamageComponent *)component_data);
    case ENTITY_COMPONENT_PROJECTILE:
        return EntityRegistry_AttachProjectile(entity_id, (const ProjectileComponent *)component_data);
    case ENTITY_COMPONENT_LAUNCHER:
        return EntityRegistry_AttachLauncher(entity_id, (const LauncherComponent *)component_data);
    case ENTITY_COMPONENT_EXTRUSION:
        return EntityRegistry_AttachExtrusion(entity_id, (const ExtrusionComponent *)component_data);
    case ENTITY_COMPONENT_LIGHT:
        return EntityRegistry_AttachLight(entity_id, (const LightComponent *)component_data);
    case ENTITY_COMPONENT_MATERIAL:
        return EntityRegistry_AttachMaterial(entity_id, (const MaterialComponent *)component_data);
    case ENTITY_COMPONENT_AMBIENCE:
        return EntityRegistry_AttachAmbience(entity_id, (const AmbienceComponent *)component_data);
    case ENTITY_COMPONENT_SUN:
        return EntityRegistry_AttachSun(entity_id, (const SunComponent *)component_data);
    case ENTITY_COMPONENT_MESH:
        return EntityRegistry_AttachMesh(entity_id, (const MeshComponent *)component_data);
    case ENTITY_COMPONENT_MATTER:
        return EntityRegistry_AttachMatter(entity_id, (const MatterComponent *)component_data);
    case ENTITY_COMPONENT_NONE:
    default:
        return false;
    }
}

// Retrieve a pointer to the component data attached to an EntityId, or NULL if not attached.
void *EntityRegistry_GetComponent(EntityId entity_id, EntityComponentType type)
{
    switch (type)
    {
    case ENTITY_COMPONENT_PORTAL:
        return (void *)EntityRegistry_GetPortal(entity_id);
    case ENTITY_COMPONENT_ROTOR:
        return (void *)EntityRegistry_GetRotor(entity_id);
    case ENTITY_COMPONENT_GEAR:
        return (void *)EntityRegistry_GetGear(entity_id);
    case ENTITY_COMPONENT_RELATION:
        return (void *)EntityRegistry_GetRelation(entity_id);
    case ENTITY_COMPONENT_HEALTH:
        return (void *)EntityRegistry_GetHealth(entity_id);
    case ENTITY_COMPONENT_WORLD:
        return (void *)EntityRegistry_GetWorld(entity_id);
    case ENTITY_COMPONENT_SPRITE:
        return (void *)EntityRegistry_GetSprite(entity_id);
    case ENTITY_COMPONENT_DAMAGE:
        return (void *)EntityRegistry_GetDamage(entity_id);
    case ENTITY_COMPONENT_PROJECTILE:
        return (void *)EntityRegistry_GetProjectile(entity_id);
    case ENTITY_COMPONENT_LAUNCHER:
        return (void *)EntityRegistry_GetLauncher(entity_id);
    case ENTITY_COMPONENT_EXTRUSION:
        return (void *)EntityRegistry_GetExtrusion(entity_id);
    case ENTITY_COMPONENT_LIGHT:
        return (void *)EntityRegistry_GetLight(entity_id);
    case ENTITY_COMPONENT_MATERIAL:
        return (void *)EntityRegistry_GetMaterial(entity_id);
    case ENTITY_COMPONENT_AMBIENCE:
        return (void *)EntityRegistry_GetAmbience(entity_id);
    case ENTITY_COMPONENT_SUN:
        return (void *)EntityRegistry_GetSun(entity_id);
    case ENTITY_COMPONENT_MESH:
        return (void *)EntityRegistry_GetMesh(entity_id);
    case ENTITY_COMPONENT_MATTER:
        return (void *)EntityRegistry_GetMatter(entity_id);
    case ENTITY_COMPONENT_NONE:
    default:
        return NULL;
    }
}

// Remove the component of the specified EntityComponentType from an EntityId.
bool EntityRegistry_RemoveComponent(EntityId entity_id, EntityComponentType type)
{
    switch (type)
    {
    case ENTITY_COMPONENT_PORTAL:
        return EntityRegistry_RemovePortal(entity_id);
    case ENTITY_COMPONENT_ROTOR:
        return EntityRegistry_RemoveRotor(entity_id);
    case ENTITY_COMPONENT_GEAR:
        return EntityRegistry_RemoveGear(entity_id);
    case ENTITY_COMPONENT_RELATION:
        return EntityRegistry_RemoveRelation(entity_id);
    case ENTITY_COMPONENT_HEALTH:
        return EntityRegistry_RemoveHealth(entity_id);
    case ENTITY_COMPONENT_WORLD:
        return EntityRegistry_RemoveWorld(entity_id);
    case ENTITY_COMPONENT_SPRITE:
        return EntityRegistry_RemoveSprite(entity_id);
    case ENTITY_COMPONENT_DAMAGE:
        return EntityRegistry_RemoveDamage(entity_id);
    case ENTITY_COMPONENT_PROJECTILE:
        return EntityRegistry_RemoveProjectile(entity_id);
    case ENTITY_COMPONENT_LAUNCHER:
        return EntityRegistry_RemoveLauncher(entity_id);
    case ENTITY_COMPONENT_EXTRUSION:
        return EntityRegistry_RemoveExtrusion(entity_id);
    case ENTITY_COMPONENT_LIGHT:
        return EntityRegistry_RemoveLight(entity_id);
    case ENTITY_COMPONENT_MATERIAL:
        return EntityRegistry_RemoveMaterial(entity_id);
    case ENTITY_COMPONENT_AMBIENCE:
        return EntityRegistry_RemoveAmbience(entity_id);
    case ENTITY_COMPONENT_SUN:
        return EntityRegistry_RemoveSun(entity_id);
    case ENTITY_COMPONENT_MESH:
        return EntityRegistry_RemoveMesh(entity_id);
    case ENTITY_COMPONENT_MATTER:
        return EntityRegistry_RemoveMatter(entity_id);
    case ENTITY_COMPONENT_NONE:
    default:
        return false;
    }
}

// Check whether an EntityId currently has a component of the specified EntityComponentType attached.
bool EntityRegistry_HasComponent(EntityId entity_id, EntityComponentType type)
{
    return EntityRegistry_GetComponent(entity_id, type) != NULL;
}

// ============================================================================
// Component Lifecycle Hooks
// ============================================================================

// Synchronise an entity's physical state (flags, velocity, sensor rules) when a component is
// attached. The position-lock and auto-spin side effects are now OPT-IN: they are read from
// the component's resolved policy (lock_position/auto_spin/spin_rate), which the create/parse
// path defaults to historic behaviour (locked + spinning) and the attach path may opt out of.
// Portal SENSOR + NO_CONTACT_RESPONSE + role-mask-NONE remain unconditional (a genuine portal
// behaviour dependency); only the portal's position lock is gated on its policy. Every
// dereference of component_data is NULL-guarded because the signature permits NULL (in which
// case no opt-in flag is applied).
void EntityLifecycle_ApplyAttachedComponent(Newtonoid2d *entity, EntityComponentType type, const void *component_data)
{
    if (!entity)
    {
        return;
    }

    switch (type)
    {
    case ENTITY_COMPONENT_PORTAL:
    {
        // Sensor + no-contact-response + cleared role mask are unconditional: portal overlap
        // detection depends on them. Only the position lock is opt-in.
        entity->capabilities |= ENTITY_CAPABILITY_SENSOR;
        entity->constraints |= ENTITY_CONSTRAINT_NO_CONTACT_RESPONSE;
        entity->collision_role_mask = ENTITY_ROLE_NONE;

        const PortalComponent *portal = (const PortalComponent *)component_data;
        if (portal && portal->lock_position)
        {
            entity->constraints |= ENTITY_CONSTRAINT_PINNED;
        }
        break;
    }

    case ENTITY_COMPONENT_ROTOR:
    {
        // Lock and auto-spin only when the resolved rotor policy opts in.
        const RotorComponent *rotor = (const RotorComponent *)component_data;
        if (rotor && rotor->lock_position)
        {
            entity->constraints |= ENTITY_CONSTRAINT_PINNED;
        }
        if (rotor && rotor->auto_spin && entity->angular_velocity == 0.0f)
        {
            entity->angular_velocity = (rotor->spin_rate > 0.0f) ? rotor->spin_rate : 2.0f;
        }
        break;
    }

    case ENTITY_COMPONENT_GEAR:
    {
        // Lock and auto-spin only when the resolved gear policy opts in.
        const GearComponent *gear = (const GearComponent *)component_data;
        if (gear && gear->lock_position)
        {
            entity->constraints |= ENTITY_CONSTRAINT_PINNED;
        }
        if (gear && gear->auto_spin && entity->angular_velocity == 0.0f)
        {
            entity->angular_velocity = (gear->spin_rate > 0.0f) ? gear->spin_rate : 2.0f;
        }
        break;
    }

    case ENTITY_COMPONENT_HEALTH:
        entity->capabilities |= ENTITY_CAPABILITY_DAMAGEABLE;
        break;

    case ENTITY_COMPONENT_RELATION:
    case ENTITY_COMPONENT_NONE:
    default:
        break;
    }
}

// Return whether any OTHER still-attached structural component (portal/rotor/gear),
// excluding the one being detached, has opted into the position lock. The detaching
// component is still in its store when the detach hook runs (the hook precedes
// ComponentStore_Remove in RemoveRotor/RemoveGear/RemovePortal), so it MUST be excluded via
// `detaching` or the departing component would keep its own lock alive forever. Used by
// detach to release the lock only when no remaining component still wants it.
static bool AnyOtherAttachedComponentWantsLock(EntityId id, EntityComponentType detaching)
{
    if (detaching != ENTITY_COMPONENT_PORTAL)
    {
        const PortalComponent *portal = EntityRegistry_GetPortal(id);
        if (portal && portal->lock_position)
        {
            return true;
        }
    }
    if (detaching != ENTITY_COMPONENT_ROTOR)
    {
        const RotorComponent *rotor = EntityRegistry_GetRotor(id);
        if (rotor && rotor->lock_position)
        {
            return true;
        }
    }
    if (detaching != ENTITY_COMPONENT_GEAR)
    {
        const GearComponent *gear = EntityRegistry_GetGear(id);
        if (gear && gear->lock_position)
        {
            return true;
        }
    }
    return false;
}

// Synchronise an entity's physical state (reverting flags, velocity, sensor rules) when a
// component is detached. The position lock is now released UNLESS some OTHER surviving
// constraining component still opts into it (resolved lock_position), rather than keying on
// mere component presence, so detaching does not strand a lock the user never asked for.
void EntityLifecycle_ApplyDetachedComponent(Newtonoid2d *entity, EntityComponentType type)
{
    if (!entity)
    {
        return;
    }

    switch (type)
    {
    case ENTITY_COMPONENT_PORTAL:
        // Revert portal sensor and no-contact flags.
        entity->capabilities &= ~ENTITY_CAPABILITY_SENSOR;
        entity->constraints &= ~ENTITY_CONSTRAINT_NO_CONTACT_RESPONSE;

        // Restore standard collision mask if it was cleared by the portal.
        if (entity->collision_role_mask == ENTITY_ROLE_NONE)
        {
            entity->collision_role_mask = ENTITY_DEFAULT_COLLISION_ROLE_MASK;
        }

        // Release position lock unless another surviving component still wants it.
        if (!AnyOtherAttachedComponentWantsLock(entity->id, ENTITY_COMPONENT_PORTAL))
        {
            entity->constraints &= ~ENTITY_CONSTRAINT_PINNED;
        }
        break;

    case ENTITY_COMPONENT_ROTOR:
        // Stop active rotation and release position lock unless another component wants it.
        entity->angular_velocity = 0.0f;
        if (!AnyOtherAttachedComponentWantsLock(entity->id, ENTITY_COMPONENT_ROTOR))
        {
            entity->constraints &= ~ENTITY_CONSTRAINT_PINNED;
        }
        break;

    case ENTITY_COMPONENT_GEAR:
        // Stop active rotation and release position lock unless another component wants it.
        entity->angular_velocity = 0.0f;
        if (!AnyOtherAttachedComponentWantsLock(entity->id, ENTITY_COMPONENT_GEAR))
        {
            entity->constraints &= ~ENTITY_CONSTRAINT_PINNED;
        }
        break;

    case ENTITY_COMPONENT_HEALTH:
        entity->capabilities &= ~ENTITY_CAPABILITY_DAMAGEABLE;
        break;

    case ENTITY_COMPONENT_RELATION:
    case ENTITY_COMPONENT_NONE:
    default:
        break;
    }
}

// Attach a component to an entity that has an id but is not yet stored in a world, then apply its
// lifecycle hook to the supplied struct (the registry cannot resolve a pending entity itself).
bool EntityRegistry_AttachToPendingEntity(Newtonoid2d *entity, EntityComponentType type, const void *component_data)
{
    if (!entity || entity->id == INVALID_ENTITY_ID ||
        !EntityRegistry_AttachComponent(entity->id, type, component_data))
    {
        return false;
    }

    EntityLifecycle_ApplyAttachedComponent(entity, type, component_data);
    return true;
}

// Allocate an id for a pending entity and attach the default health component to it.
bool EntityRegistry_AssignIdWithDefaultHealth(Newtonoid2d *entity)
{
    if (!entity)
    {
        return false;
    }

    EntityId id = EntityRegistry_AllocateId();
    if (id == INVALID_ENTITY_ID)
    {
        return false;
    }

    HealthComponent health = {0};
    entity->id = id;
    if (HealthComponent_InitialiseDefault(&health) &&
        EntityRegistry_AttachToPendingEntity(entity, ENTITY_COMPONENT_HEALTH, &health))
    {
        return true;
    }

    EntityRegistry_ReleaseId(id);
    entity->id = INVALID_ENTITY_ID;
    return false;
}

// ============================================================================
// Component Accessors - Rotor Component
// ============================================================================

// Attach a RotorComponent to an EntityId. Returns false if entity already has a component.
bool EntityRegistry_AttachRotor(EntityId entity_id, const RotorComponent *rotor)
{
    if (!registry.is_initialised || !rotor || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }

    // Prevent duplicate component attachment.
    if (!ComponentStore_Attach(&registry.rotor_components, entity_id, rotor))
    {
        return false;
    }

    // Synchronise physical state if entity is currently stored in a world.
    Newtonoid2d *entity = EntityRegistry_GetEntity(entity_id);
    if (entity)
    {
        EntityLifecycle_ApplyAttachedComponent(entity, ENTITY_COMPONENT_ROTOR, rotor);
    }

    return true;
}

// Retrieve the RotorComponent attached to an EntityId, or NULL if not attached.
RotorComponent *EntityRegistry_GetRotor(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }

    return (RotorComponent *)ComponentStore_Get(&registry.rotor_components, entity_id);
}

// Remove the RotorComponent from an EntityId. Returns false if no rotor was attached.
bool EntityRegistry_RemoveRotor(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }

    // Synchronise physical state if entity is currently stored in a world.
    Newtonoid2d *entity = EntityRegistry_GetEntity(entity_id);
    if (entity)
    {
        EntityLifecycle_ApplyDetachedComponent(entity, ENTITY_COMPONENT_ROTOR);
    }

    return ComponentStore_Remove(&registry.rotor_components, entity_id);
}

// ============================================================================
// Component Accessors - Gear Component
// ============================================================================

// Attach a GearComponent to an EntityId. Returns false if entity already has a component.
bool EntityRegistry_AttachGear(EntityId entity_id, const GearComponent *gear)
{
    if (!registry.is_initialised || !gear || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }

    // Prevent duplicate component attachment.
    if (!ComponentStore_Attach(&registry.gear_components, entity_id, gear))
    {
        return false;
    }

    // Synchronise physical state if entity is currently stored in a world.
    Newtonoid2d *entity = EntityRegistry_GetEntity(entity_id);
    if (entity)
    {
        EntityLifecycle_ApplyAttachedComponent(entity, ENTITY_COMPONENT_GEAR, gear);
    }

    return true;
}

// Retrieve the GearComponent attached to an EntityId, or NULL if not attached.
GearComponent *EntityRegistry_GetGear(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }

    return (GearComponent *)ComponentStore_Get(&registry.gear_components, entity_id);
}

// Remove the GearComponent from an EntityId. Returns false if no gear was attached.
bool EntityRegistry_RemoveGear(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }

    // Synchronise physical state if entity is currently stored in a world.
    Newtonoid2d *entity = EntityRegistry_GetEntity(entity_id);
    if (entity)
    {
        EntityLifecycle_ApplyDetachedComponent(entity, ENTITY_COMPONENT_GEAR);
    }

    return ComponentStore_Remove(&registry.gear_components, entity_id);
}

// ============================================================================
// Component Accessors - Portal Component
// ============================================================================

// Attach a PortalComponent to an EntityId. Returns false if entity already has a component.
bool EntityRegistry_AttachPortal(EntityId entity_id, const PortalComponent *portal)
{
    if (!registry.is_initialised || !PortalComponent_IsValid(portal) ||
        !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }

    // Prevent duplicate component attachment.
    if (!ComponentStore_Attach(&registry.portal_components, entity_id, portal))
    {
        return false;
    }

    // Synchronise physical state if entity is currently stored in a world.
    Newtonoid2d *entity = EntityRegistry_GetEntity(entity_id);
    if (entity)
    {
        EntityLifecycle_ApplyAttachedComponent(entity, ENTITY_COMPONENT_PORTAL, portal);
    }
    else
    {
        // A located 3D body takes the portal's flags through the body lifecycle (world3d.h); an unplaced id gets them
        // when it is added.
        World3d_ApplyAttachedComponent(World3d_BodyOfId(entity_id, NULL), ENTITY_COMPONENT_PORTAL, portal);
    }

    return true;
}

// Retrieve the PortalComponent attached to an EntityId, or NULL if not attached.
PortalComponent *EntityRegistry_GetPortal(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }

    return (PortalComponent *)ComponentStore_Get(&registry.portal_components, entity_id);
}

// Remove the PortalComponent from an EntityId. Returns false if no portal was attached.
bool EntityRegistry_RemovePortal(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }

    // Synchronise physical state if entity is currently stored in a world.
    Newtonoid2d *entity = EntityRegistry_GetEntity(entity_id);
    if (entity)
    {
        EntityLifecycle_ApplyDetachedComponent(entity, ENTITY_COMPONENT_PORTAL);
    }
    else
    {
        World3d_ApplyDetachedComponent(World3d_BodyOfId(entity_id, NULL), ENTITY_COMPONENT_PORTAL);
    }

    // Clear the other endpoint's destination before removing this component.
    PortalComponent *portal = EntityRegistry_GetPortal(entity_id);
    if (portal && portal->portal_destination_id != INVALID_ENTITY_ID)
    {
        PortalComponent *target = EntityRegistry_GetPortal(portal->portal_destination_id);
        if (target && target->portal_destination_id == entity_id)
        {
            target->portal_destination_id = INVALID_ENTITY_ID;
        }
    }

    return ComponentStore_Remove(&registry.portal_components, entity_id);
}

// ============================================================================
// Component Accessors - Relation Component
// ============================================================================

// Attach a RelationComponent to an EntityId. Returns false if entity already has a component.
bool EntityRegistry_AttachRelation(EntityId entity_id, const RelationComponent *relation)
{
    if (!registry.is_initialised || !relation || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }

    // Prevent duplicate component attachment.
    if (!ComponentStore_Attach(&registry.relation_components, entity_id, relation))
    {
        return false;
    }
    return true;
}

// Retrieve the RelationComponent attached to an EntityId, or NULL if not attached.
RelationComponent *EntityRegistry_GetRelation(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }

    return (RelationComponent *)ComponentStore_Get(&registry.relation_components, entity_id);
}

// Remove the RelationComponent from an EntityId. Returns false if no relation was attached.
bool EntityRegistry_RemoveRelation(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }

    return ComponentStore_Remove(&registry.relation_components, entity_id);
}

// ============================================================================
// Component Accessors - World Component
// ============================================================================

// Attach a WorldComponent (presence tag) to an EntityId. Returns false if already attached.
// No lifecycle hook: a world body must NOT receive entity physics flags (sensor/position-lock);
// the tag only marks the id as a world node for classification.
bool EntityRegistry_AttachWorld(EntityId entity_id, const WorldComponent *world)
{
    if (!registry.is_initialised || !world || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }

    return ComponentStore_Attach(&registry.world_components, entity_id, world);
}

// Retrieve the WorldComponent attached to an EntityId, or NULL if not attached.
WorldComponent *EntityRegistry_GetWorld(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }

    return (WorldComponent *)ComponentStore_Get(&registry.world_components, entity_id);
}

// Remove the WorldComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveWorld(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }

    return ComponentStore_Remove(&registry.world_components, entity_id);
}

// Attach a HealthComponent to an EntityId and enable its damageable capability.
bool EntityRegistry_AttachHealth(EntityId entity_id, const HealthComponent *health)
{
    if (!registry.is_initialised || !HealthComponent_IsValid(health) ||
        !EntityRegistry_IsIdActive(entity_id) ||
        !ComponentStore_Attach(&registry.health_components, entity_id, health))
    {
        return false;
    }

    Newtonoid2d *entity = EntityRegistry_GetEntity(entity_id);
    if (entity)
    {
        EntityLifecycle_ApplyAttachedComponent(entity, ENTITY_COMPONENT_HEALTH, health);
    }
    else
    {
        // A located 3D body takes the same flags (DAMAGEABLE) through the body lifecycle (world3d.h).
        World3d_ApplyAttachedComponent(World3d_BodyOfId(entity_id, NULL), ENTITY_COMPONENT_HEALTH, health);
    }

    return true;
}

// Retrieve the HealthComponent attached to an EntityId, or NULL if not attached.
HealthComponent *EntityRegistry_GetHealth(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }

    return (HealthComponent *)ComponentStore_Get(&registry.health_components, entity_id);
}

// Remove a HealthComponent from an EntityId and clear its damageable capability.
bool EntityRegistry_RemoveHealth(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id) ||
        !EntityRegistry_GetHealth(entity_id))
    {
        return false;
    }

    Newtonoid2d *entity = EntityRegistry_GetEntity(entity_id);
    if (entity)
    {
        EntityLifecycle_ApplyDetachedComponent(entity, ENTITY_COMPONENT_HEALTH);
    }
    else
    {
        World3d_ApplyDetachedComponent(World3d_BodyOfId(entity_id, NULL), ENTITY_COMPONENT_HEALTH);
    }

    return ComponentStore_Remove(&registry.health_components, entity_id);
}

// Attach a SpriteComponent to an EntityId. Returns false if invalid or already attached.
// No lifecycle hook: a sprite is a pure visual and sets NO physics capability flag (unlike health's
// DAMAGEABLE), so EntityLifecycle_Apply* has nothing to arm for it.
bool EntityRegistry_AttachSprite(EntityId entity_id, const SpriteComponent *sprite)
{
    if (!registry.is_initialised || !SpriteComponent_IsValid(sprite) ||
        !EntityRegistry_IsIdActive(entity_id) ||
        !ComponentStore_Attach(&registry.sprite_components, entity_id, sprite))
    {
        return false;
    }

    return true;
}

// Retrieve the SpriteComponent attached to an EntityId, or NULL if not attached.
SpriteComponent *EntityRegistry_GetSprite(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }

    return (SpriteComponent *)ComponentStore_Get(&registry.sprite_components, entity_id);
}

// Remove a SpriteComponent from an EntityId. Returns false if none was attached.
// No lifecycle hook (see EntityRegistry_AttachSprite).
bool EntityRegistry_RemoveSprite(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }

    return ComponentStore_Remove(&registry.sprite_components, entity_id);
}

// ============================================================================
// Component Accessors - Damage Component
// ============================================================================

// Attach a DamageComponent to an EntityId. Returns false if invalid or already attached.
// No lifecycle hook: damage is plain data and sets no capability flag.
bool EntityRegistry_AttachDamage(EntityId entity_id, const DamageComponent *damage)
{
    return registry.is_initialised && DamageComponent_IsValid(damage) &&
           EntityRegistry_IsIdActive(entity_id) &&
           ComponentStore_Attach(&registry.damage_components, entity_id, damage);
}

// Retrieve the DamageComponent attached to an EntityId, or NULL if not attached.
DamageComponent *EntityRegistry_GetDamage(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }

    return (DamageComponent *)ComponentStore_Get(&registry.damage_components, entity_id);
}

// Remove a DamageComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveDamage(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }

    return ComponentStore_Remove(&registry.damage_components, entity_id);
}

// ============================================================================
// Component Accessors - Extrusion Component
// ============================================================================

// Attach an ExtrusionComponent to an EntityId. Returns false if invalid or already attached.
// No lifecycle hook: a visual height sets no capability flag and changes no physics.
bool EntityRegistry_AttachExtrusion(EntityId entity_id, const ExtrusionComponent *extrusion)
{
    return registry.is_initialised && ExtrusionComponent_IsValid(extrusion) &&
           EntityRegistry_IsIdActive(entity_id) &&
           ComponentStore_Attach(&registry.extrusion_components, entity_id, extrusion);
}

// Retrieve the ExtrusionComponent attached to an EntityId, or NULL if not attached.
ExtrusionComponent *EntityRegistry_GetExtrusion(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }
    return (ExtrusionComponent *)ComponentStore_Get(&registry.extrusion_components, entity_id);
}

// Remove the ExtrusionComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveExtrusion(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }
    return ComponentStore_Remove(&registry.extrusion_components, entity_id);
}

// ============================================================================
// Component Accessors - Light Component
// ============================================================================

// Attach a LightComponent to an EntityId. Returns false if invalid or already attached.
// No lifecycle hook: a light is plain data and sets no capability flag.
bool EntityRegistry_AttachLight(EntityId entity_id, const LightComponent *light)
{
    return registry.is_initialised && LightComponent_IsValid(light) &&
           EntityRegistry_IsIdActive(entity_id) &&
           ComponentStore_Attach(&registry.light_components, entity_id, light);
}

// Retrieve the LightComponent attached to an EntityId, or NULL if not attached.
LightComponent *EntityRegistry_GetLight(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }
    return (LightComponent *)ComponentStore_Get(&registry.light_components, entity_id);
}

// Remove the LightComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveLight(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }
    return ComponentStore_Remove(&registry.light_components, entity_id);
}

// ============================================================================
// Component Accessors - Material Component
// ============================================================================

// Attach a MaterialComponent to an EntityId. Returns false if invalid or already attached.
// No lifecycle hook: a material is plain visual data and sets no capability flag.
bool EntityRegistry_AttachMaterial(EntityId entity_id, const MaterialComponent *material)
{
    return registry.is_initialised && MaterialComponent_IsValid(material) &&
           EntityRegistry_IsIdActive(entity_id) &&
           ComponentStore_Attach(&registry.material_components, entity_id, material);
}

// Retrieve the MaterialComponent attached to an EntityId, or NULL if not attached.
MaterialComponent *EntityRegistry_GetMaterial(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }
    return (MaterialComponent *)ComponentStore_Get(&registry.material_components, entity_id);
}

// Remove the MaterialComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveMaterial(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }
    return ComponentStore_Remove(&registry.material_components, entity_id);
}

// ============================================================================
// Component Accessors - Ambience Component
// ============================================================================

// Attach an AmbienceComponent to an EntityId (a world's). Returns false if invalid or already attached.
// No lifecycle hook: an ambience is plain visual data.
bool EntityRegistry_AttachAmbience(EntityId entity_id, const AmbienceComponent *ambience)
{
    return registry.is_initialised && AmbienceComponent_IsValid(ambience) && EntityRegistry_IsIdActive(entity_id) &&
           ComponentStore_Attach(&registry.ambience_components, entity_id, ambience);
}

// Retrieve the AmbienceComponent attached to an EntityId, or NULL if not attached.
AmbienceComponent *EntityRegistry_GetAmbience(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }
    return (AmbienceComponent *)ComponentStore_Get(&registry.ambience_components, entity_id);
}

// Remove the AmbienceComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveAmbience(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }
    return ComponentStore_Remove(&registry.ambience_components, entity_id);
}

// ============================================================================
// Component Accessors - Sun Component
// ============================================================================

// Attach a SunComponent to an EntityId (a world's). Returns false if invalid or already attached.
// No lifecycle hook: a sun is plain visual data.
bool EntityRegistry_AttachSun(EntityId entity_id, const SunComponent *sun)
{
    return registry.is_initialised && SunComponent_IsValid(sun) && EntityRegistry_IsIdActive(entity_id) &&
           ComponentStore_Attach(&registry.sun_components, entity_id, sun);
}

// Retrieve the SunComponent attached to an EntityId, or NULL if not attached.
SunComponent *EntityRegistry_GetSun(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }
    return (SunComponent *)ComponentStore_Get(&registry.sun_components, entity_id);
}

// Remove the SunComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveSun(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }
    return ComponentStore_Remove(&registry.sun_components, entity_id);
}
// ============================================================================
// Component Accessors - Mesh Component
// ============================================================================

// Attach a MeshComponent to an EntityId (a 3D body's). Returns false if invalid or already attached.
// No lifecycle hook: a mesh only changes how the body is drawn.
bool EntityRegistry_AttachMesh(EntityId entity_id, const MeshComponent *mesh)
{
    // A matter body's look is its cells, so it takes no mesh (and a mesh body takes no matter: AttachMatter).
    return registry.is_initialised && MeshComponent_IsValid(mesh) && EntityRegistry_IsIdActive(entity_id) &&
           !ComponentStore_Get(&registry.matter_components, entity_id) &&
           ComponentStore_Attach(&registry.mesh_components, entity_id, mesh);
}

// Retrieve the MeshComponent attached to an EntityId, or NULL if not attached.
MeshComponent *EntityRegistry_GetMesh(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }
    return (MeshComponent *)ComponentStore_Get(&registry.mesh_components, entity_id);
}

// Remove the MeshComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveMesh(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }
    return ComponentStore_Remove(&registry.mesh_components, entity_id);
}

// ============================================================================
// Component Accessors - Matter Component
// ============================================================================

// Attach a MatterComponent to an EntityId (a 3D body's). Returns false if invalid, already attached, or the body has a
// mesh. No lifecycle hook: the caller (MatterBody_Convert, the scene loader) rebuilds the body from the grid.
bool EntityRegistry_AttachMatter(EntityId entity_id, const MatterComponent *matter)
{
    return registry.is_initialised && MatterComponent_IsValid(matter) && EntityRegistry_IsIdActive(entity_id) &&
           !ComponentStore_Get(&registry.mesh_components, entity_id) &&
           ComponentStore_Attach(&registry.matter_components, entity_id, matter);
}

// Retrieve the MatterComponent attached to an EntityId, or NULL if not attached.
MatterComponent *EntityRegistry_GetMatter(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }
    return (MatterComponent *)ComponentStore_Get(&registry.matter_components, entity_id);
}

// Remove the MatterComponent from an EntityId. Returns false if none was attached. The grid is not freed here: the
// caller releases it, or the grid store's collection does once nothing holds it.
bool EntityRegistry_RemoveMatter(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }
    return ComponentStore_Remove(&registry.matter_components, entity_id);
}

// Mark every matter component's grid as held, for the grid store's collection (MatterGrid_BeginCollect / EndCollect).
// Walks the component store itself, so a component whose body has no place yet (a scene being loaded) still counts.
void EntityRegistry_MarkMatterGrids(void)
{
    if (!registry.is_initialised)
    {
        return;
    }
    const MatterComponent *matter = (const MatterComponent *)registry.matter_components.dense_items;
    for (int i = 0; i < registry.matter_components.count; i++)
    {
        MatterGrid_Mark(matter[i].grid);
    }
}
// Copy the ids of every entity that carries a light into out_ids (up to capacity) and return how many there are in
// total (which can exceed capacity). The light store is packed, so this is a straight copy of a short list.
int EntityRegistry_GetLightEntities(EntityId *out_ids, int capacity)
{
    if (!registry.is_initialised)
    {
        return 0;
    }
    int count = registry.light_components.count;
    for (int i = 0; out_ids && i < count && i < capacity; i++)
    {
        out_ids[i] = registry.light_components.dense_entities[i];
    }
    return count;
}

// ============================================================================
// Component Accessors - Projectile Component
// ============================================================================

// Attach a ProjectileComponent to an EntityId. Returns false if invalid or already attached.
// No lifecycle hook: projectile identity for collision rules stays the ENTITY_ROLE_PROJECTILE role.
bool EntityRegistry_AttachProjectile(EntityId entity_id, const ProjectileComponent *projectile)
{
    return registry.is_initialised && ProjectileComponent_IsValid(projectile) &&
           EntityRegistry_IsIdActive(entity_id) &&
           ComponentStore_Attach(&registry.projectile_components, entity_id, projectile);
}

// Retrieve the ProjectileComponent attached to an EntityId, or NULL if not attached.
ProjectileComponent *EntityRegistry_GetProjectile(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }

    return (ProjectileComponent *)ComponentStore_Get(&registry.projectile_components, entity_id);
}

// Remove a ProjectileComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveProjectile(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }

    return ComponentStore_Remove(&registry.projectile_components, entity_id);
}

// ============================================================================
// Component Accessors - Launcher Component
// ============================================================================

// Attach a LauncherComponent to an EntityId. Returns false if invalid or already attached.
// No lifecycle hook: a launcher is plain data and sets no capability flag.
bool EntityRegistry_AttachLauncher(EntityId entity_id, const LauncherComponent *launcher)
{
    return registry.is_initialised && LauncherComponent_IsValid(launcher) &&
           EntityRegistry_IsIdActive(entity_id) &&
           ComponentStore_Attach(&registry.launcher_components, entity_id, launcher);
}

// Retrieve the LauncherComponent attached to an EntityId, or NULL if not attached.
LauncherComponent *EntityRegistry_GetLauncher(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }

    return (LauncherComponent *)ComponentStore_Get(&registry.launcher_components, entity_id);
}

// Remove a LauncherComponent from an EntityId. Returns false if none was attached.
bool EntityRegistry_RemoveLauncher(EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return false;
    }

    return ComponentStore_Remove(&registry.launcher_components, entity_id);
}