/**********************************************************************************************
*
UNIVERSE MODULE
*
**********************************************************************************************/
#include <float.h>
#include <math.h>
#include "world/universe.h"
#include "world/world.h"
#include "world/world2d_internal.h"
#include "world/world_growth.h"
#include "editor/geometry_editor.h"
#include "system/systems.h"
#include "math/cvectors2d.h"
#include "math/affine_space_ops.h"
#include "common/common.h"
#include "camera/camera.h"
#include "entities/entity_registry.h"
#include "entities/health.h"
#include "world/world3d.h" // World3d_Create (a new world of kind 3D), its starter bodies
#include "entities/entity_factory.h" // EntityFactory_Body3dParamsOf (a 3D world's starter objects as bodies)

Universe G_Universe = {0};
extern ColourRgba camera_marker_colour;

static Basis2d ResolveFrameBasis_UserInput(Vector2d requested_u, Vector2d requested_v)
{
    Basis2d result = IDENTITY_BASIS_2D;
    if (!Basis2d_NormaliseAndValidate((Basis2d){requested_u, requested_v}, &result))
    {
        LOG_WARN("Invalid coord-space basis magnitude. Falling back to identity basis. u=(%.3f,%.3f), v=(%.3f,%.3f)\n",
                 requested_u.x, requested_u.y, requested_v.x, requested_v.y);
    }
    return result;
}

// Look up a world (root or nested) by id without requiring a mutable universe; NULL for an unknown id.
// Internal convenience for read-only walks: the result is only used inside the calling function.
static World *LookupWorld(const Universe *u, EntityId world_id)
{
    return Universe_GetWorldById((Universe *)u, world_id);
}

// The hosting world of `world` when that is a NESTED world (not the root); NULL for the root and root-level worlds.
static World *ParentIfNested(const World *world)
{
    const Universe *u = world->universe;
    EntityId parent_id = world->grid_space.object.parent_id;
    if (!u || parent_id == INVALID_ENTITY_ID || Universe_IsRootWorldId(u, parent_id))
    {
        return NULL;
    }
    return LookupWorld(u, parent_id);
}

// Rebuild a world's spatial map after its grid changed. The map (entities by cell) is the 2D engine's, so a 3D world has
// nothing to rebuild.
static void RefreshSpatialMapOf(World *world)
{
    World2d *world_2d = World_As2d(world);
    if (world_2d)
    {
        RefreshWorldSpatialMap(world_2d);
    }
}
// Bind a world's tunnel to its persistent frame. source_to_dest_mtx is the LOCAL-TO-ROOT matrix: the parent's
// local-to-root composed with this world's own local-to-parent (the parent must already be bound). A root-level
// world has no nested parent, so its matrix is its own local-to-parent exactly as before nesting existed.
void World_BindTunnel(World *world, Camera2d *camera)
{
    world->tunnel.source_frame = &world->grid_space.space.frame;
    world->tunnel.destination_frame = &camera->frame;
    Matrix3x3 local_to_parent = MtxTransform_GetLocalToParent(*world->tunnel.source_frame);
    const World *parent = ParentIfNested(world);
    // MatrixMultiply_3x3_3x3(A, B) applies B first, so the child's own mapping runs before the parent's.
    world->tunnel.source_to_dest_mtx = parent ? MatrixMultiply_3x3_3x3(parent->tunnel.source_to_dest_mtx, local_to_parent)
                                              : local_to_parent;
    world->tunnel.dest_to_source_mtx = MatrixInvert_3x3(world->tunnel.source_to_dest_mtx);
}

// Shared by Universe_Init/Universe_CreateWorld: bind temp tunnel pointers so the container's Create can copy
// GridSpace2d, then rebind the tunnel to the world's persistent storage once it's copied in. `kind` picks the
// container: out_world is the base of a World2d (WORLD_KIND_2D) or of a World3d (WORLD_KIND_3D) in its slot.
static bool CreateAndBindWorld(Universe *u, WorldKind kind, GridSpace2d space_g, float gravity, EntityId parent_world_id,
                               Frame2d *initial_destination_frame, World *out_world)
{
    out_world->tunnel.source_frame = &space_g.space.frame;
    out_world->tunnel.destination_frame = initial_destination_frame;

    const bool created = (kind == WORLD_KIND_3D)
                             ? World3d_Create(space_g, gravity, u, parent_world_id, (World3d *)out_world)
                             : World2d_Create(space_g, gravity, u, parent_world_id, (World2d *)out_world);
    if (!created)
    {
        return false;
    }

    World_BindTunnel(out_world, &u->camera);
    return true;
}

// Place `requested_count` starter objects (small six-sided bodies with default health, thrown in random directions) at
// random free spots of a new world: 2D bodies in a 2D world, the 3D bodies they map to in a 3D world.
static void PopulateStarterBodies(World *world, int requested_count)
{
    World2d *world_2d = World_As2d(world);
    World3d *world_3d = World_As3d(world);
    int object_count = requested_count;
    if (object_count < 0)
    {
        object_count = 0;
    }
    const int max_placement_attempts = 1000;
    for (int i = 0; i < object_count; i++)
    {
        int grid_width = world->grid_space.space.columns;
        int grid_height = world->grid_space.space.rows;
        if (grid_width <= 0 || grid_height <= 0)
        {
            break;
        }

        bool placed = false;
        for (int attempt = 0; attempt < max_placement_attempts && !placed; attempt++)
        {
            float half_width = 0.2f;
            float half_height = 0.2f;
            Vector2d object_coords = {
                GetRandomFloat(half_width, (float)grid_width - half_width),
                GetRandomFloat(half_height, (float)grid_height - half_height)};

            float angle = GetRandomFloat(0.0f, 2 * PI);
            Vector2d velocity = {2.0f * cosf(angle), 2.0f * sinf(angle)};
            Body2d object = Body2d_MakeSymmetric(
                6, 0.2f, (ColourRgba){155, 0, 0, 255}, 1.0f,
                object_coords, velocity, ZERO_VECTOR_2D);
            Body2d_ConfigureMetadata(&object, ENTITY_ROLE_BODY,
                                         ENTITY_DEFAULT_COLLISION_ROLE_MASK,
                                         ENTITY_CAPABILITY_NONE,
                                         ENTITY_CONSTRAINT_NONE,
                                         ENTITY_STATUS_FLAG_ALIVE,
                                         (ColourRgba){155, 0, 0, 255},
                                         (ColourRgba){155, 0, 0, 255});
            bool overlaps_existing = false;
            Body2d *existing_objects = world_2d ? (Body2d *)world_2d->bodies.items : NULL;
            for (size_t existing_index = 0; world_2d && existing_index < world_2d->bodies.count; existing_index++)
            {
                Body2d *existing = &existing_objects[existing_index];
                if ((existing->roles & ENTITY_ROLE_EFFECT) == 0 &&
                    World2d_CheckCollisionAabb(object, *existing))
                {
                    overlaps_existing = true;
                    break;
                }
            }
            // A 3D world's objects are its bodies: kept apart by their reach seen from above.
            for (int body_index = 0; world_3d && body_index < World3d_BodyCount(world_3d); body_index++)
            {
                const Body3d *existing = &World3d_Bodies(world_3d)[body_index];
                const float dx = existing->position.x - object_coords.x;
                const float dy = existing->position.y - object_coords.y;
                const float reach = Body3d_BoundingRadius(existing) + half_width;
                if ((dx * dx) + (dy * dy) < reach * reach)
                {
                    overlaps_existing = true;
                    break;
                }
            }

            if (!overlaps_existing && world_3d)
            {
                // A 3D world: the same object as the 3D body it maps to (as an entity moved into the world becomes),
                // its id and default health kept. The 2D body itself is never stored, so its outline is freed here.
                Body3dParams body_params;
                Body3d body;
                if (EntityRegistry_AssignIdWithDefaultHealth(&object))
                {
                    if (EntityFactory_Body3dParamsOf(&object, object_coords, &body_params) &&
                        Body3d_Make(&body_params, &body) &&
                        World3d_AddBodyWithId(world_3d, &body, object.id) != INVALID_ENTITY_ID)
                    {
                        placed = true;
                    }
                    else
                    {
                        EntityRegistry_ReleaseId(object.id);
                    }
                }
                ClearLArray(&object.surface.surface_vectors);
            }
            else if (!overlaps_existing)
            {
                // Allocate the id and attach default health in one step; unwind if the add fails.
                if (EntityRegistry_AssignIdWithDefaultHealth(&object))
                {
                    if (World2d_AddBody(world_2d, &object, world->grid_space.object.id) != INVALID_ENTITY_ID)
                    {
                        placed = true;
                    }
                    else
                    {
                        EntityRegistry_ReleaseId(object.id);
                    }
                }
            }
        }

        if (!placed)
        {
            LOG_WARN("Could not place starter object %d without AABB overlap after %d attempts.\n",
                     i, max_placement_attempts);
            break;
        }
    }
}

// --------------------------------------------------------------------------- 
void Universe_Init(Universe *u, Vector2d default_spawn, Vector2d default_new_world_resolution, float default_gravity)
{
    u->world_count = 0;

    for (int i = 0; i < UNIVERSE_MAX_WORLDS; i++)
    {
        u->worlds[i].base.camera_marker_id = INVALID_ENTITY_ID;
        u->worlds[i].base.bounds_valid = false;
    }

    u->next_spawn = default_spawn;
    u->next_resolution = default_new_world_resolution;
    u->next_basis_u = (Vector2d){1.0f, 0.0f};
    u->next_basis_v = (Vector2d){0.0f, 1.0f};
    u->next_gravity = default_gravity;
    u->next_height_gravity = BODY2D_HEIGHT_GRAVITY; // A new 2D world falls at the standard height gravity unless edited
    u->next_object_count = 0;
    u->next_kind = WORLD_KIND_2D;
    u->next_origin_z = WORLD3D_ORIGIN_Z_DEFAULT;
    u->next_scale_z = WORLD3D_SCALE_Z_DEFAULT;
    u->next_layers = WORLD3D_LAYERS_DEFAULT;
    // A new 3D world falls straight down (z = -height gravity); the 2D chip's plane gravity is not its y.
    u->next_gravity3 = (Vector3d){WORLD3D_GRAVITY_X_DEFAULT, 0.0f, -BODY2D_HEIGHT_GRAVITY};

    // Default step: 15 % of the coord-space extent so successive spaces are offset but visible.
    u->spawn_step.x = (default_new_world_resolution.x > 0.0f) ? default_new_world_resolution.x * 0.15f : 5.0f;
    u->spawn_step.y = (default_new_world_resolution.y > 0.0f) ? default_new_world_resolution.y * 0.15f : 5.0f;

    // Root world's local space IS universe space: identity basis, frame origin at zero.
    // Its grid is centered on that origin so the camera-centered view (positive and negative coords) is indexable.
    Vector2d root_resolution = (u->resolution.x > 0.0f && u->resolution.y > 0.0f) ? u->resolution : (Vector2d){250.0f, 250.0f};
    GridSpace2d root_space = NewGridSpace2d(ZERO_VECTOR_2D, root_resolution, IDENTITY_BASIS_2D, COLOURLESS_RGBA, COLOURLESS_RGBA);
    root_space.space.grid_origin = VectorScale_2d(root_resolution, -0.5f);
    RebuildSpaceCells(&root_space.space);
    root_space.object.id = INVALID_ENTITY_ID;
    root_space.object.constraints = ENTITY_CONSTRAINT_NONE;
    if (!CreateAndBindWorld(u, WORLD_KIND_2D, root_space, 0.0f, INVALID_ENTITY_ID, &u->camera.frame, &u->root_world.base))
    {
        // A root without an id would read as "none" everywhere, so fail loudly.
        LOG_ERROR("Universe_Init: root world creation failed; world references will not resolve.\n");
    }
    // Pure container: not drawn as a grid, not selectable/draggable, not physics-ticked.
    u->root_world.base.flags = WORLD_FLAG_NONE;
}

