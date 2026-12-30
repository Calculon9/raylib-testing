/**********************************************************************************************
*
TARGET RESOLVER MODULE (implementation)
*
Resolves a universe-space point to a tagged TargetRef and synthesises display text for it.
The point picking reuses the engine's existing pickers so there is no parallel hit-test:
  - entities (and the cell they sit in) via World_PickBody (world_internal.h)
  - nested worlds via Universe_FindWorldAt (universe.h)
Root-vs-empty is normalised here: Universe_FindWorldAt returns INVALID_ENTITY_ID for "no nested
world" (i.e. the point sits in the universe's own root world / empty space). A resolved root/empty
point is represented as TARGET_KIND_WORLD with world_id == the root world's id, never INVALID_ENTITY_ID.
*
**********************************************************************************************/
#include "world/target_resolver.h"

#include <stdio.h>
#include <stdbool.h>
#include <string.h>

#include "physics/body2d.h"
#include "entities/entity_flags.h"
#include "entities/entity_components.h"
#include "entities/entity_registry.h"
#include "math/affine_space_ops.h"
#include "world/world.h"
#include "world/world2d_internal.h" // World_PickBody, ResolvePixelToWorldFrame
#include "world/world_growth.h"
#include "world/universe.h"
#include "entities/sprite.h"        // SpriteComponent.upright / texture_id
#include "system/draw_primitives.h" // GetUprightSpriteScreenRect

// TEMPORARY dev-only sanity check (OFF by default, MUST stay 0 in shipped commits).
// When set to 1 it logs the per-world local click point computed BOTH the old way
// (Frame_TransformPoint_FromParent — orthonormal-only dot-product projection) and the new way
// (ResolvePixelToWorldFrame — true affine inverse). Used during development to confirm the two
// AGREE for an identity/REGULAR basis and DIVERGE for a non-orthonormal basis, proving the fix
// changes behaviour exactly where expected. No debug logging ships when this is 0.
#define TARGET_RESOLVER_DEBUG_LOCALPOINT 0

#if TARGET_RESOLVER_DEBUG_LOCALPOINT
#include "raylib.h" // TraceLog
#endif
#include "world/world3d.h"          // World3d_PickBody (3D bodies under the pointer)
#include "world/piece_pick.h"       // PiecePick_Body2d (the piece of a 2D body under the pointer)
#include "system/viewport_system.h" // game_viewport (the pixel-to-source matrix of the screen ray)

//----------------------------------------------------------------------------------
// Internal helpers
//----------------------------------------------------------------------------------

// Append a "/"-separated token to a running buffer, inserting "/" before the second and later
// tokens. `written` tracks whether anything has been appended yet (for the separator). Bounded
// by out_bytes so the composed list never overruns the caller buffer.
static void Target_AppendToken(char *out, size_t out_bytes, size_t *used, bool *written,
                               const char *token)
{
    if (!out || !token || *used >= out_bytes)
    {
        return;
    }

    if (*written)
    {
        int n = snprintf(out + *used, out_bytes - *used, "/%s", token);
        if (n > 0)
        {
            *used += (size_t)n;
        }
    }
    else
    {
        int n = snprintf(out + *used, out_bytes - *used, "%s", token);
        if (n > 0)
        {
            *used += (size_t)n;
        }
        *written = true;
    }
}

// Compose the role portion of an entity label ("WALL", "BODY", ...) from its role flags
// into out as a "/"-joined list. Writes "-" when no role bits are set (locked label form).
static void Target_ComposeRoles(char *out, size_t out_bytes, EntityRoleFlags roles)
{
    size_t used = 0;
    bool written = false;
    if (roles & ENTITY_ROLE_WALL)       Target_AppendToken(out, out_bytes, &used, &written, "WALL");
    if (roles & ENTITY_ROLE_BODY)  Target_AppendToken(out, out_bytes, &used, &written, "BODY");
    if (roles & ENTITY_ROLE_PROJECTILE) Target_AppendToken(out, out_bytes, &used, &written, "PROJECTILE");
    if (roles & ENTITY_ROLE_EFFECT)     Target_AppendToken(out, out_bytes, &used, &written, "EFFECT");
    if (roles & ENTITY_ROLE_CAMERA)     Target_AppendToken(out, out_bytes, &used, &written, "CAMERA");

    if (!written)
    {
        snprintf(out, out_bytes, "-");
    }
}

