#include "entities/entity_factory.h"
#include "entities/entity_registry.h"
#include "entities/gear.h"
#include "entities/portal.h"
#include "entities/rotor.h"
#include "entities/standard.h"
#include "world/world2d.h"
#include "physics/body3d.h" // Body3dParams (EntityFactory_Body3dParamsOf)
#include "entities/extrusion.h" // Extrusion_BuildRings (a taper's or dome's convex piece)
#include "math/geometry.h"      // Polygon_AreaCentroid
#include <math.h>          // fminf / fmaxf (the footprint's bounds)

// Helper to clean up an allocated entity's surface vectors and struct allocation.
static void FreeAllocatedEntity(Body2d *entity)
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

    Deallocate((void **)&entity, sizeof(Body2d));
}

// Construct the physics body, allocate an ID, and attach each configured component.
Body2d *EntityFactory_Create(const EntityCreateParams *params)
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
    Body2d *entity = NULL;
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
        Body2dParams gear_physics = params->physics;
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
        entity->line_width = Body2d_ClampLineWidth(params->physics.line_width);
    }
    // ... and how brightly it glows (absent keeps it lit as usual).
    if (params->physics.has_emissive)
    {
        entity->emissive = Body2d_ClampEmissive(params->physics.emissive);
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

    if (component_attached && (params->component_flags & CREATION_COMPONENT_MOTOR))
    {
        // A motor is plain data (no lifecycle hook): MotorSystem_Update reads it each physics step.
        MotorComponent motor = {0};
        component_attached = MotorComponent_Initialise(&motor, &params->motor_params) &&
                             EntityRegistry_AttachMotor(id, &motor);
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

    Body2d *entity = EntityFactory_Create(params);
    if (!entity)
    {
        return INVALID_ENTITY_ID;
    }

    EntityId id = entity->id;

    // World2d_AddBody copies the entity into world->bodies and binds location in EntityRegistry.
    EntityId registered_id = World2d_AddBody(world, entity, parent_id);
    if (registered_id == INVALID_ENTITY_ID)
    {
        // Registration failed: release the ID and clean up heap entity.
        EntityRegistry_ReleaseId(id);
        FreeAllocatedEntity(entity);
        return INVALID_ENTITY_ID;
    }

    // The world's objects array now owns the surface vector items; free the temporary struct.
    Deallocate((void **)&entity, sizeof(Body2d));
    return id;
}

// A convex piece of the solid a TAPER or DOME extrusion draws over `footprint` (`count` corners, local): the corners of
// its rings (each the footprint scaled about its area centroid and lifted), from -height/2 to +height/2 so the piece's
// middle is the solid's. A convex piece holds at most BODY3D_MAX_CONVEX_POINTS corners, so the footprint and the rings
// are thinned evenly to fit, keeping the bottom ring, the topmost one and a closing point (a ring of scale 0, one corner):
// a taper keeps its whole footprint, a dome a few rings of fewer corners. False (nothing written) when the rings or the
// solid cannot be made; the caller then gives the body the plain prism.
static bool ProfileConvexPiece(const ExtrusionComponent *extrusion, const Vector2d *footprint, int count, float height,
                               Body3dPiece *out_piece)
{
    ExtrusionRing rings[EXTRUSION_MAX_RINGS];
    const int ring_count = Extrusion_BuildRings(extrusion, rings, EXTRUSION_MAX_RINGS);
    if (ring_count < 2 || count < 3)
    {
        return false;
    }
    // A last ring of scale 0 is one point (the apex); the others are full rings.
    const bool apex = rings[ring_count - 1].scale <= 0.0f;
    const int full_rings = apex ? ring_count - 1 : ring_count;
    const int budget = BODY3D_MAX_CONVEX_POINTS - (apex ? 1 : 0);
    // Corners per ring: enough room for up to three rings (a curve needs a few), never more than the footprint has.
    const int wanted_rings = (full_rings < 3) ? full_rings : 3;
    int corners = budget / wanted_rings;
    corners = (corners > count) ? count : corners;
    const int used_rings = (budget / corners < full_rings) ? budget / corners : full_rings;
    if (corners < 3 || used_rings < 1)
    {
        return false;
    }
    const Vector2d centre = Polygon_AreaCentroid(footprint, count);
    Vector3d points[BODY3D_MAX_CONVEX_POINTS];
    int point_count = 0;
    for (int r = 0; r < used_rings; r++)
    {
        // Rings evenly from the bottom (0) to the topmost full one (full_rings - 1).
        const int ring = (used_rings > 1) ? (r * (full_rings - 1)) / (used_rings - 1) : 0;
        for (int i = 0; i < corners; i++)
        {
            const Vector2d p = footprint[(i * count) / corners];
            points[point_count++] = (Vector3d){centre.x + ((p.x - centre.x) * rings[ring].scale),
                                               centre.y + ((p.y - centre.y) * rings[ring].scale),
                                               rings[ring].height - (height * 0.5f)};
        }
    }
    if (apex)
    {
        points[point_count++] = (Vector3d){centre.x, centre.y, rings[ring_count - 1].height - (height * 0.5f)};
    }
    const Body3dConvexId solid = Body3dConvex_FromPoints(points, point_count);
    if (solid == BODY3D_NO_CONVEX)
    {
        return false;
    }
    // At the origin in the body's axes; making the body centres it on its own centre of mass.
    *out_piece = (Body3dPiece){.shape = BODY3D_SHAPE_CONVEX, .convex = solid, .orientation = IDENTITY_QUATERNION};
    return true;
}

// The 3D body params of an entity standing on the floor at `ground_point`. The shape follows the entity's own 3D look
// (its extrusion), so the body is the solid the 2.5D view already draws: a SPHERE profile gives a ball as wide as the
// footprint's smaller extent; a TAPER or DOME one convex piece of its rings (ProfileConvexPiece: a cone, a pyramid, a
// dome); a BOX profile (or none) the footprint (its local outline, at most BODY3D_MAX_HULL_POINTS corners, taken evenly
// round a longer one) as a hull at its extrusion height (else the footprint's smaller extent). Make the body with
// Body3d_MakeInPlace, so a solid whose centre of mass is below its middle (a cone) still stands on the floor. Its rotation is a turn about z, its motion carries over in the floor plane (as a move
// between 2D worlds keeps it), and its mass, materials and colours are kept. False when the footprint is unusable.
bool EntityFactory_Body3dParamsOf(const Body2d *entity, Vector2d ground_point, Body3dParams *out)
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

    if (extrusion && extrusion->profile == EXTRUSION_PROFILE_SPHERE)
    {
        params.shape = BODY3D_SHAPE_SPHERE;
        params.half_extents = (Vector3d){smaller * 0.5f, 0.0f, 0.0f};
    }
    else if (extrusion && extrusion->profile != EXTRUSION_PROFILE_BOX &&
             ProfileConvexPiece(extrusion, params.hull_points, corners, height, &params.pieces[0]))
    {
        // A taper or a dome: one convex piece of its rings, so the body is the cone, pyramid or dome it looks like. The
        // single-shape fields are unused with pieces, but `shape` must not read as SPHERE (0), which would stand it at
        // the wrong height below.
        params.piece_count = 1;
        params.shape = BODY3D_SHAPE_CONVEX;
    }
    else
    {
        // A square footprint gives the same solid as a box, so a hull serves every prism.
        params.shape = BODY3D_SHAPE_HULL;
        params.half_extents = (Vector3d){0.0f, 0.0f, height * 0.5f};
    }
    const float half_height = (params.shape == BODY3D_SHAPE_SPHERE) ? params.half_extents.x : height * 0.5f;
    // Standing on the floor, a hair above it so it starts free.
    params.position = (Vector3d){ground_point.x, ground_point.y, half_height + 0.01f};
    params.orientation = Quaternion_FromAxisAngle((Vector3d){0.0f, 0.0f, 1.0f}, entity->rotation);
    params.linear_velocity = (Vector3d){entity->velocity.x, entity->velocity.y, 0.0f};
    params.angular_velocity = (Vector3d){0.0f, 0.0f, entity->angular_velocity};
    // Its mass is kept: a STATIC (or PINNED) entity becomes a body held still by the same flag (Body3d_ApplyFlags).
    params.mass = entity->mass;
    params.restitution = entity->restitution;
    params.friction = entity->friction;
    // Its flags as they are (the same five sets), less the 2D engine's transient sleep and landing state.
    params.has_flags = true;
    params.flags = (Body3dFlags){
        .roles = entity->roles,
        .collision_role_mask = entity->collision_role_mask,
        .capabilities = entity->capabilities,
        .constraints = entity->constraints,
        .status_flags = entity->status_flags &
                        ~(uint32_t)(ENTITY_STATUS_FLAG_SLEEPING | ENTITY_STATUS_FLAG_WOKEN | ENTITY_STATUS_FLAG_LANDED)};
    params.fill_colour = entity->fill_colour;
    params.line_colour = entity->line_colour;
    params.emissive = entity->emissive;
    params.has_gravity_scale = true;
    params.gravity_scale = entity->gravity_scale;
    params.has_line_width = true;
    params.line_width = entity->line_width;
    *out = params;
    return true;
}

