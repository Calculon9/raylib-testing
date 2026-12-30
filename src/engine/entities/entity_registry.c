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

 One store exists per EntityComponentType, held in registry.stores[type]. What differs between types
 (element size, capacity, validity check, lifecycle hooks, exclusions) lives in one row of
 k_component_types, so adding a component type means an enum value and one row here.
 **********************************************************************************************/

#include "entities/entity_registry.h"
#include "common/common.h"
#include "world/world.h"
#include "world/world2d.h"
#include "world/universe.h"
#include "world/world3d.h" // The body side of component lifecycles (a portal on a 3D body)

// Stored record for an entity slot: world location tracking only.
// Component storage is separated into dedicated type-specific SlotMaps.
typedef struct EntitySlotRecord
{
    EntityId world_id;          // Owning world entity ID, or INVALID_ENTITY_ID if none.
    int array_index;            // -1 for world root, >= 0 for index in world->bodies (or in world3d->bodies).
    bool has_location;          // Flag indicating whether location data is currently bound.
    bool is_body3d;             // The location is a 3D body (world3d->bodies), not a Body2d in world->bodies.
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
    ComponentStore stores[ENTITY_COMPONENT_MAX + 1]; // Indexed by EntityComponentType; slot 0 (NONE) stays empty.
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

// ============================================================================
// Component Type Table
// ============================================================================

// Lifecycle flags for a component type (ComponentTypeInfo.lifecycle).
enum
{
    LIFECYCLE_ENTITY = 1 << 0,          // Sync a placed Body2d's flags through EntityLifecycle_Apply*Component.
    LIFECYCLE_BODY3D = 1 << 1,          // When there is no Body2d, sync a located 3D body (World3d_Apply*Component).
    LIFECYCLE_DETACH_IF_PRESENT = 1 << 2 // Detach (hook and removal) only when the component is attached; without this
                                         // flag the detach hook runs even if the component is absent.
};

// The bit of a component type in ComponentTypeInfo.excluded_by.
#define EXCLUDED_BY(type) (1u << (type))
// What differs between component types. Everything else (storing, finding, the active-id check) is generic.
typedef struct ComponentTypeInfo
{
    size_t elem_bytes;                       // sizeof the component struct.
    int initial_capacity;                    // Initial dense and sparse capacity of its store.
    bool (*is_valid)(const void *component); // Rejects invalid data on attach; NULL accepts any non-NULL data.
    unsigned excluded_by;                    // Attach is refused while the id has any type in this mask (EXCLUDED_BY(type) | ...; 0: none).
    unsigned lifecycle;                      // LIFECYCLE_* flags: how attach and detach sync the owning object.
    void (*before_remove)(EntityId id);      // Optional clean-up run after the detach hook and before the removal.
} ComponentTypeInfo;

// The validity functions take a typed pointer; these adapters give each the void * signature the table stores.
// (Calling a function through an incompatible pointer type would be undefined behaviour, so no cast is used.)
#define DEFINE_VALIDITY_ADAPTER(Type) \
    static bool Type##_IsValidErased(const void *component) { return Type##_IsValid((const Type *)component); }
DEFINE_VALIDITY_ADAPTER(PortalComponent)
DEFINE_VALIDITY_ADAPTER(Substance)
DEFINE_VALIDITY_ADAPTER(LabelComponent)
DEFINE_VALIDITY_ADAPTER(HealthComponent)
DEFINE_VALIDITY_ADAPTER(SpriteComponent)
DEFINE_VALIDITY_ADAPTER(DamageComponent)
DEFINE_VALIDITY_ADAPTER(ProjectileComponent)
DEFINE_VALIDITY_ADAPTER(LauncherComponent)
DEFINE_VALIDITY_ADAPTER(ExtrusionComponent)
DEFINE_VALIDITY_ADAPTER(LightComponent)
DEFINE_VALIDITY_ADAPTER(TexturesComponent)
DEFINE_VALIDITY_ADAPTER(AmbienceComponent)
DEFINE_VALIDITY_ADAPTER(SunComponent)
DEFINE_VALIDITY_ADAPTER(MeshComponent)
DEFINE_VALIDITY_ADAPTER(MatterComponent)
DEFINE_VALIDITY_ADAPTER(MotorComponent)
DEFINE_VALIDITY_ADAPTER(FluidComponent)

// Before a portal is removed, clear the other endpoint's destination if it points back at this one.
static void Portal_ClearPartner(EntityId entity_id)
{
    PortalComponent *portal = EntityRegistry_GetPortal(entity_id);
    if (portal && portal->portal_destination_id != INVALID_ENTITY_ID)
    {
        PortalComponent *target = EntityRegistry_GetPortal(portal->portal_destination_id);
        if (target && target->portal_destination_id == entity_id)
        {
            target->portal_destination_id = INVALID_ENTITY_ID;
        }
    }
}

// One row per component type, indexed by EntityComponentType (a designated initialiser per row, so row order is free).
// None of these components owns memory (a matter component's grid is released by its caller or the grid store's
// collection), so removal needs no free hook: the store just zeroes the slot.
// - Rotor, Gear: sync a placed entity only (position lock). Their spin comes from a Motor, which is plain data.
// - Portal: also syncs a located 3D body, and clears its partner's destination on removal.
// - Health: syncs entity or 3D body (DAMAGEABLE); removal does nothing unless a health component is attached.
// - Mesh and Matter exclude each other: a matter body's look is its cells.
// - The rest are plain data: no hook.
static const ComponentTypeInfo k_component_types[ENTITY_COMPONENT_MAX + 1] = {
    [ENTITY_COMPONENT_PORTAL] = {sizeof(PortalComponent), 8, PortalComponent_IsValidErased, ENTITY_COMPONENT_NONE,
                                 LIFECYCLE_ENTITY | LIFECYCLE_BODY3D, Portal_ClearPartner},
    [ENTITY_COMPONENT_ROTOR] = {sizeof(RotorComponent), 8, NULL, ENTITY_COMPONENT_NONE, LIFECYCLE_ENTITY, NULL},
    [ENTITY_COMPONENT_GEAR] = {sizeof(GearComponent), 8, NULL, ENTITY_COMPONENT_NONE, LIFECYCLE_ENTITY, NULL},
    [ENTITY_COMPONENT_HEALTH] = {sizeof(HealthComponent), 8, HealthComponent_IsValidErased, ENTITY_COMPONENT_NONE,
                                 LIFECYCLE_ENTITY | LIFECYCLE_BODY3D | LIFECYCLE_DETACH_IF_PRESENT, NULL},
    [ENTITY_COMPONENT_WORLD] = {sizeof(WorldComponent), 8, NULL, ENTITY_COMPONENT_NONE, 0, NULL},
    [ENTITY_COMPONENT_SPRITE] = {sizeof(SpriteComponent), 8, SpriteComponent_IsValidErased, ENTITY_COMPONENT_NONE, 0, NULL},
    [ENTITY_COMPONENT_DAMAGE] = {sizeof(DamageComponent), 8, DamageComponent_IsValidErased, ENTITY_COMPONENT_NONE, 0, NULL},
    [ENTITY_COMPONENT_PROJECTILE] = {sizeof(ProjectileComponent), 8, ProjectileComponent_IsValidErased,
                                     ENTITY_COMPONENT_NONE, 0, NULL},
    [ENTITY_COMPONENT_LAUNCHER] = {sizeof(LauncherComponent), 8, LauncherComponent_IsValidErased, ENTITY_COMPONENT_NONE,
                                   0, NULL},
    [ENTITY_COMPONENT_EXTRUSION] = {sizeof(ExtrusionComponent), 8, ExtrusionComponent_IsValidErased,
                                    ENTITY_COMPONENT_NONE, 0, NULL},
    [ENTITY_COMPONENT_LIGHT] = {sizeof(LightComponent), 8, LightComponent_IsValidErased, ENTITY_COMPONENT_NONE, 0, NULL},
    [ENTITY_COMPONENT_TEXTURES] = {sizeof(TexturesComponent), 8, TexturesComponent_IsValidErased, ENTITY_COMPONENT_NONE,
                                   0, NULL},
    [ENTITY_COMPONENT_AMBIENCE] = {sizeof(AmbienceComponent), 4, AmbienceComponent_IsValidErased, ENTITY_COMPONENT_NONE,
                                   0, NULL},
    [ENTITY_COMPONENT_SUN] = {sizeof(SunComponent), 4, SunComponent_IsValidErased, ENTITY_COMPONENT_NONE, 0, NULL},
    [ENTITY_COMPONENT_MESH] = {sizeof(MeshComponent), 4, MeshComponent_IsValidErased, EXCLUDED_BY(ENTITY_COMPONENT_MATTER), 0, NULL},
    [ENTITY_COMPONENT_MATTER] = {sizeof(MatterComponent), 4, MatterComponent_IsValidErased,
                                 EXCLUDED_BY(ENTITY_COMPONENT_MESH) | EXCLUDED_BY(ENTITY_COMPONENT_SUBSTANCE), 0, NULL},
    [ENTITY_COMPONENT_MOTOR] = {sizeof(MotorComponent), 8, MotorComponent_IsValidErased, ENTITY_COMPONENT_NONE, 0, NULL},
    [ENTITY_COMPONENT_FLUID] = {sizeof(FluidComponent), 4, FluidComponent_IsValidErased, ENTITY_COMPONENT_NONE, 0, NULL},
    [ENTITY_COMPONENT_LABEL] = {sizeof(LabelComponent), 4, LabelComponent_IsValidErased, ENTITY_COMPONENT_NONE, 0, NULL},
    [ENTITY_COMPONENT_SUBSTANCE] = {sizeof(Substance), 4, Substance_IsValidErased, EXCLUDED_BY(ENTITY_COMPONENT_MATTER), 0, NULL},
};

// Return whether a type is one of the real component types (not NONE and not out of range).
static bool ComponentType_IsValid(EntityComponentType type)
{
    return (int)type >= 1 && (int)type <= ENTITY_COMPONENT_MAX;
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

    // Allocate compact component stores, one per table row; storage grows with attached component count.
    bool component_stores_ready = true;
    for (int type = 1; component_stores_ready && type <= ENTITY_COMPONENT_MAX; type++)
    {
        const ComponentTypeInfo *info = &k_component_types[type];
        component_stores_ready = ComponentStore_Init(&registry.stores[type], info->elem_bytes, info->initial_capacity);
    }

    if (!component_stores_ready)
    {
        LOG_ERROR("Entity registry component-store initialization failed.\n");
        for (int type = 1; type <= ENTITY_COMPONENT_MAX; type++)
        {
            ComponentStore_Clear(&registry.stores[type]);
        }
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
    for (int type = 1; type <= ENTITY_COMPONENT_MAX; type++)
    {
        ComponentStore_Clear(&registry.stores[type]);
    }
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

// Resolve an active ID to its current Body2d storage pointer.
Body2d *EntityRegistry_GetEntity(EntityId entity_id)
{
    EntityId world_id = INVALID_ENTITY_ID;
    int array_index = -1;
    if (!EntityRegistry_GetLocation(entity_id, &world_id, &array_index) ||
        EntityRegistry_GetBody3dLocation(entity_id, NULL, NULL))
    {
        return NULL; // Unplaced, or a 3D body (world3d.h: World3d_GetBody), which is not a Body2d
    }

    World *world = Universe_GetWorldById(&G_Universe, world_id);
    if (!world)
    {
        return NULL;
    }

    // An array index of -1 designates the root world bounding body.
    if (array_index < 0)
    {
        return &world->grid_space.object;
    }

    // Only a 2D world holds Body2d entities (a 3D world's bodies were ruled out above).
    World2d *world_2d = World_As2d(world);
    return world_2d ? (Body2d *)LArray_Get(&world_2d->bodies, array_index) : NULL;
}

// ============================================================================
// Entity Description
// ============================================================================

// Capture the current component state of an entity into a description struct.
EntityDescription EntityRegistry_Describe(const Body2d *object)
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
// Generic Component Code (every typed accessor and dispatcher goes through these three)
// ============================================================================

// Retrieve the component of a (valid) type attached to an id, or NULL. This is the hot per-frame lookup: the store is a
// direct array index, followed by the same active-id check and sparse lookup as ever.
static inline void *Component_Get(EntityComponentType type, EntityId entity_id)
{
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id))
    {
        return NULL;
    }
    return ComponentStore_Get(&registry.stores[type], entity_id);
}

// Whether the id already has a component of any type in the type's exclusion mask (ComponentTypeInfo.excluded_by).
static bool ExcludedByAttached(const ComponentTypeInfo *info, EntityId entity_id)
{
    for (int other = 1; other <= ENTITY_COMPONENT_MAX; other++)
    {
        if ((info->excluded_by & EXCLUDED_BY(other)) && ComponentStore_Get(&registry.stores[other], entity_id))
        {
            return true;
        }
    }
    return false;
}

// Attach a copy of component data of a (valid) type to an active id: validity check, exclusion check, store, then the
// type's lifecycle sync. Returns false if any step refuses (including a duplicate).
static bool Component_Attach(EntityComponentType type, EntityId entity_id, const void *component)
{
    const ComponentTypeInfo *info = &k_component_types[type];
    if (!registry.is_initialised || !component || (info->is_valid && !info->is_valid(component)) ||
        !EntityRegistry_IsIdActive(entity_id) ||
        ExcludedByAttached(info, entity_id) ||
        !ComponentStore_Attach(&registry.stores[type], entity_id, component))
    {
        return false;
    }

    // Synchronise physical state: a placed entity first; otherwise a located 3D body (an unplaced id gets its flags
    // when it is added).
    if (info->lifecycle & LIFECYCLE_ENTITY)
    {
        Body2d *entity = EntityRegistry_GetEntity(entity_id);
        if (entity)
        {
            EntityLifecycle_ApplyAttachedComponent(entity, type, component);
        }
        else if (info->lifecycle & LIFECYCLE_BODY3D)
        {
            World3d_ApplyAttachedComponent(World3d_GetBody(entity_id, NULL), type, component);
        }
    }
    return true;
}

// Remove the component of a (valid) type from an active id: the detach lifecycle sync, the type's clean-up, then the
// store removal. Returns false if the id is inactive or (for the removal itself) nothing was attached.
static bool Component_Remove(EntityComponentType type, EntityId entity_id)
{
    const ComponentTypeInfo *info = &k_component_types[type];
    if (!registry.is_initialised || !EntityRegistry_IsIdActive(entity_id) ||
        ((info->lifecycle & LIFECYCLE_DETACH_IF_PRESENT) && !ComponentStore_Get(&registry.stores[type], entity_id)))
    {
        return false;
    }

    if (info->lifecycle & LIFECYCLE_ENTITY)
    {
        Body2d *entity = EntityRegistry_GetEntity(entity_id);
        if (entity)
        {
            EntityLifecycle_ApplyDetachedComponent(entity, type);
        }
        else if (info->lifecycle & LIFECYCLE_BODY3D)
        {
            World3d_ApplyDetachedComponent(World3d_GetBody(entity_id, NULL), type);
        }
    }
    if (info->before_remove)
    {
        info->before_remove(entity_id);
    }
    return ComponentStore_Remove(&registry.stores[type], entity_id);
}

// Defines the three typed wrappers declared by ENTITY_REGISTRY_DECLARE_ACCESSORS (entity_registry.h) as one-line
// forwards to the generic code above. The macro pastes the component name into the three function names; the type
// enum is passed as a constant, so the compiler can fold the table lookups for each wrapper.
#define DEFINE_COMPONENT_ACCESSORS(Name, Type, TYPE_ENUM)                                                     \
    bool EntityRegistry_Attach##Name(EntityId entity_id, const Type *component)                               \
    {                                                                                                         \
        return Component_Attach(TYPE_ENUM, entity_id, component);                                             \
    }                                                                                                         \
    Type *EntityRegistry_Get##Name(EntityId entity_id) { return (Type *)Component_Get(TYPE_ENUM, entity_id); } \
    bool EntityRegistry_Remove##Name(EntityId entity_id) { return Component_Remove(TYPE_ENUM, entity_id); }

DEFINE_COMPONENT_ACCESSORS(Rotor, RotorComponent, ENTITY_COMPONENT_ROTOR)
DEFINE_COMPONENT_ACCESSORS(Gear, GearComponent, ENTITY_COMPONENT_GEAR)
DEFINE_COMPONENT_ACCESSORS(Portal, PortalComponent, ENTITY_COMPONENT_PORTAL)
DEFINE_COMPONENT_ACCESSORS(World, WorldComponent, ENTITY_COMPONENT_WORLD)
DEFINE_COMPONENT_ACCESSORS(Health, HealthComponent, ENTITY_COMPONENT_HEALTH)
DEFINE_COMPONENT_ACCESSORS(Sprite, SpriteComponent, ENTITY_COMPONENT_SPRITE)
DEFINE_COMPONENT_ACCESSORS(Extrusion, ExtrusionComponent, ENTITY_COMPONENT_EXTRUSION)
DEFINE_COMPONENT_ACCESSORS(Light, LightComponent, ENTITY_COMPONENT_LIGHT)
DEFINE_COMPONENT_ACCESSORS(Textures, TexturesComponent, ENTITY_COMPONENT_TEXTURES)
DEFINE_COMPONENT_ACCESSORS(Ambience, AmbienceComponent, ENTITY_COMPONENT_AMBIENCE)
DEFINE_COMPONENT_ACCESSORS(Sun, SunComponent, ENTITY_COMPONENT_SUN)
DEFINE_COMPONENT_ACCESSORS(Mesh, MeshComponent, ENTITY_COMPONENT_MESH)
DEFINE_COMPONENT_ACCESSORS(Matter, MatterComponent, ENTITY_COMPONENT_MATTER)
DEFINE_COMPONENT_ACCESSORS(Motor, MotorComponent, ENTITY_COMPONENT_MOTOR)
DEFINE_COMPONENT_ACCESSORS(Fluid, FluidComponent, ENTITY_COMPONENT_FLUID)
DEFINE_COMPONENT_ACCESSORS(Label, LabelComponent, ENTITY_COMPONENT_LABEL)
DEFINE_COMPONENT_ACCESSORS(Substance, Substance, ENTITY_COMPONENT_SUBSTANCE)
DEFINE_COMPONENT_ACCESSORS(Damage, DamageComponent, ENTITY_COMPONENT_DAMAGE)
DEFINE_COMPONENT_ACCESSORS(Projectile, ProjectileComponent, ENTITY_COMPONENT_PROJECTILE)
DEFINE_COMPONENT_ACCESSORS(Launcher, LauncherComponent, ENTITY_COMPONENT_LAUNCHER)

// ============================================================================
// Generic Component Dispatchers
// ============================================================================

EntityComponentTarget EntityRegistry_TargetOf(EntityId entity_id)
{
    if (EntityRegistry_HasComponent(entity_id, ENTITY_COMPONENT_WORLD))
    {
        return COMPONENT_TARGET_WORLD;
    }
    // A located 3D body, or a placed 2D body. An id not placed yet (the factory and the scene loader attach before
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
    if (!component_data || !ComponentType_IsValid(type))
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

    return Component_Attach(type, entity_id, component_data);
}

// Retrieve a pointer to the component data attached to an EntityId, or NULL if not attached.
void *EntityRegistry_GetComponent(EntityId entity_id, EntityComponentType type)
{
    return ComponentType_IsValid(type) ? Component_Get(type, entity_id) : NULL;
}

// Remove the component of the specified EntityComponentType from an EntityId.
bool EntityRegistry_RemoveComponent(EntityId entity_id, EntityComponentType type)
{
    return ComponentType_IsValid(type) && Component_Remove(type, entity_id);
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
// attached. The position-lock side effect is OPT-IN: it is read from the component's resolved
// policy (lock_position), which the create/parse path defaults to historic behaviour (locked)
// and the attach path may opt out of. Spin is no longer seeded here: a MOTOR component maintains it.

// Portal SENSOR + NO_CONTACT_RESPONSE + role-mask-NONE remain unconditional (a genuine portal
// behaviour dependency); only the portal's position lock is gated on its policy. Every
// dereference of component_data is NULL-guarded because the signature permits NULL (in which
// case no opt-in flag is applied).
void EntityLifecycle_ApplyAttachedComponent(Body2d *entity, EntityComponentType type, const void *component_data)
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
        // Lock only when the resolved rotor policy opts in.
        const RotorComponent *rotor = (const RotorComponent *)component_data;
        if (rotor && rotor->lock_position)
        {
            entity->constraints |= ENTITY_CONSTRAINT_PINNED;
        }
        break;
    }

    case ENTITY_COMPONENT_GEAR:
    {
        // Lock only when the resolved gear policy opts in.
        const GearComponent *gear = (const GearComponent *)component_data;
        if (gear && gear->lock_position)
        {
            entity->constraints |= ENTITY_CONSTRAINT_PINNED;
        }
        break;
    }

    case ENTITY_COMPONENT_HEALTH:
        entity->capabilities |= ENTITY_CAPABILITY_DAMAGEABLE;
        break;

    case ENTITY_COMPONENT_NONE:
    default:
        break;
    }
}