// Compose the component portion of an entity label ("ROTOR", "GEAR", ...) from the registry
// into out as a "/"-joined list. Only ROTOR/GEAR/MOTOR/PORTAL/HEALTH/DAMAGE/PROJECTILE/LAUNCHER are surfaced; writes "-" when
// none are present (locked label form).
static void Target_ComposeComponents(char *out, size_t out_bytes, EntityId id)
{
    size_t used = 0;
    bool written = false;
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_ROTOR))  Target_AppendToken(out, out_bytes, &used, &written, "ROTOR");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_GEAR))   Target_AppendToken(out, out_bytes, &used, &written, "GEAR");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_MOTOR))  Target_AppendToken(out, out_bytes, &used, &written, "MOTOR");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_FLUID))  Target_AppendToken(out, out_bytes, &used, &written, "FLUID");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_LABEL))  Target_AppendToken(out, out_bytes, &used, &written, "LABEL");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_PORTAL)) Target_AppendToken(out, out_bytes, &used, &written, "PORTAL");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_HEALTH)) Target_AppendToken(out, out_bytes, &used, &written, "HEALTH");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_DAMAGE)) Target_AppendToken(out, out_bytes, &used, &written, "DAMAGE");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_PROJECTILE)) Target_AppendToken(out, out_bytes, &used, &written, "PROJECTILE");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_LAUNCHER)) Target_AppendToken(out, out_bytes, &used, &written, "LAUNCHER");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_EXTRUSION)) Target_AppendToken(out, out_bytes, &used, &written, "EXTRUSION");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_LIGHT)) Target_AppendToken(out, out_bytes, &used, &written, "LIGHT");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_MATERIAL)) Target_AppendToken(out, out_bytes, &used, &written, "MATERIAL");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_SUN)) Target_AppendToken(out, out_bytes, &used, &written, "SUN");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_AMBIENCE)) Target_AppendToken(out, out_bytes, &used, &written, "AMBIENCE");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_MESH)) Target_AppendToken(out, out_bytes, &used, &written, "MESH");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_MATTER)) Target_AppendToken(out, out_bytes, &used, &written, "MATTER");

    if (!written)
    {
        snprintf(out, out_bytes, "-");
    }
}

// Build the "2D body #<slot> (<roles>, <components>)" label for an entity ref. The Body2d
// carries no name string, so the descriptive portion is synthesised purely from role flags and
// attached components; empty lists show "-" (so a bare body reads "2D body #3 (-, -)"). A
// stale id that no longer resolves to a live object is labelled "Entity #<slot> (gone)", as its kind is no
// longer known; a 3D body reads "3D body #<slot> (<components>)".
static void Target_DescribeEntityPlain(TargetRef ref, char *out, size_t out_bytes)
{
    EntityId id = ref.as.entity;
    Body2d *entity = Universe_GetBody2d(&G_Universe, id, NULL);

    // Header using the id's slot index for a stable, human-friendly number: "2D body #<slot>" for a live 2D body,
    // "Entity #<slot>" for an id that no longer resolves (the 3D case below rewrites the whole label).
    int header = snprintf(out, out_bytes, entity ? "2D body #%u" : "Entity #%u", EntityId_GetSlotIndex(id));
    if (header < 0)
    {
        if (out_bytes > 0) out[0] = '\0';
        return;
    }

    size_t used = (size_t)header;
    if (used >= out_bytes)
    {
        return; // Buffer already full; snprintf NUL-terminated.
    }

    if (!entity && Universe_FindEntity(&G_Universe, id, NULL))
    {
        // A 3D body (no Body2d, so no 2D roles): named as one, with its components, which are keyed by id.
        char body_components[96];
        Target_ComposeComponents(body_components, sizeof(body_components), id);
        snprintf(out, out_bytes, "3D body #%u (%s)", EntityId_GetSlotIndex(id), body_components);
        return;
    }
    if (!entity)
    {
        // The id no longer resolves to a live object (e.g. a hover ref held across a despawn).
        // Mark it "(gone)" so the strip degrades gracefully rather than showing a detail-less id.
        snprintf(out + used, out_bytes - used, " (gone)");
        return;
    }

    // Compose the "/"-joined role and component lists ("-" when empty) and append the
    // parenthesised detail in the locked "(<roles>, <components>)" form.
    char roles[96];
    char components[96];
    Target_ComposeRoles(roles, sizeof(roles), entity->roles);
    Target_ComposeComponents(components, sizeof(components), id);

    snprintf(out + used, out_bytes - used, " (%s, %s)", roles, components);
}
// The label of an entity ref as Target_DescribeEntityPlain builds it, led by the body's name when it has a LABEL
// ("Reactor: 3D body #3 (FLUID/LABEL/MATTER)").
static void Target_DescribeEntity(TargetRef ref, char *out, size_t out_bytes)
{
    const LabelComponent *label = EntityRegistry_GetLabel(ref.as.entity);
    if (!label || out_bytes == 0)
    {
        Target_DescribeEntityPlain(ref, out, out_bytes);
        return;
    }
    const int lead = snprintf(out, out_bytes, "%s: ", label->text);
    if (lead > 0 && (size_t)lead < out_bytes)
    {
        Target_DescribeEntityPlain(ref, out + lead, out_bytes - (size_t)lead);
    }
}
//----------------------------------------------------------------------------------
// Public API
//----------------------------------------------------------------------------------

