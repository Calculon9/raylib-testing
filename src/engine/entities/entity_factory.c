#include "entities/entity_factory.h"
#include "entities/entity_registry.h"
#include "entities/gear.h"
#include "entities/portal.h"
#include "entities/rotor.h"
#include "entities/standard.h"
#include "world/world.h"
#include "world/world3d.h" // EntityFactory_SpawnBody3d: World3d_AddBodyWithId
#include <math.h>          // fminf / fmaxf (the footprint's bounds)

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

// The 3D body params of a made entity standing on the floor at `ground_point`: the footprint (its local outline, at
// most BODY3D_MAX_HULL_POINTS corners, taken evenly round a longer one) as a hull, box or sphere, its extrusion height
// (else the footprint's smaller extent), its rotation as a turn about z, and its mass, materials and colours. False
// when the footprint is unusable.
bool EntityFactory_Body3dParamsOf(const Newtonoid2d *entity, int shape3d, Vector2d ground_point, Body3dParams *out)
{
    const LArray *outline = &entity->surface.surface_vectors;
    const int count = outline->count;
    if (count < 3)
    {
        return false;
    }
    // The footprint and its bounds.
    Body3dParams params = {0};
    int corners = (count > BODY3D_MAX_HULL_POINTS) ? BODY3D_MAX_HULL_POINTS : count;
    Vector2d low = {INFINITY, INFINITY};
    Vector2d high = {-INFINITY, -INFINITY};
    for (int i = 0; i < corners; i++)
    {
        // Every (count / corners)-th vertex, so a 32-sided circle becomes an even 16-sided one.
        const Vector2d p = *(const Vector2d *)LArray_Get((LArray *)outline, (int)(((long)i * count) / corners));
        params.hull_points[i] = p;
        low = (Vector2d){fminf(low.x, p.x), fminf(low.y, p.y)};
        high = (Vector2d){fmaxf(high.x, p.x), fmaxf(high.y, p.y)};
    }
    params.hull_count = corners;
    const Vector2d extent = VectorDiff_2d(high, low);
    const float smaller = fminf(extent.x, extent.y);
    const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(entity->id);
    const float height = (extrusion && extrusion->height > 0.0f) ? extrusion->height : smaller;

    params.shape = (Body3dShape)shape3d;
    switch (params.shape)
    {
    case BODY3D_SHAPE_SPHERE:
        params.half_extents = (Vector3d){smaller * 0.5f, 0.0f, 0.0f};
        break;
    case BODY3D_SHAPE_BOX:
        params.half_extents = (Vector3d){extent.x * 0.5f, extent.y * 0.5f, height * 0.5f};
        break;
    default:
        params.shape = BODY3D_SHAPE_HULL;
        params.half_extents = (Vector3d){0.0f, 0.0f, height * 0.5f};
        break;
    }
    const float half_height = (params.shape == BODY3D_SHAPE_SPHERE) ? params.half_extents.x : height * 0.5f;
    // Standing on the floor, a hair above it so it starts free.
    params.position = (Vector3d){ground_point.x, ground_point.y, half_height + 0.01f};
    params.orientation = Quaternion_FromAxisAngle((Vector3d){0.0f, 0.0f, 1.0f}, entity->rotation);
    params.mass = (entity->constraints & ENTITY_CONSTRAINT_STATIC) ? 0.0f : entity->mass;
    params.restitution = entity->restitution;
    params.friction = entity->friction;
    params.sensor = (entity->capabilities & ENTITY_CAPABILITY_SENSOR) != 0;
    params.fill_colour = entity->fill_colour;
    params.line_colour = entity->line_colour;
    params.emissive = entity->emissive;
    *out = params;
    return true;
}

EntityId EntityFactory_SpawnBody3d(World2d *world, const EntityCreateParams *params, Vector2d ground_point)
{
    if (!world || world->kind != WORLD_KIND_3D || !params)
    {
        return INVALID_ENTITY_ID;
    }
    // The entity as the 2D factory makes it: its id with every component attached, and its outline.
    Newtonoid2d *entity = EntityFactory_Create(params);
    if (!entity)
    {
        return INVALID_ENTITY_ID;
    }
    EntityId id = entity->id;
    Body3dParams body_params;
    Body3d body;
    bool made = EntityFactory_Body3dParamsOf(entity, params->has_shape3d ? params->shape3d : BODY3D_SHAPE_HULL, ground_point,
                                     &body_params) &&
                Body3d_Make(&body_params, &body) && World3d_AddBodyWithId(world, &body, id) != INVALID_ENTITY_ID;
    // The 2D entity itself is not kept: only its id (with its components) lives on, as the body's.
    FreeAllocatedEntity(entity);
    if (!made)
    {
        EntityRegistry_ReleaseId(id);
        return INVALID_ENTITY_ID;
    }
    return id;
}