// Return whether any OTHER still-attached structural component (portal/rotor/gear),
// excluding the one being detached, has opted into the position lock. The detaching
// component is still in its store when the detach hook runs (the hook precedes
// ComponentStore_Remove in Component_Remove), so it MUST be excluded via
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
void EntityLifecycle_ApplyDetachedComponent(Body2d *entity, EntityComponentType type)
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

    case ENTITY_COMPONENT_NONE:
    default:
        break;
    }
}

// Attach a component to an entity that has an id but is not yet stored in a world, then apply its
// lifecycle hook to the supplied struct (the registry cannot resolve a pending entity itself).
bool EntityRegistry_AttachToPendingEntity(Body2d *entity, EntityComponentType type, const void *component_data)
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
bool EntityRegistry_AssignIdWithDefaultHealth(Body2d *entity)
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
// Bulk Queries Over a Store
// ============================================================================

// Mark every matter component's grid as held, for the grid store's collection (MatterGrid_BeginCollect / EndCollect).
// Walks the component store itself, so a component whose body has no place yet (a scene being loaded) still counts.
void EntityRegistry_MarkMatterGrids(void)
{
    if (!registry.is_initialised)
    {
        return;
    }
    const ComponentStore *store = &registry.stores[ENTITY_COMPONENT_MATTER];
    const MatterComponent *matter = (const MatterComponent *)store->dense_items;
    for (int i = 0; i < store->count; i++)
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
    const ComponentStore *store = &registry.stores[ENTITY_COMPONENT_LIGHT];
    int count = store->count;
    for (int i = 0; out_ids && i < count && i < capacity; i++)
    {
        out_ids[i] = store->dense_entities[i];
    }
    return count;
}