// Pick the nearest STANDING thing (a standing sprite or an extruded building) under a screen pixel. A standing sprite is drawn above its ground
// footprint (a tilted camera shows a billboard), so ground-cell picking alone would only hit it near the
// feet. This tests the pixel against each upright sprite's on-screen rectangle (the same one the draw
// uses) across the root world and every visible world, and returns the nearest (smallest depth) hit.
// Returns NULL under a flat top-down camera, where nothing stands up, so existing picking is unchanged.
// The rectangle is a bounding box: transparent pixels inside it still hit.
static Body2d *PickUprightSpriteAt(Universe *u, Vector2d pixel_coords)
{
    Body2d *best = NULL;
    float best_depth = 0.0f;

    // The root world first, then every nested world (array slots 0 .. count-1).
    int world_count = Universe_GetWorldCount(u);
    for (int slot = -1; slot < world_count; slot++)
    {
        World *world = (slot < 0) ? &u->root_world.base : Universe_GetWorld(u, slot);
        if (!world)
        {
            continue;
        }

        Matrix3x3 world_to_pixel = ResolveWorldToPixelMatrix(world, &u->camera);
        if (!MatrixIsProjective(world_to_pixel))
        {
            return NULL; // Flat top-down: no sprite stands up in any world.
        }

        Body2d *entity;
        LArray_ForEach((LArray *)World_Entities2d(world), Body2d *, entity)
        {
            if (!(entity->status_flags & ENTITY_STATUS_FLAG_ALIVE) || !(entity->status_flags & ENTITY_STATUS_FLAG_SELECTABLE))
            {
                continue;
            }
            // An airborne entity is drawn raised by its z, so it is picked where it is drawn.
            Vector3d height_column = ResolveWorldHeightColumn(world, &u->camera);
            Matrix3x3 entity_to_pixel = (entity->z > 0.0f)
                                            ? MatrixRaise_3x3(world_to_pixel, HeightColumnForDrawing(world_to_pixel, height_column), entity->z)
                                            : world_to_pixel;
            const SpriteComponent *sprite = EntityRegistry_GetSprite(entity->id);
            bool has_sprite = SpriteComponent_HasTexture(sprite); // A textured sprite replaces the polygon (and any solid)
            if (!has_sprite)
            {
                // An extruded entity without a sprite is drawn as a solid (see DrawBodies2d): hit-test the roof and
                // walls exactly as they are drawn.
                const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(entity->id);
                if (!extrusion)
                {
                    continue;
                }
                Vector2d footprint[MAX_SHAPE_VERTICES];
                int footprint_count = (int)entity->surface.surface_vectors.count;
                if (footprint_count > MAX_SHAPE_VERTICES)
                {
                    footprint_count = MAX_SHAPE_VERTICES;
                }
                Body2d_TransformVertices(entity, footprint, footprint_count);
                float solid_depth = 0.0f;
                ExtrusionRing rings[EXTRUSION_MAX_RINGS];
                int ring_count = Extrusion_BuildRings(extrusion, rings, EXTRUSION_MAX_RINGS);
                if (ExtrudedProfileHitTest(footprint, footprint_count, rings, ring_count, entity_to_pixel,
                                           height_column, pixel_coords, &solid_depth) &&
                    (!best || solid_depth < best_depth))
                {
                    best = entity;
                    best_depth = solid_depth;
                }
                continue;
            }
            if (!sprite->upright)
            {
                continue;
            }

            // Feet position: the same anchor + offset-in-the-entity's-basis the renderer uses.
            Vector2d feet = VectorSum_2d(entity->anchor_position,
                                         VectorSum_2d(VectorScale_2d(entity->local_axis_x, sprite->offset.x),
                                                      VectorScale_2d(entity->local_axis_y, sprite->offset.y)));
            Vector2d rect_min;
            Vector2d rect_max;
            float depth;
            if (!GetUprightSpriteScreenRect(feet, sprite->size, entity_to_pixel, &rect_min, &rect_max, &depth))
            {
                continue;
            }
            if (pixel_coords.x < rect_min.x || pixel_coords.x > rect_max.x ||
                pixel_coords.y < rect_min.y || pixel_coords.y > rect_max.y)
            {
                continue;
            }
            if (!best || depth < best_depth)
            {
                best = entity;
                best_depth = depth;
            }
        }
    }
    return best;
}

