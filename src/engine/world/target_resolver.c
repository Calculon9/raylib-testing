/**********************************************************************************************
*
TARGET RESOLVER MODULE (implementation)
*
Resolves a universe-space point to a tagged TargetRef and synthesises display text for it.
The point picking reuses the engine's existing pickers so there is no parallel hit-test:
  - entities (and the cell they sit in) via ResolveClosestEntityAt (world_internal.h)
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

#include "physics/newtonoid.h"
#include "entities/entity_flags.h"
#include "entities/entity_components.h"
#include "entities/entity_registry.h"
#include "math/affine_space_ops.h"
#include "world/world.h"
#include "world/world_internal.h" // ResolveClosestEntityAt, ResolvePixelToWorldFrame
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

// Compose the role portion of an entity label ("WALL", "NEWTONOID", ...) from its role flags
// into out as a "/"-joined list. Writes "-" when no role bits are set (locked label form).
static void Target_ComposeRoles(char *out, size_t out_bytes, EntityRoleFlags roles)
{
    size_t used = 0;
    bool written = false;
    if (roles & ENTITY_ROLE_WALL)       Target_AppendToken(out, out_bytes, &used, &written, "WALL");
    if (roles & ENTITY_ROLE_NEWTONOID)  Target_AppendToken(out, out_bytes, &used, &written, "NEWTONOID");
    if (roles & ENTITY_ROLE_PROJECTILE) Target_AppendToken(out, out_bytes, &used, &written, "PROJECTILE");
    if (roles & ENTITY_ROLE_EFFECT)     Target_AppendToken(out, out_bytes, &used, &written, "EFFECT");
    if (roles & ENTITY_ROLE_CAMERA)     Target_AppendToken(out, out_bytes, &used, &written, "CAMERA");

    if (!written)
    {
        snprintf(out, out_bytes, "-");
    }
}

// Compose the component portion of an entity label ("ROTOR", "GEAR", ...) from the registry
// into out as a "/"-joined list. Only ROTOR/GEAR/PORTAL/HEALTH/DAMAGE/PROJECTILE/LAUNCHER are surfaced; writes "-" when
// none are present (locked label form).
static void Target_ComposeComponents(char *out, size_t out_bytes, EntityId id)
{
    size_t used = 0;
    bool written = false;
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_ROTOR))  Target_AppendToken(out, out_bytes, &used, &written, "ROTOR");
    if (EntityRegistry_HasComponent(id, ENTITY_COMPONENT_GEAR))   Target_AppendToken(out, out_bytes, &used, &written, "GEAR");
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

    if (!written)
    {
        snprintf(out, out_bytes, "-");
    }
}

// Build the "Entity #<slot> (<roles>, <components>)" label for an entity ref. The Newtonoid2d
// carries no name string, so the descriptive portion is synthesised purely from role flags and
// attached components; empty lists show "-" (so a bare entity reads "Entity #3 (-, -)"). A
// stale id that no longer resolves to a live object is labelled "Entity #<slot> (gone)"; a 3D body reads
// "3D body #<slot> (<components>)".
static void Target_DescribeEntity(TargetRef ref, char *out, size_t out_bytes)
{
    EntityId id = ref.as.entity;
    Newtonoid2d *entity = Universe_GetEntityByID(&G_Universe, id, NULL);

    // Header "Entity #<slot>" using the id's slot index for a stable, human-friendly number.
    int header = snprintf(out, out_bytes, "Entity #%u", EntityId_GetSlotIndex(id));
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

    if (!entity && Universe_FindObject(&G_Universe, id, NULL))
    {
        // A 3D body (no Newtonoid2d, so no 2D roles): named as one, with its components, which are keyed by id.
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

//----------------------------------------------------------------------------------
// Public API
//----------------------------------------------------------------------------------

// Pick the nearest STANDING thing (a standing sprite or an extruded building) under a screen pixel. A standing sprite is drawn above its ground
// footprint (a tilted camera shows a billboard), so ground-cell picking alone would only hit it near the
// feet. This tests the pixel against each upright sprite's on-screen rectangle (the same one the draw
// uses) across the root world and every visible world, and returns the nearest (smallest depth) hit.
// Returns NULL under a flat top-down camera, where nothing stands up, so existing picking is unchanged.
// The rectangle is a bounding box: transparent pixels inside it still hit.
static Newtonoid2d *PickUprightSpriteAt(Universe *u, Vector2d pixel_coords)
{
    Newtonoid2d *best = NULL;
    float best_depth = 0.0f;

    // The root world first, then every nested world (array slots 0 .. count-1).
    int world_count = Universe_GetWorldCount(u);
    for (int slot = -1; slot < world_count; slot++)
    {
        World2d *world = (slot < 0) ? &u->root_world : Universe_GetWorld(u, slot);
        if (!world)
        {
            continue;
        }

        Matrix3x3 world_to_pixel = ResolveWorldToPixelMatrix(world, &u->camera);
        if (!MatrixIsProjective(world_to_pixel))
        {
            return NULL; // Flat top-down: no sprite stands up in any world.
        }

        Newtonoid2d *entity;
        LArray_ForEach(&world->objects, Newtonoid2d *, entity)
        {
            if (!(entity->status_flags & ENTITY_STATUS_FLAG_ALIVE) || !(entity->status_flags & ENTITY_STATUS_FLAG_SELECTABLE))
            {
                continue;
            }
            // An airborne entity is drawn raised by its z, so it is picked where it is drawn.
            Vector3d height_column = ResolveWorldHeightColumn(world, &u->camera);
            Matrix3x3 entity_to_pixel = (entity->z > 0.0f)
                                            ? RaiseMatrix(world_to_pixel, HeightColumnForDrawing(world_to_pixel, height_column), entity->z)
                                            : world_to_pixel;
            const SpriteComponent *sprite = EntityRegistry_GetSprite(entity->id);
            bool has_sprite = SpriteComponent_HasTexture(sprite); // A textured sprite replaces the polygon (and any solid)
            if (!has_sprite)
            {
                // An extruded entity without a sprite is drawn as a solid (see DrawNewtonoids): hit-test the roof and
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
                Newtonoid_TransformVertices(entity, footprint, footprint_count);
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

// Resolve a universe-space point to whatever is under it (entity > cell > world > none).
TargetRef Target_ResolveAtPoint(const Universe *u, Vector2d universe_point, Vector2d pixel_coords)
{
    TargetRef ref = {0};
    ref.kind = TARGET_KIND_NONE;

    if (!u)
    {
        return ref;
    }

    // Cast away const for the picker APIs, which take non-const World2d* but do not mutate
    // during a pick. The universe is treated as read-only by this resolver.
    Universe *mutable_u = (Universe *)u;

    // A 3D body under the pointer (picked by the camera's screen ray, so it is the one actually drawn there, in either
    // view) wins over anything on the ground behind it.
    EntityId body_id = World3d_PickBody(u, Camera_ScreenRay(&u->camera, pixel_coords, game_viewport.tunnel.dest_to_source_mtx),
                                        NULL);
    if (body_id != INVALID_ENTITY_ID)
    {
        ref.kind = TARGET_KIND_ENTITY;
        ref.as.entity = body_id;
        return ref;
    }

    // A standing sprite under the pointer wins over anything on the ground behind it.
    Newtonoid2d *standing = PickUprightSpriteAt(mutable_u, pixel_coords);
    if (standing)
    {
        ref.kind = TARGET_KIND_ENTITY;
        ref.as.entity = standing->id;
        return ref;
    }

    // Decide the world under the point first. A nested world (a valid id) is picked in its own
    // local frame; otherwise the point falls in the universe root world (empty space).
    EntityId world_id = Universe_FindWorldAt(mutable_u, universe_point);
    World2d *nested_world = (world_id != INVALID_ENTITY_ID) ? Universe_GetWorldById(mutable_u, world_id) : NULL;

    World2d *pick_world = NULL;
    Vector2d local_point = universe_point;
    EntityId resolved_world_id = Universe_GetRootWorldId(mutable_u);

    if (nested_world)
    {
        // Nested world: compute the world's local point from the raw pixel using the full affine
        // inverse (ResolvePixelToWorldFrame -> MatrixInvert_3x3 of the world-to-pixel chain), the
        // SAME true inverse the geometry editor and renderer use. The previous
        // Frame_TransformPoint_FromParent inverted the frame by dot-product projection, which is
        // only the true inverse for an orthonormal basis, so selection missed under any
        // sheared/scaled/rotated basis. This is the fix: it is correct for ANY basis.
        pick_world = nested_world;
        local_point = ResolvePixelToWorldFrame(pick_world, pixel_coords);
        resolved_world_id = world_id;

#if TARGET_RESOLVER_DEBUG_LOCALPOINT
        // TEMPORARY: compute the local point the OLD way too and log both, so a developer can see
        // they AGREE under an identity/REGULAR basis and DIVERGE under a non-orthonormal one.
        {
            Vector2d old_local = Frame_TransformPoint_FromParent(universe_point,
                                     &pick_world->grid_space.space.frame);
            LOG_INFO(
                     "[select-sanity] world #%u: old(proj)=(%.3f, %.3f) new(inverse)=(%.3f, %.3f)",
                     (unsigned)EntityId_GetSlotIndex(world_id), (double)old_local.x, (double)old_local.y,
                     (double)local_point.x, (double)local_point.y);
        }
#endif
    }
    else
    {
        // No nested world: the root world holds objects in universe-space coordinates, so the
        // universe point is already the root-world-local point (mirrors Universe_HasRootEntityAt).
        pick_world = &mutable_u->root_world;
        local_point = universe_point;
        resolved_world_id = Universe_GetRootWorldId(mutable_u);
    }

    // Entity-at-point wins. Capture the cell as a fallback for when no entity is hit.
    int cell_index = -1;
    Newtonoid2d *entity = ResolveClosestEntityAt(pick_world, local_point, NULL, &cell_index, NULL, 0, NULL);
    if (entity)
    {
        ref.kind = TARGET_KIND_ENTITY;
        ref.as.entity = entity->id;
        return ref;
    }

    // No entity: surface the cell if the pick landed in a PRESENT one. An absent (carved-out) cell
    // falls through to the WORLD ref below, so clicking empty carved space selects the world behind
    // it. Entity picking ran above and short-circuits on a hit, so an entity standing over an absent
    // cell is still returned as TARGET_KIND_ENTITY and stays fully selectable.
    if (cell_index >= 0 && Cell_IsPresent(&pick_world->grid_space.space, cell_index))
    {
        // Store the absolute lattice coordinate (not the dense index) so the ref survives world growth.
        int lattice_x = 0, lattice_y = 0;
        if (Space_LatticeFromLocal(&pick_world->grid_space.space, local_point, &lattice_x, &lattice_y))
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

// Resolve a universe-space point to the owning world and the dense cell index under it, IGNORING
// presence. Mirrors the first half of Target_ResolveAtPoint (world pick + frame transform), then
// GetIndexFromCoords — no presence/entity test — so a carved (absent) cell is still addressable.
bool Target_ResolveCellIndexAtPoint(const Universe *u, Vector2d universe_point, Vector2d pixel_coords,
                                    EntityId *out_world_id, int *out_cell_index)
{
    if (!u)
    {
        return false;
    }

    Universe *mutable_u = (Universe *)u;

    // INVALID_ENTITY_ID from the pick means no nested world: the point falls back to the root world.
    EntityId world_id = Universe_FindWorldAt(mutable_u, universe_point);
    World2d *nested_world = (world_id != INVALID_ENTITY_ID) ? Universe_GetWorldById(mutable_u, world_id) : NULL;

    World2d *pick_world = NULL;
    Vector2d local_point = universe_point;
    EntityId resolved_world_id = Universe_GetRootWorldId(mutable_u);

    if (nested_world)
    {
        // Nested world: compute the local point from the raw pixel via the full affine inverse
        // (ResolvePixelToWorldFrame), matching Target_ResolveAtPoint. Basis-correct for any basis,
        // unlike the orthonormal-only Frame_TransformPoint_FromParent projection used before.
        pick_world = nested_world;
        local_point = ResolvePixelToWorldFrame(pick_world, pixel_coords);
        resolved_world_id = world_id;
    }
    else
    {
        // Root world holds objects in universe-space coordinates; the point is already local.
        pick_world = &mutable_u->root_world;
        local_point = universe_point;
    }

    int cell_index = GetIndexFromCoords(&pick_world->grid_space.space, local_point);
    if (cell_index < 0)
    {
        return false; // Point missed the rectangle: no cell slot under it.
    }

    if (out_world_id)
    {
        *out_world_id = resolved_world_id;
    }
    if (out_cell_index)
    {
        *out_cell_index = cell_index;
    }
    return true;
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
    EntityId under = Universe_FindWorldAt(mutable_u, universe_point);
    World2d *under_world = (under != INVALID_ENTITY_ID) ? Universe_GetWorldById(mutable_u, under) : NULL;
    if (under_world)
    {
        World2d *world = under_world;
        Vector2d local = ResolvePixelToWorldFrame(world, pixel_coords);
        int lx = 0, ly = 0;
        if (GetIndexFromCoords(&world->grid_space.space, local) >= 0 &&
            Space_LatticeFromLocal(&world->grid_space.space, local, &lx, &ly))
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
        World2d *world = Universe_GetWorldById(mutable_u, draw_order[i]);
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