// ---------------------------------------------------------------------------
// Destroy every nested world and the root world, then rebuild an empty root through Universe_Init. The
// creation defaults (next_*, spawn_step) are saved and restored because Universe_Init would overwrite them.
// The camera, camera controller and resolution are untouched. EntityRegistry_Init is NOT called: World2d_Destroy
// only releases storage (and each world's own id), so ids held by other systems stay valid. Deliberately avoids
// Universe_DeleteWorld (no footprint promotion) and World_MoveBody (it wakes entities).
void Universe_Reset(Universe *u)
{
    if (!u)
    {
        return;
    }

    // Keep the creation defaults across the re-init.
    Vector2d saved_spawn = u->next_spawn;
    Vector2d saved_spawn_step = u->spawn_step;
    Vector2d saved_resolution = u->next_resolution;
    Vector2d saved_basis_u = u->next_basis_u;
    Vector2d saved_basis_v = u->next_basis_v;
    float saved_gravity = u->next_gravity;
    float saved_height_gravity = u->next_height_gravity;
    int saved_object_count = u->next_object_count;
    WorldKind saved_kind = u->next_kind;
    float saved_origin_z = u->next_origin_z;
    float saved_scale_z = u->next_scale_z;
    int saved_layers = u->next_layers;
    Vector3d saved_gravity3 = u->next_gravity3;

    for (int world_index = 0; world_index < u->world_count; world_index++)
    {
        World_Destroy(&u->worlds[world_index].base);
    }
    World_Destroy(&u->root_world.base);

    Universe_Init(u, saved_spawn, saved_resolution, saved_gravity);

    // Universe_Init derived these from its arguments; put the live values back.
    u->spawn_step = saved_spawn_step;
    u->next_basis_u = saved_basis_u;
    u->next_basis_v = saved_basis_v;
    u->next_object_count = saved_object_count;
    u->next_kind = saved_kind;
    u->next_origin_z = saved_origin_z;
    u->next_scale_z = saved_scale_z;
    u->next_layers = saved_layers;
    u->next_gravity3 = saved_gravity3;
    u->next_height_gravity = saved_height_gravity;
}

// Override a world's grid origin and frame extents. The scene loader uses this for the root world, whose
// Universe_Init defaults (origin = -resolution / 2) may differ from the saved values.
void Universe_SetWorldExtents(World *world, Vector2d grid_origin, Vector2d local_min, Vector2d local_max)
{
    if (!world)
    {
        return;
    }
    Space2d *space = &world->grid_space.space;
    space->grid_origin = grid_origin;
    space->frame.local_min = local_min;
    space->frame.local_max = local_max;
}

// ---------------------------------------------------------------------------
// Hosted-world footprint policy (N4, refined by the "every ancestor" rule)
//
// A world hosted below a non-root world must sit exactly on whole cells of EVERY non-root ancestor's lattice
// (axis-aligned, scale k or 1/n, integer origin and edges) and lie over PRESENT cells of its direct parent that no
// sibling already owns. The covered parent cells are carved ABSENT; absent cells act as solid walls in physics, so
// parent entities cannot enter the area. The footprint is derived from the child's frame and grid, never stored.

// Half-open rectangle of whole cells [x0,x1) x [y0,y1) in a parent's lattice.
typedef struct LatticeRect
{
    int x0, y0, x1, y1;
} LatticeRect;

#define HOSTED_AXIS_EPS 1e-4f  // Absolute tolerance for "basis is axis-aligned".
#define HOSTED_SCALE_EPS 1e-3f // Relative tolerance for "scale is k or 1/n" (accepts a typed 0.3333 as 1/3).

// Behaviour bits owned by a tile type (same set the cell-paint command clears and re-applies).
#define HOSTED_CELL_BEHAVIOUR_MASK (CELL_FLAG_SOLID | CELL_FLAG_WALKABLE | CELL_FLAG_HAZARDOUS)

// Tolerance for "x is an integer": a fixed 1e-4 plus a few float ULPs scaled by the magnitude of x.
static float HostedPositionTolerance(float x)
{
    return 1e-4f + 4.0f * FLT_EPSILON * fabsf(x);
}

// True when x is within tolerance of a whole number.
static bool IsNearInteger(float x)
{
    return isfinite(x) && fabsf(x - roundf(x)) <= HostedPositionTolerance(x);
}

// Accept a scale only when it is an integer k >= 1 or a reciprocal 1/n (n >= 1) within HOSTED_SCALE_EPS, and return the
// exact snapped value (k or 1.0f / n) so later arithmetic never sees the typed error.
static bool SnapHostedScale(float scale, float *out_snapped)
{
    if (!isfinite(scale) || scale <= 0.0f)
    {
        return false;
    }
    float whole = roundf(scale);
    if (whole >= 1.0f && fabsf(scale - whole) <= HOSTED_SCALE_EPS * whole)
    {
        *out_snapped = whole;
        return true;
    }
    float reciprocal = roundf(1.0f / scale);
    if (reciprocal >= 1.0f && fabsf(scale * reciprocal - 1.0f) <= HOSTED_SCALE_EPS)
    {
        *out_snapped = 1.0f / reciprocal;
        return true;
    }
    return false;
}

// Rules A1 (axis-aligned, upright), A2 (scale k or 1/n) and A3 (integer origin) on raw placement numbers; on success
// returns the snapped scales and the rounded origin.
static bool SnapPlacementParts(Vector2d basis_u, Vector2d basis_v, Vector2d origin, Vector2d *out_scale,
                               Vector2d *out_origin, FootprintFault *fault)
{
    if (fabsf(basis_u.y) > HOSTED_AXIS_EPS || fabsf(basis_v.x) > HOSTED_AXIS_EPS || basis_u.x <= 0.0f || basis_v.y <= 0.0f)
    {
        *fault = FOOTPRINT_NOT_AXIS_ALIGNED;
        return false;
    }
    if (!SnapHostedScale(basis_u.x, &out_scale->x) || !SnapHostedScale(basis_v.y, &out_scale->y))
    {
        *fault = FOOTPRINT_BAD_SCALE;
        return false;
    }
    if (!IsNearInteger(origin.x) || !IsNearInteger(origin.y))
    {
        *fault = FOOTPRINT_NOT_INTEGRAL_ORIGIN;
        return false;
    }
    *out_origin = (Vector2d){roundf(origin.x), roundf(origin.y)};
    return true;
}

// Snap a hosted world's own frame to its direct parent's lattice in place (A1-A3). Leaves it untouched on a fault.
static bool SnapHostedFrame(Frame2d *frame, FootprintFault *fault)
{
    Vector2d scale, origin;
    if (!SnapPlacementParts(frame->basis.u, frame->basis.v, frame->origin_in_parent, &scale, &origin, fault))
    {
        return false;
    }
    frame->basis.u = (Vector2d){scale.x, 0.0f};
    frame->basis.v = (Vector2d){0.0f, scale.y};
    frame->origin_in_parent = origin;
    return true;
}

// Whole-cell rectangle a grid (gx0, gy0, cols, rows) covers in the parent's lattice, for a frame already snapped.
static LatticeRect HostedRectFromFrame(const Frame2d *frame, int gx0, int gy0, int cols, int rows)
{
    return (LatticeRect){
        (int)lroundf(frame->origin_in_parent.x + frame->basis.u.x * (float)gx0),
        (int)lroundf(frame->origin_in_parent.y + frame->basis.v.y * (float)gy0),
        (int)lroundf(frame->origin_in_parent.x + frame->basis.u.x * (float)(gx0 + cols)),
        (int)lroundf(frame->origin_in_parent.y + frame->basis.v.y * (float)(gy0 + rows))};
}

// Footprint of an existing (already snapped) world in its parent's lattice.
static LatticeRect HostedRectOfWorld(const World *world)
{
    const Space2d *space = &world->grid_space.space;
    return HostedRectFromFrame(&space->frame, (int)space->grid_origin.x, (int)space->grid_origin.y, space->columns, space->rows);
}

static bool RectContainsCell(const LatticeRect *rect, int lx, int ly)
{
    return lx >= rect->x0 && lx < rect->x1 && ly >= rect->y0 && ly < rect->y1;
}

// Frame and parent of world `id` as a validation sees it: the proposal's (snapped) frame for the world being edited,
// the stored frame for every other world.
static bool ValidationFrameOf(const Universe *u, const HostedProposal *proposal, EntityId id, Frame2d *out_frame,
                              EntityId *out_parent)
{
    if (proposal && proposal->world_id != INVALID_ENTITY_ID && id == proposal->world_id)
    {
        *out_frame = proposal->frame;
        *out_parent = proposal->parent_id;
        return true;
    }
    const World *world = LookupWorld(u, id);
    if (!world)
    {
        return false;
    }
    *out_frame = world->grid_space.space.frame;
    *out_parent = world->grid_space.object.parent_id;
    return true;
}

// Placement of a subject (its local-to-parent frame and parent) in the lattice of `ancestor_id`: the product of the local-to-parent
// matrices from the subject up to, but EXCLUDING, the ancestor's own frame (so the ancestor's basis never matters).
static bool PlacementInAncestor(const Universe *u, const HostedProposal *proposal, Frame2d subject_frame,
                                EntityId subject_parent, EntityId ancestor_id, Matrix3x3 *out_matrix)
{
    Matrix3x3 placement = MtxTransform_GetLocalToParent(subject_frame);
    EntityId current = subject_parent;
    for (int hop = 0; hop <= UNIVERSE_MAX_WORLD_DEPTH; hop++)
    {
        if (current == ancestor_id)
        {
            *out_matrix = placement;
            return true;
        }
        Frame2d frame;
        EntityId next_parent;
        if (current == INVALID_ENTITY_ID || Universe_IsRootWorldId(u, current) ||
            !ValidationFrameOf(u, proposal, current, &frame, &next_parent))
        {
            return false;
        }
        placement = MatrixMultiply_3x3_3x3(MtxTransform_GetLocalToParent(frame), placement);
        current = next_parent;
    }
    return false;
}