// Whether `world_id` is `ancestor_id` or hosted somewhere below it (a bounded walk up the parent chain).
static bool IsWorldWithin(const Universe *u, EntityId world_id, EntityId ancestor_id)
{
    for (int hops = 0; hops <= UNIVERSE_MAX_WORLD_DEPTH && world_id != INVALID_ENTITY_ID; hops++)
    {
        if (world_id == ancestor_id)
        {
            return true;
        }
        world_id = Universe_GetWorldParentId(u, world_id);
    }
    return false;
}
// The ground-path world for a footprint hit: a 3D world found only by its footprint was not hit by the ray (a raised
// world's footprint is not where it is drawn), so climb to its nearest non-3D ancestor. INVALID_ENTITY_ID is the root.
static EntityId GroundWorldAt(const Universe *u, EntityId world_id)
{
    for (int hops = 0; hops <= UNIVERSE_MAX_WORLD_DEPTH && world_id != INVALID_ENTITY_ID; hops++)
    {
        const World *world = Universe_GetWorldById((Universe *)u, world_id);
        if (!world)
        {
            return INVALID_ENTITY_ID;
        }
        if (world->kind != WORLD_KIND_3D)
        {
            return world_id;
        }
        world_id = Universe_GetWorldParentId(u, world_id);
        if (Universe_IsRootWorldId(u, world_id))
        {
            return INVALID_ENTITY_ID;
        }
    }
    return INVALID_ENTITY_ID;
}
// Fills the world fields of `out` from the z = 0 ground path: the world under the ground point (Universe_FindWorldAt),
// its local point from the pixel, and that point's cell. `climb_3d` replaces a 3D world found only by footprint with its
// non-3D ancestor (see GroundWorldAt); the flat and 2D views leave it false, which is the old behaviour exactly.
static void FillGroundPick(const Universe *u, Vector2d universe_point, Vector2d pixel, bool climb_3d, PointerPick *out)
{
    Universe *mutable_u = (Universe *)u; // The picker APIs take non-const worlds but do not mutate during a pick
    EntityId found = Universe_FindWorldAt(u, universe_point);
    if (climb_3d)
    {
        found = GroundWorldAt(u, found);
    }
    World *world = (found != INVALID_ENTITY_ID) ? Universe_GetWorldById(mutable_u, found) : NULL;
    out->from_ray = false;
    out->t = INFINITY;
    out->root_point = universe_point;
    out->hit_point = (Vector3d){universe_point.x, universe_point.y, 0.0f};
    if (world)
    {
        // The full affine inverse (ResolvePixelToWorldFrame), correct for any basis, not an orthonormal projection.
        out->world_id = found;
        out->local_point = ResolvePixelToWorldFrame(world, pixel);
    }
    else
    {
        // No nested world: the root world holds objects in universe-space coordinates, so the universe point is
        // already the root-world-local point.
        world = &mutable_u->root_world.base;
        out->world_id = Universe_GetRootWorldId(u);
        out->local_point = universe_point;
    }
    out->cell_point = out->local_point;
    out->cell_index = GetIndexFromCoords(&world->grid_space.space, out->local_point);
    out->cell_present = out->cell_index >= 0 && Cell_IsPresent(&world->grid_space.space, out->cell_index);
}
// Fills the world fields of `out` from a 3D world's ray hit (`hit` in its local space, `root_t` the source ray's t).
// The points are the pointer on the world's FLOOR plane, whatever the hit surface was, so they equal what
// ResolvePixelToWorldFrame gives and a readout does not jump as the pointer crosses a block edge; the hit itself is
// kept in hit_point and the cell.
static void FillRayPick(const Universe *u, const World *world, Ray3d ray, Vector2d pixel, const World3dGridHit *hit,
                        PointerPick *out)
{
    const Space2d *space = &world->grid_space.space;
    out->world_id = world->grid_space.object.id;
    out->from_ray = true;
    out->t = hit->t;
    out->hit_point = Ray3d_PointAt(ray, hit->t);
    // The pointer on the floor plane in root space; when that plane misses (a ray parallel to it that still hit a wall)
    // the hit's own xy stands in.
    Vector2d root_point = {out->hit_point.x, out->hit_point.y};
    Camera_PixelToPlanePoint(&u->camera, pixel, game_viewport.tunnel.dest_to_source_mtx,
                             ResolveWorldFloorHeight(world, &u->camera), &root_point);
    out->root_point = root_point;
    out->local_point = TransformCoordinates(world->tunnel.dest_to_source_mtx, root_point);
    // The cell is the one the walk was in (so a block's top and side walls both name that block), found through the
    // cell's centre so the index and lattice maths are the existing ones.
    out->cell_point = (Vector2d){space->grid_origin.x + (float)hit->col + 0.5f, space->grid_origin.y + (float)hit->row + 0.5f};
    out->cell_index = GetIndexFromCoords((Space2d *)space, out->cell_point);
    out->cell_present = out->cell_index >= 0 && Cell_IsPresent(space, out->cell_index);
}
// See target_resolver.h. Gate: the tilted 3D view with a usable screen ray; otherwise the old ground path verbatim.
void Target_PickWorldAtPixel(const Universe *u, Vector2d universe_point, Vector2d pixel, PointerPick *out)
{
    if (!out)
    {
        return;
    }
    *out = (PointerPick){.world_id = INVALID_ENTITY_ID, .cell_index = -1, .t = INFINITY,
                         .body_id = INVALID_ENTITY_ID, .body_t = INFINITY};
    if (!u)
    {
        return;
    }
    Ray3d ray;
    const bool tilted = Camera_IsTilted3dView(&u->camera);
    if (!tilted || !Camera_TryScreenRay(&u->camera, pixel, game_viewport.tunnel.dest_to_source_mtx, &ray))
    {
        // Flat or 2D view (or no usable ray): bodies by the straight-down ray, worlds by the ground point, as before.
        float body_t = INFINITY;
        if (!tilted)
        {
            out->body_id = World3d_PickBody(
                u, Camera_ScreenRay(&u->camera, pixel, game_viewport.tunnel.dest_to_source_mtx), &body_t);
            out->body_t = (out->body_id != INVALID_ENTITY_ID) ? body_t : INFINITY;
        }
        FillGroundPick(u, universe_point, pixel, false, out);
        return;
    }
    // Where the ray meets the ground, for the sunken-world occlusion test below.
    float t_ground = 0.0f;
    const bool ground_valid = Ray3d_IntersectPlane(ray, GROUND_PLANE_3D, &t_ground);
    Vector2d ground_xy = ZERO_VECTOR_2D;
    if (ground_valid)
    {
        const Vector3d ground_hit = Ray3d_PointAt(ray, t_ground);
        ground_xy = (Vector2d){ground_hit.x, ground_hit.y};
    }
    // One pass over the visible 3D worlds: the nearest body, and the nearest grid hit (the deeper world on a tie).
    const World3d *best_world = NULL;
    World3dGridHit best_hit = {0};
    int best_depth = -1;
    for (int i = 0; i < u->world_count; i++)
    {
        const World3d *world = World_AsConst3d(&u->worlds[i].base);
        Ray3d local;
        if (!world || !Universe_IsWorldVisible(u, &world->base) ||
            !World3d_RayToLocal(world, ray, &local))
        {
            continue;
        }
        // The same t names the same point in the source and local spaces, so every hit compares directly.
        float body_t = 0.0f;
        EntityId body = World3d_PickBodyInWorld(world, local, &body_t);
        if (body != INVALID_ENTITY_ID && body_t < out->body_t)
        {
            out->body_id = body;
            out->body_t = body_t;
        }
        World3dGridHit hit;
        if (!World3d_RayCastGrid(&world->base.grid_space.space, local, INFINITY, &hit))
        {
            continue;
        }
        // Solid ground in front hides a sunken world, except through the world's own opening. (Bodies are exempt.)
        if (World3d_GroundBlocksHit(ground_valid, t_ground, hit.t, Universe_WorldContainsRootPoint(&world->base, ground_xy, NULL)))
        {
            continue;
        }
        const int depth = Universe_GetDepth(u, world->base.grid_space.object.id);
        if (!best_world || World3d_HitBeats(hit.t, depth, best_hit.t, best_depth))
        {
            best_world = world;
            best_hit = hit;
            best_depth = depth;
        }
    }
    if (best_world)
    {
        // A floor hit on the ground plane itself must not hide a 2D world hosted in that world (as the footprint pick
        // never did): there the ground path decides when it names such a world.
        const Vector3d root_hit = Ray3d_PointAt(ray, best_hit.t);
        if (fabsf(root_hit.z) <= WORLD3D_PICK_EPSILON * fmaxf(1.0f, best_hit.t))
        {
            const EntityId ground = Universe_FindWorldAt(u, universe_point);
            const World *ground_world = (ground != INVALID_ENTITY_ID) ? Universe_GetWorldById((Universe *)u, ground) : NULL;
            if (ground_world && ground_world->kind != WORLD_KIND_3D &&
                IsWorldWithin(u, ground, best_world->base.grid_space.object.id))
            {
                best_world = NULL;
            }
        }
    }
    if (best_world)
    {
        FillRayPick(u, &best_world->base, ray, pixel, &best_hit, out);
    }
    else
    {
        FillGroundPick(u, universe_point, pixel, true, out);
    }
}
// See target_resolver.h. A 3D body wins only when it is in front of the world hit (a body behind a block top is hidden).
TargetRef Target_ResolveAtPick(const Universe *u, Vector2d pixel_coords, const PointerPick *pick)
{
    TargetRef ref = {0};
    ref.kind = TARGET_KIND_NONE;
    if (!u || !pick)
    {
        return ref;
    }
    // Cast away const for the picker APIs, which take non-const World* but do not mutate
    // during a pick. The universe is treated as read-only by this resolver.
    Universe *mutable_u = (Universe *)u;
    // A 3D body under the pointer (picked by the camera's screen ray, so it is the one actually drawn there, in either
    // view) wins over anything on the ground behind it.
    if (pick->body_id != INVALID_ENTITY_ID && (!pick->from_ray || pick->body_t <= pick->t))
    {
        ref.kind = TARGET_KIND_ENTITY;
        ref.as.entity = pick->body_id;
        return ref;
    }
    // A standing sprite under the pointer wins over anything on the ground behind it.
    Body2d *standing = PickUprightSpriteAt(mutable_u, pixel_coords);
    if (standing)
    {
        ref.kind = TARGET_KIND_ENTITY;
        ref.as.entity = standing->id;
        return ref;
    }
    // The world under the point was decided by the pick: a nested world is read in its own local frame, otherwise the
    // point falls in the universe root world (empty space).
    World *pick_world = Universe_GetWorldById(mutable_u, pick->world_id);
    if (!pick_world)
    {
        pick_world = &mutable_u->root_world.base;
    }
    const EntityId resolved_world_id = pick->world_id;
#if TARGET_RESOLVER_DEBUG_LOCALPOINT
    // TEMPORARY: compute the local point the OLD way too and log both, so a developer can see
    // they AGREE under an identity/REGULAR basis and DIVERGE under a non-orthonormal one.
    if (pick_world != &mutable_u->root_world.base)
    {
        Vector2d old_local = Frame_TransformPoint_FromParent(pick->root_point, &pick_world->grid_space.space.frame);
        LOG_INFO(
                 "[select-sanity] world #%u: old(proj)=(%.3f, %.3f) new(inverse)=(%.3f, %.3f)",
                 (unsigned)EntityId_GetSlotIndex(pick->world_id), (double)old_local.x, (double)old_local.y,
                 (double)pick->local_point.x, (double)pick->local_point.y);
    }
#endif
    // Entity-at-point wins. Capture the cell as a fallback for when no entity is hit.
    int cell_index = -1;
    Body2d *entity = World_PickBody(pick_world, pick->local_point, NULL, &cell_index, NULL, 0, NULL);
    // A body of an enclosing world is drawn over the nested world it overlaps (the renderer draws every world's ground,
    // then the root world's bodies, then each nested world's bodies, parents before children), so when the picked world
    // has no body here, walk its parent chain up to the root world: the nearest enclosing body wins over the world/cell.
    for (EntityId parent_id = pick->world_id; !entity && pick_world != &mutable_u->root_world.base;)
    {
        parent_id = Universe_GetWorldParentId(u, parent_id);
        World *parent = Universe_IsRootWorldId(u, parent_id) ? &mutable_u->root_world.base
                                                             : Universe_GetWorldById(mutable_u, parent_id);
        if (!parent)
        {
            break;
        }
        entity = World_PickBody(parent, ResolvePixelToWorldFrame(parent, pixel_coords), NULL, NULL, NULL, 0, NULL);
        if (parent == &mutable_u->root_world.base)
        {
            break;
        }
    }
    if (entity)
    {
        ref.kind = TARGET_KIND_ENTITY;
        ref.as.entity = entity->id;
        return ref;
    }
    // A ray hit names its own cell (a block's top or wall), which the floor point may not lie in.
    bool cell_present = pick->from_ray ? pick->cell_present
                                       : (cell_index >= 0 && Cell_IsPresent(&pick_world->grid_space.space, cell_index));
    // No entity: surface the cell if the pick landed in a PRESENT one. An absent (carved-out) cell
    // falls through to the WORLD ref below, so clicking empty carved space selects the world behind
    // it. Entity picking ran above and short-circuits on a hit, so an entity standing over an absent
    // cell is still returned as TARGET_KIND_ENTITY and stays fully selectable.
    if (cell_present)
    {
        // Store the absolute lattice coordinate (not the dense index) so the ref survives world growth.
        int lattice_x = 0, lattice_y = 0;
        if (Space_LatticeFromLocal(&pick_world->grid_space.space, pick->cell_point, &lattice_x, &lattice_y))
        {
            ref.kind = TARGET_KIND_CELL;
            ref.as.cell.world_id = resolved_world_id;
            ref.as.cell.lattice_x = lattice_x;
            ref.as.cell.lattice_y = lattice_y;
            return ref;
        }
    }
    // Otherwise the point resolves to a world (nested or root/empty).
    ref.kind = TARGET_KIND_WORLD;
    ref.as.world_id = resolved_world_id;
    return ref;
}
// Resolve a universe-space point to whatever is under it (entity > cell > world > none): the pick, then its resolution.
TargetRef Target_ResolveAtPoint(const Universe *u, Vector2d universe_point, Vector2d pixel_coords)
{
    PointerPick pick;
    Target_PickWorldAtPixel(u, universe_point, pixel_coords, &pick);
    return Target_ResolveAtPick(u, pixel_coords, &pick);
}
// Resolve a cell-paint click (see header). Step 1 keeps the old inside-bounds behaviour exactly; step 2
// finds which nested world would grow: scan from the top-most drawn world down, take the first whose grid
// does not already contain the clicked lattice cell but has a PRESENT 4-neighbour of it. The highest
// qualifying index wins deterministically, with no fallback to a lower world if growth is later refused.
bool Target_ResolveCellPaintTarget(const Universe *u, Vector2d universe_point, Vector2d pixel_coords,
                                   CellPaintTarget *out_target)
{
    if (!u || !out_target)
    {
        return false;
    }
    Universe *mutable_u = (Universe *)u;

    // 1. Inside the grid of the world under the point: paint in place (presence ignored).
    // The world and cell come from the shared pick, so a raised 3D world is painted where it is drawn (a block's top
    // paints that block's own cell). The root world is never a paint target.
    PointerPick pick;
    Target_PickWorldAtPixel(u, universe_point, pixel_coords, &pick);
    EntityId under = Universe_IsRootWorldId(u, pick.world_id) ? INVALID_ENTITY_ID : pick.world_id;
    World *under_world = (under != INVALID_ENTITY_ID) ? Universe_GetWorldById(mutable_u, under) : NULL;
    if (under_world)
    {
        World *world = under_world;
        int lx = 0, ly = 0;
        if (pick.cell_index >= 0 && Space_LatticeFromLocal(&world->grid_space.space, pick.cell_point, &lx, &ly))
        {
            *out_target = (CellPaintTarget){.world_id = under, .lattice_x = lx, .lattice_y = ly, .needs_growth = false};
            return true;
        }
    }

    // 2. Outside: find the world this click would extend. Walk the draw order backwards (top-most drawn first);
    // for an un-nested universe that is exactly the reverse array order. Hosted worlds never grow, so they are skipped.
    EntityId draw_order[UNIVERSE_MAX_WORLDS];
    int draw_count = Universe_GetDrawOrder(mutable_u, draw_order, UNIVERSE_MAX_WORLDS);
    for (int i = draw_count - 1; i >= 0; i--)
    {
        World *world = Universe_GetWorldById(mutable_u, draw_order[i]);
        if (!world || Universe_GetWorldParentId(mutable_u, draw_order[i]) != Universe_GetRootWorldId(mutable_u))
        {
            continue;
        }
        Space2d *space = &world->grid_space.space;
        Vector2d local = ResolvePixelToWorldFrame(world, pixel_coords);
        int lx = 0, ly = 0;
        if (!Space_LatticeFromLocal(space, local, &lx, &ly))
        {
            continue;
        }
        if (Space_IndexFromLattice(space, lx, ly) >= 0)
        {
            continue; // Already inside this grid: not a growth case.
        }
        if (WorldGrowth_TouchesPresentCell((const Cell *)space->cells.items, space->columns, space->rows,
                                           (int)space->grid_origin.x, (int)space->grid_origin.y, lx, ly))
        {
            *out_target = (CellPaintTarget){.world_id = world->grid_space.object.id, .lattice_x = lx, .lattice_y = ly, .needs_growth = true};
            return true;
        }
    }
    return false;
}