// Corners of a circle drawn as a polygon when a ball becomes a 2D body (the size of a round prefab's outline).
#define BODY3D_TO_ENTITY_CIRCLE_POINTS 32

Body2d *EntityFactory_EntityOfBody3d(const Body3d *body, Vector2d anchor, ExtrusionComponentParams *out_extrusion)
{
    if (!body || !out_extrusion)
    {
        return NULL;
    }
    // The footprint, centred on the body. An upright body (its own z axis still pointing up) keeps its own footprint
    // and its turn about z becomes the entity's rotation; a tipped one is flattened to its outline seen from above,
    // unturned. Its height is what the extrusion is given.
    Vector2d points[BODY3D_MAX_OUTLINE_POINTS > BODY3D_TO_ENTITY_CIRCLE_POINTS ? BODY3D_MAX_OUTLINE_POINTS
                                                                               : BODY3D_TO_ENTITY_CIRCLE_POINTS];
    int count = 0;
    float rotation = 0.0f;
    float height = 0.0f;
    // A lone piece at the centre keeps its own shape (as before pieces); a group of pieces, or one moved off the centre
    // or turned in the body, is flattened to the outline of them all seen from above.
    const Body3dPiece *lone = &body->pieces[0];
    const bool single = body->piece_count == 1 && VectorMagnitude_3d(lone->offset) < 1e-5f &&
                        fabsf(fabsf(lone->orientation.w) - 1.0f) < 1e-6f;
    const Vector3d up = Quaternion_RotateVector(body->orientation, (Vector3d){0.0f, 0.0f, 1.0f});
    if (single && lone->shape == BODY3D_SHAPE_SPHERE)
    {
        // A ball looks the same any way up: a circle as wide as it.
        const float radius = lone->half_extents.x;
        for (count = 0; count < BODY3D_TO_ENTITY_CIRCLE_POINTS; count++)
        {
            const float angle = (2.0f * PI * (float)count) / (float)BODY3D_TO_ENTITY_CIRCLE_POINTS;
            points[count] = (Vector2d){radius * cosf(angle), radius * sinf(angle)};
        }
        height = 2.0f * radius;
    }
    else if (single && up.z > 0.999f && lone->shape != BODY3D_SHAPE_CONVEX) // A convex piece has no footprint
    {
        count = Body3d_PieceFootprint(lone, points);
        // The turn about z: where the body's own x axis now points in the floor plane.
        const Vector3d x_axis = Quaternion_RotateVector(body->orientation, (Vector3d){1.0f, 0.0f, 0.0f});
        rotation = atan2f(x_axis.y, x_axis.x);
        height = 2.0f * lone->half_extents.z;
    }
    else
    {
        float base = 0.0f;
        float top = 0.0f;
        count = Body3d_OutlineFromAbove(body, points, &base, &top);
        for (int i = 0; i < count; i++)
        {
            points[i] = (Vector2d){points[i].x - body->position.x, points[i].y - body->position.y};
        }
        height = top - base;
    }

    // The outline as an authored polygon (convex, centred on its centroid) and its bounding size.
    Body2dParams physics = {0};
    bool was_concave = false;
    if (count < 3 || !Polygon_BuildHitbox(points, count, &physics.hitbox, &was_concave))
    {
        return NULL;
    }
    Vector2d low = {INFINITY, INFINITY};
    Vector2d high = {-INFINITY, -INFINITY};
    for (int i = 0; i < physics.hitbox.count; i++)
    {
        const Vector2d p = physics.hitbox.vertices[i];
        low = (Vector2d){fminf(low.x, p.x), fminf(low.y, p.y)};
        high = (Vector2d){fmaxf(high.x, p.x), fmaxf(high.y, p.y)};
    }
    physics.width = high.x - low.x;
    physics.height = high.y - low.y;
    physics.anchor_position = anchor;
    physics.velocity = (Vector2d){body->linear_velocity.x, body->linear_velocity.y};
    // A static body (no mass) keeps a nominal mass and becomes a STATIC entity below. A body held still by a component (a
    // locked portal: no inverse mass, its mass kept) is not static: the component holds the entity again (PINNED).
    physics.mass = (body->mass > 0.0f) ? body->mass : 1.0f;
    physics.restitution = body->restitution;
    physics.friction = body->friction;
    Body2d *entity = StandardEntity_Create(&physics);
    if (!entity)
    {
        return NULL;
    }
    entity->id = body->id; // Its id, and so its components, carry over
    entity->rotation = rotation;
    Body2d_SyncRotation(entity);
    entity->angular_velocity = body->angular_velocity.z;
    entity->fill_colour = body->fill_colour;
    entity->line_colour = body->line_colour;
    entity->emissive = Body2d_ClampEmissive(body->emissive);
    entity->gravity_scale = body->gravity_scale;
    entity->line_width = Body2d_ClampLineWidth(body->line_width);
    // Its flags as they are (the same five sets), and a body with no mass is a STATIC entity.
    entity->roles = body->flags.roles;
    entity->collision_role_mask = body->flags.collision_role_mask;
    entity->capabilities = body->flags.capabilities;
    entity->constraints = body->flags.constraints;
    entity->status_flags = body->flags.status_flags;
    if (body->mass <= 0.0f)
    {
        entity->constraints |= ENTITY_CONSTRAINT_STATIC;
    }
    // The solid it was, for its 2.5D look (attached by the caller only when the id has no extrusion of its own).
    *out_extrusion = (ExtrusionComponentParams){
        .height = (height > 0.0f) ? height : fminf(physics.width, physics.height),
        .profile = (single && lone->shape == BODY3D_SHAPE_SPHERE) ? EXTRUSION_PROFILE_SPHERE : EXTRUSION_PROFILE_BOX,
    };
    return entity;
}