// Rules A1-A4 for one placement matrix and grid rectangle: axis-aligned, scale k or 1/n, integer origin, and both grid
// edges (near and far) on whole cells, all computed with the snapped scale and rounded origin.
static bool CheckPlacementOnLattice(Matrix3x3 placement, int gx0, int gy0, int cols, int rows, FootprintFault *fault)
{
    Vector2d scale, origin;
    if (!SnapPlacementParts((Vector2d){placement.col1.x, placement.col1.y}, (Vector2d){placement.col2.x, placement.col2.y},
                            (Vector2d){placement.col3.x, placement.col3.y}, &scale, &origin, fault))
    {
        return false;
    }
    if (!IsNearInteger(origin.x + scale.x * (float)gx0) || !IsNearInteger(origin.y + scale.y * (float)gy0) ||
        !IsNearInteger(origin.x + scale.x * (float)(gx0 + cols)) || !IsNearInteger(origin.y + scale.y * (float)(gy0 + rows)))
    {
        *fault = FOOTPRINT_EDGE_OFF_LATTICE;
        return false;
    }
    return true;
}

// Check a world (frame, parent and grid) against every NON-ROOT ancestor's lattice, nearest first.
static bool CheckAgainstAllAncestors(const Universe *u, const HostedProposal *proposal, Frame2d frame, EntityId parent_id,
                                     int gx0, int gy0, int cols, int rows, FootprintFault *fault)
{
    EntityId ancestor = parent_id;
    for (int hop = 0; hop <= UNIVERSE_MAX_WORLD_DEPTH; hop++)
    {
        if (ancestor == INVALID_ENTITY_ID || Universe_IsRootWorldId(u, ancestor))
        {
            return true;
        }
        Matrix3x3 placement;
        Frame2d ancestor_frame;
        EntityId next_ancestor;
        if (!PlacementInAncestor(u, proposal, frame, parent_id, ancestor, &placement) ||
            !ValidationFrameOf(u, proposal, ancestor, &ancestor_frame, &next_ancestor))
        {
            *fault = FOOTPRINT_OUTSIDE_PARENT; // Broken chain: treat as unplaceable.
            return false;
        }
        if (!CheckPlacementOnLattice(placement, gx0, gy0, cols, rows, fault))
        {
            return false;
        }
        ancestor = next_ancestor;
    }
    return true;
}

// Validate every descendant of `parent_id` against all of its non-root ancestors with the proposal substituted in
// (an edit to a world changes the composed placement of everything below it).
static bool ValidateDescendants(const Universe *u, const HostedProposal *proposal, EntityId parent_id, int hops,
                                FootprintFault *fault)
{
    if (hops > UNIVERSE_MAX_WORLD_DEPTH)
    {
        return true;
    }
    EntityId children[UNIVERSE_MAX_WORLDS];
    int child_count = Universe_GetChildIds(u, parent_id, children, UNIVERSE_MAX_WORLDS);
    for (int i = 0; i < child_count; i++)
    {
        const World *child = LookupWorld(u, children[i]);
        if (!child)
        {
            continue;
        }
        const Space2d *space = &child->grid_space.space;
        if (!CheckAgainstAllAncestors(u, proposal, space->frame, parent_id, (int)space->grid_origin.x,
                                      (int)space->grid_origin.y, space->columns, space->rows, fault) ||
            !ValidateDescendants(u, proposal, children[i], hops + 1, fault))
        {
            return false;
        }
    }
    return true;
}

// Rules F5-F8 for a new footprint rectangle in `parent`: inside its grid, clear of siblings, over present cells that the
// world does not already own, and (optionally) with no parent entity inside.
static bool ValidateFootprintInParent(const Universe *u, const World *parent, EntityId self_id, EntityId ignore_id,
                                      const LatticeRect *old_rect, bool has_old, LatticeRect new_rect,
                                      bool check_entities, FootprintFault *fault)
{
    const Space2d *space = &parent->grid_space.space;
    int grid_x0 = (int)space->grid_origin.x;
    int grid_y0 = (int)space->grid_origin.y;

    // F5: inside the parent's grid.
    if (new_rect.x0 < grid_x0 || new_rect.y0 < grid_y0 ||
        new_rect.x1 > grid_x0 + space->columns || new_rect.y1 > grid_y0 + space->rows)
    {
        *fault = FOOTPRINT_OUTSIDE_PARENT;
        return false;
    }

    // F6: no strict overlap with a sibling's footprint.
    EntityId siblings[UNIVERSE_MAX_WORLDS];
    int sibling_count = Universe_GetChildIds(u, parent->grid_space.object.id, siblings, UNIVERSE_MAX_WORLDS);
    for (int i = 0; i < sibling_count; i++)
    {
        if (siblings[i] == self_id || siblings[i] == ignore_id)
        {
            continue;
        }
        const World *sibling = LookupWorld(u, siblings[i]);
        if (!sibling)
        {
            continue;
        }
        LatticeRect other = HostedRectOfWorld(sibling);
        if (new_rect.x0 < other.x1 && new_rect.x1 > other.x0 && new_rect.y0 < other.y1 && new_rect.y1 > other.y0)
        {
            *fault = FOOTPRINT_OVERLAPS_SIBLING;
            return false;
        }
    }

    // F7: every cell the world does not already own must be PRESENT.
    for (int ly = new_rect.y0; ly < new_rect.y1; ly++)
    {
        for (int lx = new_rect.x0; lx < new_rect.x1; lx++)
        {
            if (has_old && RectContainsCell(old_rect, lx, ly))
            {
                continue;
            }
            int index = Space_IndexFromLattice(space, lx, ly);
            if (index < 0 || !Cell_IsPresent(space, index))
            {
                *fault = FOOTPRINT_OVER_ABSENT;
                return false;
            }
        }
    }

    // F8: no live, non-effect entity of the parent strictly inside the footprint (touching a wall is allowed).
    if (check_entities)
    {
        const LArray *parent_entities = World_Entities2d(parent);
    const Body2d *objects = (const Body2d *)parent_entities->items;
        for (size_t i = 0; objects && i < parent_entities->count; i++)
        {
            const Body2d *entity = &objects[i];
            if (!(entity->status_flags & ENTITY_STATUS_FLAG_ALIVE) || (entity->roles & ENTITY_ROLE_EFFECT))
            {
                continue;
            }
            if (entity->bounds_origin.x < (float)new_rect.x1 && entity->bounds_origin.x + entity->bounds_size.x > (float)new_rect.x0 &&
                entity->bounds_origin.y < (float)new_rect.y1 && entity->bounds_origin.y + entity->bounds_size.y > (float)new_rect.y0)
            {
                *fault = FOOTPRINT_ENTITY_INSIDE;
                return false;
            }
        }
    }
    return true;
}

// Shared validator for creating, moving, re-basing, trimming or promoting a hosted world. Const over the universe: it
// changes nothing. See universe.h for the semantics of each argument.
bool Universe_ValidateHostedPlacement(const Universe *u, const HostedProposal *proposal, bool check_entities,
                                      EntityId ignore_sibling_id, FootprintFault *out_fault)
{
    FootprintFault fault = FOOTPRINT_OK;
    bool valid = true;
    const World *parent = u && proposal ? LookupWorld(u, proposal->parent_id) : NULL;
    if (!parent)
    {
        fault = FOOTPRINT_OUTSIDE_PARENT;
        valid = false;
    }
    else if (!Universe_IsRootWorldId(u, proposal->parent_id)) // Root-level worlds are exempt from the policy.
    {
        HostedProposal snapped = *proposal;
        const World *existing = (proposal->world_id != INVALID_ENTITY_ID) ? LookupWorld(u, proposal->world_id) : NULL;
        // The old rectangle exists only when the stored world already lives under the proposed parent.
        bool has_old = existing && existing->grid_space.object.parent_id == proposal->parent_id;
        LatticeRect old_rect = has_old ? HostedRectOfWorld(existing) : (LatticeRect){0, 0, 0, 0};

        // "Snap first": the proposal's own frame is snapped to the direct parent's lattice before any later rule uses it.
        valid = SnapHostedFrame(&snapped.frame, &fault) &&
                CheckAgainstAllAncestors(u, &snapped, snapped.frame, snapped.parent_id, snapped.gx0, snapped.gy0,
                                         snapped.cols, snapped.rows, &fault) &&
                ValidateFootprintInParent(u, parent, proposal->world_id, ignore_sibling_id, &old_rect, has_old,
                                          HostedRectFromFrame(&snapped.frame, snapped.gx0, snapped.gy0, snapped.cols, snapped.rows),
                                          check_entities, &fault) &&
                (proposal->world_id == INVALID_ENTITY_ID || ValidateDescendants(u, &snapped, proposal->world_id, 0, &fault));
    }

    if (out_fault)
    {
        *out_fault = valid ? FOOTPRINT_OK : fault;
    }
    return valid;
}

// Short reason text for a footprint fault (log lines only).
static const char *FootprintFaultText(FootprintFault fault)
{
    switch (fault)
    {
    case FOOTPRINT_NOT_AXIS_ALIGNED: return "basis is not axis-aligned";
    case FOOTPRINT_BAD_SCALE: return "cell size is not a whole number or 1/n of the parent cell";
    case FOOTPRINT_NOT_INTEGRAL_ORIGIN: return "origin is not on a whole parent cell";
    case FOOTPRINT_EDGE_OFF_LATTICE: return "an edge does not land on a whole parent cell";
    case FOOTPRINT_OUTSIDE_PARENT: return "footprint leaves the parent grid";
    case FOOTPRINT_OVERLAPS_SIBLING: return "footprint overlaps another hosted world";
    case FOOTPRINT_OVER_ABSENT: return "footprint covers absent parent cells";
    case FOOTPRINT_ENTITY_INSIDE: return "a parent entity is inside the footprint";
    default: return "invalid placement";
    }
}

// True when a world hosted directly in `world_id` covers lattice cell (lx, ly) of it. The root hosts no footprints.
bool Universe_CellIsHosted(const Universe *u, EntityId world_id, int lx, int ly)
{
    if (!u || Universe_IsRootWorldId(u, world_id))
    {
        return false;
    }
    EntityId children[UNIVERSE_MAX_WORLDS];
    int child_count = Universe_GetChildIds(u, world_id, children, UNIVERSE_MAX_WORLDS);
    for (int i = 0; i < child_count; i++)
    {
        const World *child = LookupWorld(u, children[i]);
        LatticeRect rect;
        if (child)
        {
            rect = HostedRectOfWorld(child);
            if (RectContainsCell(&rect, lx, ly))
            {
                return true;
            }
        }
    }
    return false;
}