// Synthesise display text for a ref. Always NUL-terminates the buffer when out_bytes > 0.
void Target_Describe(TargetRef ref, char *out, size_t out_bytes)
{
    if (!out || out_bytes == 0)
    {
        return;
    }

    switch (ref.kind)
    {
    case TARGET_KIND_ENTITY:
        Target_DescribeEntity(ref, out, out_bytes);
        return;

    case TARGET_KIND_WORLD:
        // Distinguish the universe root world from a nested world, which is labelled by its registry slot
        // (the same number the TREE view and World Manager show).
        if (Universe_IsRootWorldId(&G_Universe, ref.as.world_id))
        {
            snprintf(out, out_bytes, "World: Root");
        }
        else
        {
            snprintf(out, out_bytes, "World #%u", (unsigned)EntityId_GetSlotIndex(ref.as.world_id));
        }
        return;

    case TARGET_KIND_CELL:
        // Cells are identified by their owning world plus absolute lattice coordinate. The owning
        // world is labelled "Root" for the root world, else by its registry slot number.
        if (Universe_IsRootWorldId(&G_Universe, ref.as.cell.world_id))
        {
            snprintf(out, out_bytes, "Cell (%d,%d) (World Root)", ref.as.cell.lattice_x, ref.as.cell.lattice_y);
        }
        else
        {
            snprintf(out, out_bytes, "Cell (%d,%d) (World %u)",
                     ref.as.cell.lattice_x, ref.as.cell.lattice_y, (unsigned)EntityId_GetSlotIndex(ref.as.cell.world_id));
        }
        return;

    case TARGET_KIND_NONE:
    default:
        // Neutral placeholder so the strip shows a stable label rather than stale text.
        snprintf(out, out_bytes, "None");
        return;
    }
}

// See target_resolver.h. The world's local-to-root placement takes the point into the root, where the camera projects it.
bool Target_ProjectWorldPoint(const Universe *u, const World *world, Vector3d point, Vector2d *out_pixel)
{
    if (!u || !world || !out_pixel)
    {
        return false;
    }
    const Vector4d root = Matrix4x4_MultiplyVector(World_LocalToRootMatrix(world), (Vector4d){point.x, point.y, point.z, 1.0f});
    bool in_front = false;
    *out_pixel = Camera_ProjectPoint3d(&u->camera, (Vector3d){root.x, root.y, root.z},
                                       game_viewport.tunnel.source_to_dest_mtx, &in_front);
    return in_front;
}

// See target_resolver.h. The pixel box of the posed bounds corners that are in front of the camera.
bool Target_Body3dPixelBounds(const Universe *u, const World *world, const Body3d *body, Vector2d *out_min,
                              Vector2d *out_max)
{
    if (!body || !out_min || !out_max)
    {
        return false;
    }
    Vector3d corners[8];
    Body3d_BoundsCorners(body, corners);
    bool any = false;
    for (int i = 0; i < 8; i++)
    {
        Vector2d pixel;
        if (!Target_ProjectWorldPoint(u, world, corners[i], &pixel))
        {
            continue; // Behind the camera: it has no place on screen
        }
        if (!any)
        {
            *out_min = pixel;
            *out_max = pixel;
            any = true;
        }
        out_min->x = fminf(out_min->x, pixel.x);
        out_min->y = fminf(out_min->y, pixel.y);
        out_max->x = fmaxf(out_max->x, pixel.x);
        out_max->y = fmaxf(out_max->y, pixel.y);
    }
    return any;
}