// Carve and restore cells of `parent` for a footprint change old -> new. Cells only in the old rectangle are restored to
// PRESENT (and, when reset_tiles, their tile type returns to 0); cells only in the new rectangle are carved ABSENT.
// Cells in both are untouched, so moving a child by one cell never flickers the cells it still covers. Call only after
// ValidateHostedPlacement succeeded (every cell is then inside the grid).
static void ApplyFootprintChange(World *parent, const LatticeRect *old_rect, bool has_old, const LatticeRect *new_rect,
                                 bool has_new, bool reset_tiles)
{
    Space2d *space = &parent->grid_space.space;
    Space_NoteCellsChanged(space);
    if (has_old)
    {
        for (int ly = old_rect->y0; ly < old_rect->y1; ly++)
        {
            for (int lx = old_rect->x0; lx < old_rect->x1; lx++)
            {
                Cell *cell = (has_new && RectContainsCell(new_rect, lx, ly)) ? NULL : Space_GetCellAtLattice(space, lx, ly);
                if (cell)
                {
                    cell->flags |= CELL_FLAG_PRESENT;
                    if (reset_tiles)
                    {
                        cell->tile_type = 0;
                        cell->flags = (cell->flags & ~HOSTED_CELL_BEHAVIOUR_MASK) |
                                      (TilePalette_BehaviourForType(0) & HOSTED_CELL_BEHAVIOUR_MASK);
                    }
                }
            }
        }
    }
    if (has_new)
    {
        for (int ly = new_rect->y0; ly < new_rect->y1; ly++)
        {
            for (int lx = new_rect->x0; lx < new_rect->x1; lx++)
            {
                Cell *cell = (has_old && RectContainsCell(old_rect, lx, ly)) ? NULL : Space_GetCellAtLattice(space, lx, ly);
                if (cell)
                {
                    cell->flags &= ~CELL_FLAG_PRESENT;
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
EntityId Universe_CreateWorld(Universe *u, ColourRgba fill_colour, ColourRgba line_colour, ColourRgba camera_marker_colour, Vector2d origin_in_parent)
{
    if (u->world_count >= UNIVERSE_MAX_WORLDS)
    {
        LOG_WARN("Cannot create world: reached max world count (%d).\n", UNIVERSE_MAX_WORLDS);
        return INVALID_ENTITY_ID;
    }

    Vector2d requested_res = (u->next_resolution.x > 0.0f && u->next_resolution.y > 0.0f) ? u->next_resolution : (Vector2d){7.0f, 5.0f}; // sensible fallback

    // The resolved basis is written back to the creation params.
    Basis2d world_basis = ResolveFrameBasis_UserInput(u->next_basis_u, u->next_basis_v);
    u->next_basis_u = world_basis.u;
    u->next_basis_v = world_basis.v;

    GridSpace2d space_g = NewGridSpace2d(origin_in_parent, requested_res, world_basis, fill_colour, line_colour);
    space_g.object.id = INVALID_ENTITY_ID;
    space_g.object.constraints = ENTITY_CONSTRAINT_NONE;
    space_g.object.status_flags = ENTITY_STATUS_FLAG_ALIVE;
    space_g.object.collision_role_mask = ENTITY_DEFAULT_COLLISION_ROLE_MASK;
    space_g.object.roles = ENTITY_ROLE_WALL;

    int new_index = u->world_count;
    World *new_world = &u->worlds[new_index].base;
    // The engine of the world, fixed now: a 3D world simulates 3D bodies (and so takes no camera marker; its starter
    // objects are made bodies).
    const WorldKind kind = (u->next_kind == WORLD_KIND_3D) ? WORLD_KIND_3D : WORLD_KIND_2D;
    if (!CreateAndBindWorld(u, kind, space_g, u->next_gravity, INVALID_ENTITY_ID, u->camera.tunnel.source_frame, new_world))
    {
        LOG_ERROR("Cannot create world: world initialization failed.\n");
        return INVALID_ENTITY_ID;
    }
    // A 2D world's height gravity from the creation params (the in-plane gravity went in through CreateAndBindWorld).
    if (new_world->kind == WORLD_KIND_2D)
    {
        new_world->height_gravity = u->next_height_gravity;
    }
    // A 3D world's vertical placement from the creation params (the setters clamp; the resolved scale is written back).
    World3d *new_world_3d = World_As3d(new_world);
    if (new_world_3d)
    {
        World3d_SetOriginZ(new_world_3d, u->next_origin_z);
        World3d_SetScaleZ(new_world_3d, u->next_scale_z);
        u->next_scale_z = new_world_3d->scale_z;
        World3d_SetLayers(new_world_3d, u->next_layers);
        u->next_layers = new_world_3d->layers; // The resolved (clamped) height is written back
        // Its gravity from the vector: x on the 3D world, y the in-plane pull, z the height pull (stored positive for
        // down). This replaces the 2D chip's single next_gravity, which CreateAndBindWorld stored as the y pull above.
        World3d_SetGravityX(new_world_3d, u->next_gravity3.x);
        new_world->gravity = u->next_gravity3.y;
        new_world->height_gravity = -u->next_gravity3.z;
        u->next_gravity3.x = new_world_3d->gravity_x; // The resolved (clamped) x is written back
    }

    // The frame origin was set by NewGridSpace2d; mirror it and compute the root-space bounds.
    new_world->uni_coords_center = origin_in_parent;

    World_RefreshBoundsFromFrame(new_world);

    // Advance the default spawn so the next world is offset by default.
    u->next_spawn = VectorSum_2d(u->next_spawn, u->spawn_step);

    // The camera marker is a 2D body: a 3D world has none.
    if (new_world->kind == WORLD_KIND_2D)
    {
        // Place marker in world-local space; world placement is applied by world transforms.
        Vector2d cam_local_coords = {0.5f, 0.5f};
        Body2d cam = Body2d_MakeSymmetric(24, 0.45f, camera_marker_colour, 1.0f,
                                                      cam_local_coords, ZERO_VECTOR_2D, ZERO_VECTOR_2D);

        // Camera markers are visual-only entities and therefore do not participate in collisions.
        Body2d_ConfigureMetadata(&cam, ENTITY_ROLE_CAMERA | ENTITY_ROLE_EFFECT, ENTITY_ROLE_NONE,
                                    ENTITY_CAPABILITY_NONE, ENTITY_CONSTRAINT_NONE,
                                    ENTITY_STATUS_FLAG_ALIVE, camera_marker_colour,
                                    camera_marker_colour);
        new_world->camera_marker_id = World2d_AddBody(World_As2d(new_world), &cam, new_world->grid_space.object.id);
    }
    // Populate the new world with randomly placed starter objects (bodies in a 3D world).
    PopulateStarterBodies(new_world, u->next_object_count);

    u->world_count++;

    LOG_INFO("Universe_CreateWorld -> world #%u universe_pos=(%.1f,%.1f) res=(%.0fx%.0f)\n", (unsigned)EntityId_GetSlotIndex(new_world->grid_space.object.id),
             new_world->grid_space.space.frame.origin_in_parent.x, new_world->grid_space.space.frame.origin_in_parent.y,
             requested_res.x, requested_res.y);

    return new_world->grid_space.object.id;
}

// ---------------------------------------------------------------------------
// Create a nested world from a ready-made GridSpace2d with none of the Universe_CreateWorld extras: no camera
// marker, no starter objects, no change to the next_* creation defaults. The caller owns the frame and grid.
// A hosted parent that is not yet created cannot be bound here, so the loader calls Universe_RebindSubtree
// once every world exists.
EntityId Universe_CreateWorldRaw(Universe *u, WorldKind kind, const GridSpace2d *space_g, float gravity,
                                 EntityId parent_id, World **out_world)
{
    if (!u || !space_g)
    {
        return INVALID_ENTITY_ID;
    }
    if (u->world_count >= UNIVERSE_MAX_WORLDS)
    {
        LOG_WARN("Cannot create world: reached max world count (%d).\n", UNIVERSE_MAX_WORLDS);
        return INVALID_ENTITY_ID;
    }

    World *new_world = &u->worlds[u->world_count].base;
    if (!CreateAndBindWorld(u, kind, *space_g, gravity, parent_id, u->camera.tunnel.source_frame, new_world))
    {
        LOG_ERROR("Cannot create world: world initialization failed.\n");
        return INVALID_ENTITY_ID;
    }

    // Mirror the frame origin, as Universe_CreateWorld does.
    new_world->uni_coords_center = new_world->grid_space.space.frame.origin_in_parent;
    u->world_count++;

    if (out_world)
    {
        *out_world = new_world;
    }
    return new_world->grid_space.object.id;
}

// ---------------------------------------------------------------------------
// Prepare world `world_id` for deletion (N3/N4(d)). Its footprint in a non-root parent is restored to PRESENT with
// tile type 0. Each child is PROMOTED to the grandparent: its frame is composed with the deleted world's frame
// (M = L2P(world) x L2P(child)), so the child's local-to-root matrix is unchanged (the same product re-associated) and it
// stays exactly where it was on screen. Under a non-root grandparent the composed frame is snapped and the child's
// footprint is carved there; the "every ancestor" rule guarantees it is valid, so a failed check is only logged.
static void PromoteChildrenOfWorld(Universe *u, EntityId world_id)
{
    World *world = LookupWorld(u, world_id);
    if (!world)
    {
        return;
    }
    EntityId grandparent_id = world->grid_space.object.parent_id;
    World *grandparent = LookupWorld(u, grandparent_id);
    bool grandparent_nested = grandparent && grandparent != &u->root_world.base;

    if (grandparent_nested)
    {
        LatticeRect footprint = HostedRectOfWorld(world);
        ApplyFootprintChange(grandparent, &footprint, true, NULL, false, true);
    }

    Matrix3x3 world_to_parent = MtxTransform_GetLocalToParent(world->grid_space.space.frame);
    EntityId children[UNIVERSE_MAX_WORLDS];
    int child_count = Universe_GetChildIds(u, world_id, children, UNIVERSE_MAX_WORLDS);
    for (int i = 0; i < child_count; i++)
    {
        World *child = LookupWorld(u, children[i]);
        if (!child)
        {
            continue;
        }
        Space2d *child_space = &child->grid_space.space;
        Matrix3x3 composed = MatrixMultiply_3x3_3x3(world_to_parent, MtxTransform_GetLocalToParent(child_space->frame));
        Frame2d promoted = child_space->frame;
        promoted.basis.u = (Vector2d){composed.col1.x, composed.col1.y};
        promoted.basis.v = (Vector2d){composed.col2.x, composed.col2.y};
        promoted.origin_in_parent = (Vector2d){composed.col3.x, composed.col3.y};

        if (grandparent_nested)
        {
            // Snap away float error, then assert (log only) that the placement is valid. The check runs before the
            // child is changed, with the deleted world ignored as a sibling and entities not tested (the cells were walls).
            FootprintFault fault = FOOTPRINT_OK;
            HostedProposal proposal = {.world_id = children[i], .parent_id = grandparent_id, .frame = promoted,
                                       .gx0 = (int)child_space->grid_origin.x, .gy0 = (int)child_space->grid_origin.y,
                                       .cols = child_space->columns, .rows = child_space->rows};
            if (!SnapHostedFrame(&proposal.frame, &fault) ||
                !Universe_ValidateHostedPlacement(u, &proposal, false, world_id, &fault))
            {
                LOG_ERROR("Promotion of world #%u under world #%u unexpectedly invalid: %s.\n",
                          (unsigned)EntityId_GetSlotIndex(children[i]), (unsigned)EntityId_GetSlotIndex(grandparent_id),
                          FootprintFaultText(fault));
            }
            promoted = proposal.frame;
        }

        child_space->frame = promoted;
        child->uni_coords_center = promoted.origin_in_parent;
        child->grid_space.object.parent_id = grandparent_id;

        if (grandparent_nested)
        {
            // Re-carve the child's footprint in the new parent (the cells were restored with tile 0 above).
            LatticeRect footprint = HostedRectOfWorld(child);
            ApplyFootprintChange(grandparent, NULL, false, &footprint, true, false);
        }
    }
}

// ---------------------------------------------------------------------------
// Delete a nested world by id, compact the world array, and repair tunnel bindings. The id is resolved to an array
// slot once, by scanning worlds[] only, so the root world (which lives outside the array) can never be deleted.
bool Universe_DeleteWorld(Universe *u, EntityId world_id)
{
    if (!u || world_id == INVALID_ENTITY_ID)
    {
        return false;
    }

    int index = -1;
    for (int world_index = 0; world_index < u->world_count; world_index++)
    {
        if (u->worlds[world_index].base.grid_space.object.id == world_id)
        {
            index = world_index;
            break;
        }
    }
    if (index < 0)
    {
        return false;
    }

    // Hosting: restore the deleted world's footprint in a non-root parent (tiles reset to 0) and promote its children
    // to that parent with their root-space placement unchanged (see PromoteChildrenOfWorld).
    PromoteChildrenOfWorld(u, world_id);

    // Promotion rewrites frames and parent links but never reorders worlds[], so `index` is still the world's slot.
    World_Destroy(&u->worlds[index].base);

    // Compact the world array by shifting all worlds after the deleted one down by one slot.
    int last_world_index = u->world_count - 1;
    for (int world_index = index; world_index < last_world_index; world_index++)
    {
        u->worlds[world_index] = u->worlds[world_index + 1];
    }
    MemorySet(&u->worlds[last_world_index].base, 0, sizeof(u->worlds[last_world_index]));
    u->world_count--;

    // Compaction copies tunnel pointers, so rebind every surviving world to its new array slot. The walk is
    // tree-ordered (parents before children), never array-ordered, because compaction changes array order.
    Universe_RebindSubtree(u, Universe_GetRootWorldId(u));

    LOG_INFO("Universe_DeleteWorld -> world #%u remaining=%d\n", (unsigned)EntityId_GetSlotIndex(world_id), u->world_count);
    return true;
}

// Update a nested world's basis and dependent transforms. The root world is refused (its basis is identity).
bool Universe_SetWorldBasis(Universe *u, EntityId world_id, Vector2d basis_u, Vector2d basis_v)
{
    World *world = Universe_GetWorldById(u, world_id);
    if (!world || world == &u->root_world.base)
    {
        return false;
    }

    Basis2d normalised_basis;
    if (!Basis2d_NormaliseAndValidate((Basis2d){basis_u, basis_v}, &normalised_basis))
    {
        return false;
    }

    World *host = ParentIfNested(world);
    LatticeRect old_rect = {0, 0, 0, 0};
    if (host)
    {
        // Hosted world: the new basis must still sit on every ancestor's lattice (and its footprint must stay valid),
        // so it is snapped and validated as a whole-subtree edit; a refusal changes nothing.
        const Space2d *space = &world->grid_space.space;
        HostedProposal proposal = {.world_id = world_id, .parent_id = world->grid_space.object.parent_id,
                                   .frame = space->frame, .gx0 = (int)space->grid_origin.x,
                                   .gy0 = (int)space->grid_origin.y, .cols = space->columns, .rows = space->rows};
        proposal.frame.basis = normalised_basis;
        FootprintFault fault = FOOTPRINT_OK;
        if (!SnapHostedFrame(&proposal.frame, &fault) ||
            !Universe_ValidateHostedPlacement(u, &proposal, true, INVALID_ENTITY_ID, &fault))
        {
            LOG_WARN("Refused basis change of hosted world #%u: %s.\n", (unsigned)EntityId_GetSlotIndex(world_id),
                     FootprintFaultText(fault));
            return false;
        }
        normalised_basis = proposal.frame.basis;
        old_rect = HostedRectOfWorld(world);
    }

    world->grid_space.space.frame.basis = normalised_basis;
    RebuildSpaceCells(&world->grid_space.space);
    if (host)
    {
        LatticeRect new_rect = HostedRectOfWorld(world);
        ApplyFootprintChange(host, &old_rect, true, &new_rect, true, false);
    }

    // A basis edit moves the world's composed matrix, so every descendant is rebound too.
    Universe_RebindSubtree(u, world_id);
    RefreshSpatialMapOf(world);
    return true;
}

// Transform the lattice rectangle [x0,x1) x [y0,y1) of a world's grid into universe space as a quad
// (corner order is irrelevant to the separating-axis test, only that it traces the perimeter).
static void Universe_LatticeRectToQuad(const World *world, int x0, int y0, int x1, int y1, Vector2d out_quad[4])
{
    const Frame2d *frame = &world->grid_space.space.frame;
    out_quad[0] = Frame_TransformPoint_ToParent((Vector2d){(float)x0, (float)y0}, frame);
    out_quad[1] = Frame_TransformPoint_ToParent((Vector2d){(float)x1, (float)y0}, frame);
    out_quad[2] = Frame_TransformPoint_ToParent((Vector2d){(float)x1, (float)y1}, frame);
    out_quad[3] = Frame_TransformPoint_ToParent((Vector2d){(float)x0, (float)y1}, frame);
}

// R3 test. True when the lattice rectangle [x0,x1)x[y0,y1) of world `world_id`, mapped into universe
// space through its frame, strictly overlaps the FULL GRID PARALLELOGRAM of any OTHER nested world
// (that world's grid_origin .. grid_origin + columns/rows mapped through its frame, holes included).
// This is an exact quad test and is deliberately NOT the frame-AABB picking used by Universe_FindWorldAt.
// "Strictly" means overlap deeper than eps on every separating axis, so abutting worlds are allowed.
bool Universe_StripOverlapsOtherWorld(const Universe *u, EntityId world_id, int x0, int y0, int x1, int y1, float eps)
{
    // Resolve once; only nested worlds take part (the root is not in worlds[]).
    const World *world = NULL;
    for (int i = 0; u && i < u->world_count; i++)
    {
        if (u->worlds[i].base.grid_space.object.id == world_id)
        {
            world = &u->worlds[i].base;
            break;
        }
    }
    if (!world)
    {
        return false;
    }

    Vector2d strip_quad[4];
    Universe_LatticeRectToQuad(world, x0, y0, x1, y1, strip_quad);

    for (int i = 0; i < u->world_count; i++)
    {
        // Only siblings (worlds hosted in the same parent) share a coordinate space with this world's strip.
        if (&u->worlds[i].base == world ||
            u->worlds[i].base.grid_space.object.parent_id != world->grid_space.object.parent_id)
        {
            continue;
        }
        const Space2d *other = &u->worlds[i].base.grid_space.space;
        int ox = (int)other->grid_origin.x;
        int oy = (int)other->grid_origin.y;
        Vector2d other_quad[4];
        Universe_LatticeRectToQuad(&u->worlds[i].base, ox, oy, ox + other->columns, oy + other->rows, other_quad);
        if (WorldGrowth_QuadsOverlapStrict(strip_quad, other_quad, eps))
        {
            return true;
        }
    }
    return false;
}

// Authoritative growth entry: grow nested world `world_id` so lattice cell (lattice_x, lattice_y) is inside
// its grid. Validates in order: R5 root/invalid world, R2 adjacency to a PRESENT cell, R4 the 512 cap, R3 no
// overlap with another world; then grows, refreshes frame bounds, tunnel and spatial map. Logs every refusal.
// Changes nothing on refusal or failure. Cells that are already inside return WORLD_GROWTH_NOT_NEEDED.
// DRAIN-TIME ONLY: never call outside the command drain (ProcessCommandQueue); growth reallocates the cell
// buffer, so any Cell * held elsewhere would dangle.
WorldGrowthStatus Universe_GrowWorldToInclude(Universe *u, EntityId world_id, int lattice_x, int lattice_y)
{
    World *world = Universe_GetWorldById(u, world_id);
    if (!world || world == &u->root_world.base)
    {
        LOG_WARN("World growth refused: invalid or root world #%u (the root world is never grown).\n", (unsigned)EntityId_GetSlotIndex(world_id));
        return WORLD_GROWTH_INVALID_WORLD;
    }

    // A world hosted inside another world never grows (its footprint in the parent is fixed); the paint scan skips
    // hosted worlds, so this only guards other callers.
    if (ParentIfNested(world))
    {
        LOG_WARN("Refused growth of world #%u: hosted worlds do not grow.\n", (unsigned)EntityId_GetSlotIndex(world_id));
        return WORLD_GROWTH_REFUSED_FOOTPRINT;
    }

    Space2d *space = &world->grid_space.space;
    int origin_x = (int)space->grid_origin.x;
    int origin_y = (int)space->grid_origin.y;

    GridGrowthPlan plan;
    GrowthResult planned = WorldGrowth_Plan(space->columns, space->rows, origin_x, origin_y,
                                            lattice_x, lattice_y, MAX_WORLD_GRID_DIMENSION, &plan);
    if (planned == GROWTH_NOT_NEEDED)
    {
        return WORLD_GROWTH_NOT_NEEDED;
    }

    // R2: the new cell must edge-touch a PRESENT cell. Re-checked here (not only at click time) because
    // state can change between the click and the drain.
    if (!WorldGrowth_TouchesPresentCell((const Cell *)space->cells.items, space->columns, space->rows,
                                        origin_x, origin_y, lattice_x, lattice_y))
    {
        LOG_INFO("World growth refused: cell (%d,%d) does not touch a present cell of world #%u.\n",
                 lattice_x, lattice_y, (unsigned)EntityId_GetSlotIndex(world_id));
        return WORLD_GROWTH_REFUSED_NOT_ADJACENT;
    }

    // R4: cap.
    if (planned == GROWTH_REFUSED_CAP)
    {
        LOG_WARN("World growth refused: world #%u grid would exceed %dx%d.\n",
                 (unsigned)EntityId_GetSlotIndex(world_id), MAX_WORLD_GRID_DIMENSION, MAX_WORLD_GRID_DIMENSION);
        return WORLD_GROWTH_REFUSED_CAP;
    }

    // R3: test only the newly added strip so already-overlapping worlds can still grow away from each other.
    int sx0, sy0, sx1, sy1;
    WorldGrowth_AddedStrip(&plan, &sx0, &sy0, &sx1, &sy1);
    if (Universe_StripOverlapsOtherWorld(u, world_id, sx0, sy0, sx1, sy1, WORLD_GROWTH_OVERLAP_EPS))
    {
        LOG_WARN("World growth refused: the new cells of world #%u would overlap another world.\n", (unsigned)EntityId_GetSlotIndex(world_id));
        return WORLD_GROWTH_REFUSED_OVERLAP;
    }

    if (!Space_GrowCells(space, &plan))
    {
        return WORLD_GROWTH_FAILED_ALLOC; // Space_GrowCells already logged; the world is untouched.
    }

    // Rebuild everything derived from the old buffer/frame extent. origin_in_parent and the basis are
    // unchanged, so every existing local point still maps to the same universe point (no visual jump).
    Universe_RebindSubtree(u, world_id);
    RefreshSpatialMapOf(world);

    LOG_INFO("World #%u grown: %dx%d origin (%d,%d) -> %dx%d origin (%d,%d)\n", (unsigned)EntityId_GetSlotIndex(world_id),
             plan.old_columns, plan.old_rows, plan.old_origin_x, plan.old_origin_y,
             plan.new_columns, plan.new_rows, plan.new_origin_x, plan.new_origin_y);
    return WORLD_GROWTH_OK;
}

// Shrink nested world `world_id` to the tight bounding box of its PRESENT cells after the cell at lattice
// (deleted_lx, deleted_ly) was cleared. Cheap exit when that cell was not on an outer row/column. The box is then
// widened to keep the lattice cell holding the centre (anchor_position) of every entity owned by this world, so a
// trim never strands an entity outside the grid: those cells are absent (walls) and the existing recovery pass
// moves the entity out, after which a later delete can trim further. Entities are never moved here.
// Returns true when the grid was resized. A failed allocation leaves the world untouched (logged).
// DRAIN-TIME ONLY: never call outside the command drain (ProcessCommandQueue); a trim reallocates the cell
// buffer, so any Cell * held elsewhere would dangle.
bool Universe_TrimWorldToPresentCells(Universe *u, EntityId world_id, int deleted_lx, int deleted_ly)
{
    World *world = Universe_GetWorldById(u, world_id);
    if (!world || world == &u->root_world.base)
    {
        return false; // The root world (and unknown ids) are never trimmed.
    }

    Space2d *space = &world->grid_space.space;
    int origin_x = (int)space->grid_origin.x;
    int origin_y = (int)space->grid_origin.y;
    if (!space->cells.items)
    {
        return false;
    }

    int x0, y0, x1, y1;
    if (!WorldGrowth_TightPresentRect((const Cell *)space->cells.items, space->columns, space->rows,
                                      origin_x, origin_y, deleted_lx, deleted_ly, &x0, &y0, &x1, &y1))
    {
        return false; // No present cell would remain; the handler refuses that delete before reaching here.
    }
    if (x0 == origin_x && y0 == origin_y && x1 == origin_x + space->columns && y1 == origin_y + space->rows)
    {
        return false; // Already tight.
    }

    // B4: widen the box to include the cell containing each world-owned entity's centre. Entities are
    // enumerated exactly as RefreshWorldSpatialMap does: the world's object array, filtered to those parented
    // to this world's grid object. Centres already outside the old grid are skipped (the trim cannot make
    // them any more outside).
    const LArray *world_entities = World_Entities2d(world);
    const Body2d *objects = (const Body2d *)world_entities->items;
    for (size_t i = 0; objects && i < world_entities->count; i++)
    {
        if (objects[i].parent_id != world->grid_space.object.id)
            continue;
        int ex, ey;
        if (WorldGrowth_LatticeFromLocal(space->grid_origin.x, space->grid_origin.y,
                                         objects[i].anchor_position.x, objects[i].anchor_position.y, &ex, &ey) &&
            WorldGrowth_IndexFromLattice(space->columns, space->rows, origin_x, origin_y, ex, ey) >= 0)
        {
            WorldGrowth_RectInclude(&x0, &y0, &x1, &y1, ex, ey);
        }
    }

    // N4(c): keep every hosted child's footprint inside the grid. Footprint cells are ABSENT, so the tight present
    // rectangle would otherwise cut them off, just like the entity-centre keep rule above.
    EntityId hosted_ids[UNIVERSE_MAX_WORLDS];
    int hosted_count = Universe_GetChildIds(u, world_id, hosted_ids, UNIVERSE_MAX_WORLDS);
    for (int i = 0; i < hosted_count; i++)
    {
        const World *hosted_child = LookupWorld(u, hosted_ids[i]);
        if (hosted_child)
        {
            LatticeRect footprint = HostedRectOfWorld(hosted_child);
            WorldGrowth_RectInclude(&x0, &y0, &x1, &y1, footprint.x0, footprint.y0);
            WorldGrowth_RectInclude(&x0, &y0, &x1, &y1, footprint.x1 - 1, footprint.y1 - 1);
        }
    }

    GridGrowthPlan plan;
    if (WorldGrowth_PlanToRect(space->columns, space->rows, origin_x, origin_y, x0, y0, x1, y1,
                               MAX_WORLD_GRID_DIMENSION, &plan) != GROWTH_OK)
    {
        return false; // Entities pinned the box to the full grid, or the plan was invalid: nothing to do.
    }

    // A hosted world's smaller grid must still land on whole ancestor cells (for example a half-scale world needs an
    // even column count); otherwise the trim is skipped and the grid simply stays larger.
    World *host = ParentIfNested(world);
    LatticeRect old_rect = {0, 0, 0, 0};
    if (host)
    {
        HostedProposal proposal = {.world_id = world_id, .parent_id = world->grid_space.object.parent_id,
                                   .frame = space->frame, .gx0 = plan.new_origin_x, .gy0 = plan.new_origin_y,
                                   .cols = plan.new_columns, .rows = plan.new_rows};
        FootprintFault fault = FOOTPRINT_OK;
        if (!Universe_ValidateHostedPlacement(u, &proposal, false, INVALID_ENTITY_ID, &fault))
        {
            return false;
        }
        old_rect = HostedRectOfWorld(world);
    }

    if (!Space_ResizeCells(space, &plan))
    {
        return false; // Space_ResizeCells already logged; the world is untouched and simply stays larger.
    }

    if (host)
    {
        // The released strip is no longer under the hosted world: give it back to the parent (tiles are kept).
        LatticeRect new_rect = HostedRectOfWorld(world);
        ApplyFootprintChange(host, &old_rect, true, &new_rect, true, false);
    }

    // Same refresh sequence as growth: origin_in_parent and the basis are untouched, so the world does not move.
    Universe_RebindSubtree(u, world_id);
    RefreshSpatialMapOf(world);

    LOG_INFO("World #%u trimmed: %dx%d origin (%d,%d) -> %dx%d origin (%d,%d)\n", (unsigned)EntityId_GetSlotIndex(world_id),
             plan.old_columns, plan.old_rows, plan.old_origin_x, plan.old_origin_y,
             plan.new_columns, plan.new_rows, plan.new_origin_x, plan.new_origin_y);
    return true;
}
// ---------------------------------------------------------------------------
void World_SetBounds(World *world, Vector2d min_bound, Vector2d max_bound)
{
    if (!world)
        return;

    world->bounds = (Matrix2x2){min_bound, max_bound};
    world->bounds_valid = true;
}

// Recomputes the cached ROOT-space bounds from the world's frame; shared by create/basis-edit/drag paths.
// A root-level world uses the frame AABB in universe space exactly as before. A hosted world transforms the four
// corners of its grid rectangle through its composed local-to-root matrix, so its tunnel must already be bound.
void World_RefreshBoundsFromFrame(World *world)
{
    if (!world)
        return;

    if (!ParentIfNested(world))
    {
        Matrix2x2 world_bounds = Frame_CalcAABB_InParent(&world->grid_space.space.frame);
        World_SetBounds(world, world_bounds.col1, world_bounds.col2);
        return;
    }

    const Space2d *space = &world->grid_space.space;
    float x0 = space->grid_origin.x;
    float y0 = space->grid_origin.y;
    float x1 = x0 + (float)space->columns;
    float y1 = y0 + (float)space->rows;
    Vector2d corners[4] = {
        TransformCoordinates(world->tunnel.source_to_dest_mtx, (Vector2d){x0, y0}),
        TransformCoordinates(world->tunnel.source_to_dest_mtx, (Vector2d){x1, y0}),
        TransformCoordinates(world->tunnel.source_to_dest_mtx, (Vector2d){x1, y1}),
        TransformCoordinates(world->tunnel.source_to_dest_mtx, (Vector2d){x0, y1})};
    Matrix2x2 world_bounds = AABB2d_FromPoints(corners, 4);
    World_SetBounds(world, world_bounds.col1, world_bounds.col2);
}

// ---------------------------------------------------------------------------
// Hierarchy queries. The parent link is the world body's parent_id (the root keeps INVALID_ENTITY_ID).

// Parent of a nested world (the root id for a root-level world); INVALID_ENTITY_ID for the root or an unknown id.
EntityId Universe_GetWorldParentId(const Universe *u, EntityId world_id)
{
    const World *world = (u && !Universe_IsRootWorldId(u, world_id)) ? LookupWorld(u, world_id) : NULL;
    return world ? world->grid_space.object.parent_id : INVALID_ENTITY_ID;
}

// Count parent hops from `world_id` to the root. The hop cap turns a corrupt (cyclic) chain into -1 instead of a hang.
int Universe_GetDepth(const Universe *u, EntityId world_id)
{
    if (!u)
    {
        return -1;
    }
    EntityId current = world_id;
    for (int depth = 0; depth <= UNIVERSE_MAX_WORLD_DEPTH + 1; depth++)
    {
        if (Universe_IsRootWorldId(u, current))
        {
            return depth;
        }
        const World *world = LookupWorld(u, current);
        if (!world)
        {
            return -1;
        }
        current = world->grid_space.object.parent_id;
    }
    return -1;
}

// Snapshot the ids of the worlds hosted directly in `parent_id`, in array (= draw) order. Ids rather than pointers so a
// caller that deletes or promotes while iterating is not broken by array compaction.
int Universe_GetChildIds(const Universe *u, EntityId parent_id, EntityId *out_ids, int capacity)
{
    int count = 0;
    for (int i = 0; u && out_ids && parent_id != INVALID_ENTITY_ID && i < u->world_count && count < capacity; i++)
    {
        if (u->worlds[i].base.grid_space.object.parent_id == parent_id)
        {
            out_ids[count++] = u->worlds[i].base.grid_space.object.id;
        }
    }
    return count;
}

// Append the subtree under `parent_id` in pre-order (each world, then its descendants). `hops` bounds the recursion.
static int AppendDrawOrder(const Universe *u, EntityId parent_id, EntityId *out_ids, int count, int capacity, int hops)
{
    if (hops > UNIVERSE_MAX_WORLD_DEPTH)
    {
        return count;
    }
    for (int i = 0; i < u->world_count && count < capacity; i++)
    {
        if (u->worlds[i].base.grid_space.object.parent_id == parent_id)
        {
            EntityId id = u->worlds[i].base.grid_space.object.id;
            out_ids[count++] = id;
            count = AppendDrawOrder(u, id, out_ids, count, capacity, hops + 1);
        }
    }
    return count;
}

// Draw order of every nested world: pre-order depth-first from the root, siblings in array order. For a universe with
// no hosted worlds this is exactly array order.
int Universe_GetDrawOrder(const Universe *u, EntityId *out_ids, int capacity)
{
    if (!u || !out_ids || capacity <= 0)
    {
        return 0;
    }
    return AppendDrawOrder(u, u->root_world.base.grid_space.object.id, out_ids, 0, capacity, 0);
}

// Rebind one world, then recurse into its children (parents are always bound before their children). `hops` bounds
// the recursion so a corrupt chain cannot recurse forever.
static void RebindSubtreeRecursive(Universe *u, World *world, bool is_root, int hops)
{
    World_BindTunnel(world, &u->camera);
    if (!is_root)
    {
        World_RefreshBoundsFromFrame(world);
    }
    if (hops > UNIVERSE_MAX_WORLD_DEPTH)
    {
        return;
    }

    EntityId children[UNIVERSE_MAX_WORLDS];
    int child_count = Universe_GetChildIds(u, world->grid_space.object.id, children, UNIVERSE_MAX_WORLDS);
    for (int i = 0; i < child_count; i++)
    {
        World *child = Universe_GetWorldById(u, children[i]);
        if (child)
        {
            RebindSubtreeRecursive(u, child, false, hops + 1);
        }
    }
}

// Rebind a world and every descendant, parents first, via a tree walk (never array order). Every code path that edits a
// frame, or reorders the world array, calls this so no composed matrix or root-space bound is left stale.
void Universe_RebindSubtree(Universe *u, EntityId world_id)
{
    World *world = u ? Universe_GetWorldById(u, world_id) : NULL;
    if (world)
    {
        RebindSubtreeRecursive(u, world, world == &u->root_world.base, 0);
    }
}

// Effective pause: the world's own mode, or any NON-ROOT ancestor's. The root is skipped because its mode is never
// set and reads as PAUSED, which would otherwise stop every world.
bool Universe_IsWorldPaused(const Universe *u, const World *world)
{
    (void)u; // The ancestor chain is reached through world->universe.
    if (!world)
    {
        return true;
    }
    if (world->mode == PAUSED)
    {
        return true;
    }
    const World *ancestor = ParentIfNested(world);
    for (int hops = 0; ancestor && hops <= UNIVERSE_MAX_WORLD_DEPTH; hops++)
    {
        if (ancestor->mode == PAUSED)
        {
            return true;
        }
        ancestor = ParentIfNested(ancestor);
    }
    return false;
}

// True when the world and every nested ancestor above it carry WORLD_FLAG_VISIBLE, so hiding a world also hides the
// worlds hosted inside it (the same ancestor walk as Universe_IsWorldPaused). The root world is not an ancestor here:
// ParentIfNested stops below it.
bool Universe_IsWorldVisible(const Universe *u, const World *world)
{
    (void)u; // The ancestor chain is reached through world->universe.
    if (!world)
    {
        return false;
    }
    const World *current = world;
    for (int hops = 0; current && hops <= UNIVERSE_MAX_WORLD_DEPTH; hops++)
    {
        if (!(current->flags & WORLD_FLAG_VISIBLE))
        {
            return false;
        }
        current = ParentIfNested(current);
    }
    return true;
}

// The render style a world is drawn with: its own style id when it has one, else the nearest ancestor's, else 0 (inherit),
// which the renderer treats as the global style. Same ancestor walk as Universe_IsWorldVisible.
int Universe_ResolveWorldStyle(const Universe *u, const World *world)
{
    (void)u; // The ancestor chain is reached through world->universe.
    const World *current = world;
    for (int hops = 0; current && hops <= UNIVERSE_MAX_WORLD_DEPTH; hops++)
    {
        if (current->style_id != 0)
        {
            return current->style_id;
        }
        current = ParentIfNested(current);
    }
    return 0;
}

// Move a ROOT-LEVEL world by writing its origin in universe space, then rebind its whole subtree. A hosted world is
// refused: it moves only through Universe_ReparentWorld (drag release).
bool Universe_SetWorldOrigin(Universe *u, EntityId world_id, Vector2d origin_in_parent)
{
    World *world = u ? Universe_GetWorldById(u, world_id) : NULL;
    if (!world || world == &u->root_world.base || ParentIfNested(world) || !isfinite(origin_in_parent.x) ||
        !isfinite(origin_in_parent.y))
    {
        return false;
    }

    world->grid_space.space.frame.origin_in_parent = origin_in_parent;
    world->uni_coords_center = origin_in_parent;
    Universe_RebindSubtree(u, world_id);
    return true;
}

// ---------------------------------------------------------------------------
// True when the root-space point lies inside the world's grid rectangle, tested in the world's OWN local space with the
// true inverse of its composed local-to-root matrix. Exact for any (sheared, scaled, rotated) basis at any depth.
bool Universe_WorldContainsRootPoint(const World *world, Vector2d root_point, Vector2d *out_local)
{
    if (!world)
    {
        return false;
    }

    Vector2d local = TransformCoordinates(world->tunnel.dest_to_source_mtx, root_point);
    if (out_local)
    {
        *out_local = local;
    }

    const Space2d *space = &world->grid_space.space;
    float x0 = space->grid_origin.x;
    float y0 = space->grid_origin.y;
    // Half-open: minimum edge inclusive, maximum edge exclusive (matches how abutting worlds were already treated).
    return local.x >= x0 && local.y >= y0 &&
           local.x < x0 + (float)space->columns && local.y < y0 + (float)space->rows;
}

// Deepest-first search below `parent_id`: among the worlds hosted there the last array match wins (it draws on top),
// then the search descends into that world's own children. Returns INVALID_ENTITY_ID when nothing below contains the point.
// A candidate whose id equals `exclude_id` is skipped, which also hides its whole subtree (it is only reachable through it).
static EntityId FindDeepestWorldBelow(const Universe *u, EntityId parent_id, Vector2d root_point, int hops,
                                      EntityId exclude_id)
{
    const World *hit = NULL;
    for (int i = 0; i < u->world_count; i++)
    {
        const World *candidate = &u->worlds[i].base;
        if (candidate->grid_space.object.parent_id == parent_id && candidate->grid_space.object.id != exclude_id &&
            Universe_WorldContainsRootPoint(candidate, root_point, NULL))
        {
            hit = candidate;
        }
    }
    if (!hit)
    {
        return INVALID_ENTITY_ID;
    }

    EntityId hit_id = hit->grid_space.object.id;
    if (hops >= UNIVERSE_MAX_WORLD_DEPTH)
    {
        return hit_id;
    }
    EntityId deeper = FindDeepestWorldBelow(u, hit_id, root_point, hops + 1, exclude_id);
    return (deeper != INVALID_ENTITY_ID) ? deeper : hit_id;
}

// Find the deepest nested world under a universe-space point and return its id; INVALID_ENTITY_ID when no nested world
// is hit. The root world is never returned (callers decide whether "none" falls back to the root).
EntityId Universe_FindWorldAt(const Universe *u, Vector2d universe_point)
{
    if (u == NULL || u->world_count <= 0)
    {
        return INVALID_ENTITY_ID;
    }
    return FindDeepestWorldBelow(u, u->root_world.base.grid_space.object.id, universe_point, 1, INVALID_ENTITY_ID);
}

// ---------------------------------------------------------------------------
// Drag-to-nest. One placement rule (PlanReparent) serves the release, the ghost preview and the command handler.

// Height of the subtree under `world_id`: 0 for a leaf, else 1 + the tallest child subtree. `hops` bounds the recursion.
static int SubtreeHeight(const Universe *u, EntityId world_id, int hops)
{
    if (hops > UNIVERSE_MAX_WORLD_DEPTH)
    {
        return 0;
    }
    EntityId children[UNIVERSE_MAX_WORLDS];
    int child_count = Universe_GetChildIds(u, world_id, children, UNIVERSE_MAX_WORLDS);
    int height = 0;
    for (int i = 0; i < child_count; i++)
    {
        int child_height = 1 + SubtreeHeight(u, children[i], hops + 1);
        height = (child_height > height) ? child_height : height;
    }
    return height;
}

// The only placement rule for moving `world_id` under `new_parent_id` (the root id or a world id). `world_to_root` is
// where the world's local space should land in root space. On success writes the frame to store (basis and origin in the
// new parent's units, local extents kept). A root parent is exempt from the lattice policy, so the frame is exact. A
// hosted parent takes the nearest valid whole-cell origin: ring r = 0..HOSTED_DROP_SEARCH_RADIUS (Chebyshev) around the
// rounded origin, dy outer and dx inner both ascending, the candidate nearest the exact origin wins (the first on a tie),
// and the first ring with any valid candidate ends the search. Const over the universe: nothing is changed.
static bool PlanReparent(const Universe *u, EntityId world_id, EntityId new_parent_id, Matrix3x3 world_to_root,
                         Frame2d *out_frame)
{
    const World *world = (u && !Universe_IsRootWorldId(u, world_id)) ? LookupWorld(u, world_id) : NULL;
    const World *host = u ? LookupWorld(u, new_parent_id) : NULL;
    if (!world || !host)
    {
        return false;
    }

    // Nesting with 3D worlds (either way) is not supported yet: a 3D world stays at the root and hosts nothing.
    if (!Universe_IsRootWorldId(u, new_parent_id) && (world->kind == WORLD_KIND_3D || host->kind == WORLD_KIND_3D))
    {
        return false;
    }

    // Depth cap, counting the whole subtree that travels with the world.
    int host_depth = Universe_GetDepth(u, new_parent_id);
    if (host_depth < 0 || host_depth + 1 + SubtreeHeight(u, world_id, 0) > UNIVERSE_MAX_WORLD_DEPTH)
    {
        return false;
    }

    // Cycle guard: the world must not be the new parent or one of its ancestors.
    EntityId ancestor = new_parent_id;
    for (int hop = 0; ancestor != INVALID_ENTITY_ID && hop <= UNIVERSE_MAX_WORLD_DEPTH + 1; hop++)
    {
        if (ancestor == world_id)
        {
            return false;
        }
        ancestor = Universe_GetWorldParentId(u, ancestor);
    }

    // Placement relative to the new parent: inverse(parent local-to-root) x world local-to-root.
    bool root_parent = Universe_IsRootWorldId(u, new_parent_id);
    Matrix3x3 rel = root_parent ? world_to_root : MatrixMultiply_3x3_3x3(host->tunnel.dest_to_source_mtx, world_to_root);
    if (!isfinite(rel.col1.x) || !isfinite(rel.col1.y) || !isfinite(rel.col2.x) || !isfinite(rel.col2.y) ||
        !isfinite(rel.col3.x) || !isfinite(rel.col3.y))
    {
        return false;
    }
    Frame2d frame = world->grid_space.space.frame;
    frame.basis.u = (Vector2d){rel.col1.x, rel.col1.y};
    frame.basis.v = (Vector2d){rel.col2.x, rel.col2.y};
    frame.origin_in_parent = (Vector2d){rel.col3.x, rel.col3.y};
    if (root_parent)
    {
        *out_frame = frame;
        return true;
    }

    // Hosted parent: snap the basis (a rotation or bad scale can never work), then search for the closest valid origin.
    Vector2d exact = frame.origin_in_parent;
    FootprintFault fault = FOOTPRINT_OK;
    frame.origin_in_parent = (Vector2d){roundf(exact.x), roundf(exact.y)};
    if (!SnapHostedFrame(&frame, &fault))
    {
        return false;
    }
    const Space2d *space = &world->grid_space.space;
    HostedProposal proposal = {.world_id = world_id, .parent_id = new_parent_id, .frame = frame,
                               .gx0 = (int)space->grid_origin.x, .gy0 = (int)space->grid_origin.y,
                               .cols = space->columns, .rows = space->rows};
    Vector2d rounded = frame.origin_in_parent;
    for (int ring = 0; ring <= HOSTED_DROP_SEARCH_RADIUS; ring++)
    {
        bool found = false;
        float best_distance = 0.0f;
        for (int dy = -ring; dy <= ring; dy++)
        {
            for (int dx = -ring; dx <= ring; dx++)
            {
                if (abs(dx) != ring && abs(dy) != ring)
                {
                    continue; // Interior of the ring: already tried by a smaller ring.
                }
                proposal.frame.origin_in_parent = (Vector2d){rounded.x + (float)dx, rounded.y + (float)dy};
                float off_x = proposal.frame.origin_in_parent.x - exact.x;
                float off_y = proposal.frame.origin_in_parent.y - exact.y;
                float distance = off_x * off_x + off_y * off_y;
                if ((!found || distance < best_distance) &&
                    Universe_ValidateHostedPlacement(u, &proposal, true, INVALID_ENTITY_ID, &fault))
                {
                    found = true;
                    best_distance = distance;
                    frame.origin_in_parent = proposal.frame.origin_in_parent;
                }
            }
        }
        if (found)
        {
            *out_frame = frame;
            return true;
        }
    }
    return false;
}

// Resolve a world drag release (or its ghost) to ONE drop: the host is the deepest world under the pointer with the
// dragged world's subtree excluded (the root when none), the drop matrix is the world's current local-to-root matrix
// (shifted by the drag delta only for a hosted world, since a root-level world already follows the pointer live), and
// the placement comes from PlanReparent. On success the matrix is the LANDING matrix; on failure it stays the drop matrix.
bool Universe_ResolveWorldDrop(const Universe *u, EntityId world_id, Vector2d pointer_root, Vector2d drag_delta_root,
                               EntityId *out_parent_id, Matrix3x3 *out_world_to_root)
{
    *out_parent_id = Universe_GetRootWorldId(u);
    const World *world = (u && !Universe_IsRootWorldId(u, world_id)) ? LookupWorld(u, world_id) : NULL;
    if (!world)
    {
        return false;
    }

    EntityId host_id = FindDeepestWorldBelow(u, *out_parent_id, pointer_root, 1, world_id);
    if (host_id != INVALID_ENTITY_ID)
    {
        *out_parent_id = host_id;
    }

    Matrix3x3 drop = world->tunnel.source_to_dest_mtx;
    if (ParentIfNested(world))
    {
        drop.col3.x += drag_delta_root.x;
        drop.col3.y += drag_delta_root.y;
    }
    *out_world_to_root = drop;

    Frame2d frame;
    if (!PlanReparent(u, world_id, *out_parent_id, drop, &frame))
    {
        return false;
    }
    const World *host = LookupWorld(u, *out_parent_id);
    Matrix3x3 landing = MtxTransform_GetLocalToParent(frame);
    *out_world_to_root = Universe_IsRootWorldId(u, *out_parent_id) ? landing
                                                                   : MatrixMultiply_3x3_3x3(host->tunnel.source_to_dest_mtx, landing);
    return true;
}

// Move a nested world (with its subtree) under `new_parent_id`. The placement is re-planned here, so this is
// authoritative whatever the preview showed; a refusal changes nothing. The old host's footprint is restored (tiles reset
// to 0, as a delete does), the frame and parent link are written, the new host's footprint is carved, then the subtree
// is rebound. Array order is untouched, so draw order follows the tree.
bool Universe_ReparentWorld(Universe *u, EntityId world_id, EntityId new_parent_id, Matrix3x3 world_to_root)
{
    World *world = u ? Universe_GetWorldById(u, world_id) : NULL;
    Frame2d frame;
    if (!world || world == &u->root_world.base || !PlanReparent(u, world_id, new_parent_id, world_to_root, &frame))
    {
        return false;
    }

    World *old_host = ParentIfNested(world);
    if (old_host)
    {
        LatticeRect old_rect = HostedRectOfWorld(world);
        ApplyFootprintChange(old_host, &old_rect, true, NULL, false, true);
    }

    world->grid_space.space.frame = frame;
    world->uni_coords_center = frame.origin_in_parent;
    world->grid_space.object.parent_id = new_parent_id;

    World *new_host = ParentIfNested(world);
    if (new_host)
    {
        LatticeRect new_rect = HostedRectOfWorld(world);
        ApplyFootprintChange(new_host, NULL, false, &new_rect, true, false);
    }

    Universe_RebindSubtree(u, world_id);
    return true;
}

Body2d *Universe_GetBody2d(const Universe *u, EntityId entity_id, EntityId *world_id_out)
{
    if (!u)
    {
        return NULL;
    }

    // Determine the world that owns the entity.
    EntityId world_id = EntityRegistry_GetEntityWorldId(entity_id);
    if (world_id == INVALID_ENTITY_ID)
    {
        return NULL;
    }

    // Retrieve the entity from the registry.
    Body2d *entity = EntityRegistry_GetEntity(entity_id);
    if (!entity)
    {
        return NULL;
    }

    if (world_id_out)
    {
        *world_id_out = world_id;
    }

    return entity;
}

// A live 2D body (Universe_GetBody2d), else a live 3D body (Universe_GetBody3d).
bool Universe_FindEntity(const Universe *u, EntityId entity_id, EntityId *world_id_out)
{
    if (!u)
    {
        return false;
    }
    if (Universe_GetBody2d(u, entity_id, world_id_out))
    {
        return true;
    }
    return Universe_GetBody3d(u, entity_id, world_id_out) != NULL;
}

// Confirm both entity identity and the world that currently owns the entity.
bool Universe_IsEntityOwnedByWorld(const Universe *u, const World *world, const Body2d *entity)
{
    if (!u || !world || !entity)
    {
        return false;
    }

    return EntityRegistry_GetEntityWorldId(entity->id) == world->grid_space.object.id &&
           EntityRegistry_GetEntity(entity->id) == entity;
}

// ---------------------------------------------------------------------------
int Universe_GetWorldCount(const Universe *u)
{
    return u->world_count;
}

World *Universe_GetWorld(Universe *u, int index)
{
    if (!u)
        return NULL;
    if (index < 0 || index >= u->world_count)
        return NULL;
    return &u->worlds[index].base;
}

// Resolve a stable world root ID to the current world-array address.
World *Universe_GetWorldById(Universe *u, EntityId world_id)
{
    if (!u || world_id == INVALID_ENTITY_ID)
    {
        return NULL;
    }

    if (u->root_world.base.grid_space.object.id == world_id)
    {
        return &u->root_world.base;
    }

    for (int world_index = 0; world_index < u->world_count; world_index++)
    {
        if (u->worlds[world_index].base.grid_space.object.id == world_id)
        {
            return &u->worlds[world_index].base;
        }
    }

    return NULL;
}

// The 2D container of world `world_id` (the root included), or NULL for an unknown id or a 3D world.
World2d *Universe_GetWorld2dById(Universe *u, EntityId world_id)
{
    return World_As2d(Universe_GetWorldById(u, world_id));
}
// The 3D container of world `world_id`, or NULL for an unknown id or a 2D world.
World3d *Universe_GetWorld3dById(Universe *u, EntityId world_id)
{
    return World_As3d(Universe_GetWorldById(u, world_id));
}
// Id of the universe's root world; stable for the process lifetime once Universe_Init has run.
EntityId Universe_GetRootWorldId(const Universe *u)
{
    return u ? u->root_world.base.grid_space.object.id : INVALID_ENTITY_ID;
}

// True only for a valid id that names the root world (INVALID_ENTITY_ID is never root).
bool Universe_IsRootWorldId(const Universe *u, EntityId id)
{
    return u && id != INVALID_ENTITY_ID && id == u->root_world.base.grid_space.object.id;
}

// Turn a loop index over the nested worlds into that world's stable id (INVALID_ENTITY_ID when out of range).
EntityId Universe_GetWorldIdByIndex(const Universe *u, int index)
{
    if (!u || index < 0 || index >= u->world_count)
    {
        return INVALID_ENTITY_ID;
    }
    return u->worlds[index].base.grid_space.object.id;
}

// Display ordinal only: the nested array index of a world id, or -1 for the root, unknown or invalid ids.
int Universe_GetWorldIndexById(const Universe *u, EntityId world_id)
{
    if (!u || world_id == INVALID_ENTITY_ID)
    {
        return -1;
    }

    for (int world_index = 0; world_index < u->world_count; world_index++)
    {
        if (u->worlds[world_index].base.grid_space.object.id == world_id)
        {
            return world_index;
        }
    }

    return -1;
}