// See target_resolver.h. A 3D body is cast by the camera's ray in its world's frame; a 2D body is hit-tested through the
// same matrices its world is drawn with (the ground-to-pixel matrix, raised by z, with walls where it is extruded).
int Target_PickPieceAtPixel(const Universe *u, EntityId body_id, Vector2d pixel)
{
    if (!u)
    {
        return -1;
    }
    World3d *world3d = NULL;
    Body3d *body3d = World3d_GetBody(body_id, &world3d);
    if (body3d && world3d)
    {
        Ray3d ray;
        if (!World_RayToLocal(&world3d->base,
                              Camera_ScreenRay(&u->camera, pixel, game_viewport.tunnel.dest_to_source_mtx), &ray))
        {
            return -1;
        }
        return World3d_RayCastPieces(body3d, ray, NULL);
    }
    EntityId world_id = INVALID_ENTITY_ID;
    const Body2d *body2d = Universe_GetBody2d(u, body_id, &world_id);
    World *world = body2d ? Universe_GetWorldById((Universe *)u, world_id) : NULL; // (Read-only lookup, as above)
    if (!world)
    {
        return -1;
    }
    const Matrix3x3 matrix = ResolveWorldToPixelMatrix(world, &u->camera);
    const Vector3d up_column = HeightColumnForDrawing(matrix, ResolveWorldHeightColumn(world, &u->camera));
    // Walls only where they are drawn: under the tilted camera, on a body drawn as its polygon (a sprite replaces it).
    const ExtrusionComponent *extrusion =
        SpriteComponent_HasTexture(EntityRegistry_GetSprite(body_id)) ? NULL : EntityRegistry_GetExtrusion(body_id);
    const float wall_height = (extrusion && MatrixIsProjective(matrix)) ? extrusion->height : 0.0f;
    return PiecePick_Body2d(body2d, matrix, up_column, wall_height, pixel, NULL);
}
