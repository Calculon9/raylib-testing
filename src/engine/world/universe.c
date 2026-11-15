/**********************************************************************************************
*
UNIVERSE MODULE
*
**********************************************************************************************/
#include "world/universe.h"
#include "world/world.h"
#include "world/world_internal.h"
#include "world/world_growth.h"
#include "editor/geometry_editor.h"
#include "system/systems.h"
#include "math/cvectors.h"
#include "math/affine_space_ops.h"
#include "common/common.h"
#include "camera/camera.h"
#include "entities/entity_registry.h"
#include "entities/health.h"

void DrawNewtonoids(LArray *newtonoids, Matrix3x3 space_to_pixel_mtx);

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
static World2d *LookupWorld(const Universe *u, EntityId world_id)
{
    return Universe_GetWorldById((Universe *)u, world_id);
}

// The hosting world of `world` when that is a NESTED world (not the root); NULL for the root and root-level worlds.
static World2d *ParentIfNested(const World2d *world)
{
    const Universe *u = world->universe;
    EntityId parent_id = world->grid_space.object.parent_id;
    if (!u || parent_id == INVALID_ENTITY_ID || Universe_IsRootWorldId(u, parent_id))
    {
        return NULL;
    }
    return LookupWorld(u, parent_id);
}

// Bind a world's tunnel to its persistent frame. source_to_dest_mtx is the LOCAL-TO-ROOT matrix: the parent's
// local-to-root composed with this world's own local-to-parent (the parent must already be bound). A root-level
// world has no nested parent, so its matrix is its own local-to-parent exactly as before nesting existed.
void BindWorldTunnel(World2d *world, Camera2d *camera)
{
    world->tunnel.source_frame = &world->grid_space.space.frame;
    world->tunnel.destination_frame = &camera->frame;
    Matrix3x3 local_to_parent = MtxTransform_GetLocalToParent(*world->tunnel.source_frame);
    const World2d *parent = ParentIfNested(world);
    // MatrixMultiply_3x3_3x3(A, B) applies B first, so the child's own mapping runs before the parent's.
    world->tunnel.source_to_dest_mtx = parent ? MatrixMultiply_3x3_3x3(parent->tunnel.source_to_dest_mtx, local_to_parent)
                                              : local_to_parent;
    world->tunnel.dest_to_source_mtx = MatrixInvert_3x3(world->tunnel.source_to_dest_mtx);
}

// Shared by Universe_Init/Universe_CreateWorld: bind temp tunnel pointers so CreateWorld can copy
// GridSpace2d, then rebind the tunnel to the world's persistent storage once it's copied in.
static bool CreateAndBindWorld(Universe *u, GridSpace2d space_g, float gravity, EntityId parent_world_id,
                               Frame2d *initial_destination_frame, World2d *out_world)
{
    out_world->tunnel.source_frame = &space_g.space.frame;
    out_world->tunnel.destination_frame = initial_destination_frame;

    if (!CreateWorld(space_g, gravity, u, parent_world_id, out_world))
    {
        return false;
    }

    BindWorldTunnel(out_world, &u->camera);
    return true;
}

static void PopulateStarterObjects(World2d *world, int requested_count)
{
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
            Newtonoid2d object = CreateNewtonoid2d_Symmetric(
                6, 0.2f, (ColourRgba){155, 0, 0, 255}, 1.0f,
                object_coords, velocity, ZERO_VECTOR_2D);
            Newtonoid_ConfigureMetadata(&object, ENTITY_ROLE_NEWTONOID,
                                         ENTITY_DEFAULT_COLLISION_ROLE_MASK,
                                         ENTITY_CAPABILITY_NONE,
                                         ENTITY_CONSTRAINT_NONE,
                                         ENTITY_STATUS_FLAG_ALIVE,
                                         (ColourRgba){155, 0, 0, 255},
                                         (ColourRgba){155, 0, 0, 255});
            bool overlaps_existing = false;
            Newtonoid2d *existing_objects = (Newtonoid2d *)world->objects.items;
            for (size_t existing_index = 0; existing_index < world->objects.count; existing_index++)
            {
                Newtonoid2d *existing = &existing_objects[existing_index];
                if ((existing->roles & ENTITY_ROLE_EFFECT) == 0 &&
                    CheckForCollision_AABB(object, *existing))
                {
                    overlaps_existing = true;
                    break;
                }
            }

            if (!overlaps_existing)
            {
                // Allocate the id and attach default health in one step; unwind if the add fails.
                if (EntityRegistry_AssignIdWithDefaultHealth(&object))
                {
                    if (AddObjectToWorld(world, &object, world->grid_space.object.id) != INVALID_ENTITY_ID)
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
        u->worlds[i].camera_marker_id = INVALID_ENTITY_ID;
        u->worlds[i].bounds_valid = false;
    }

    u->next_spawn = default_spawn;
    u->next_resolution = default_new_world_resolution;
    u->next_basis_u = (Vector2d){1.0f, 0.0f};
    u->next_basis_v = (Vector2d){0.0f, 1.0f};
    u->next_gravity = default_gravity;
    u->next_object_count = 0;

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
    if (!CreateAndBindWorld(u, root_space, 0.0f, INVALID_ENTITY_ID, &u->camera.frame, &u->root_world))
    {
        // A root without an id would read as "none" everywhere, so fail loudly.
        LOG_ERROR("Universe_Init: root world creation failed; world references will not resolve.\n");
    }
    // Pure container: not drawn as a grid, not selectable/draggable, not physics-ticked.
    u->root_world.flags = WORLD_FLAG_ACTIVE;
}

// ---------------------------------------------------------------------------
EntityId Universe_CreateWorld(Universe *u, ColourRgba fill_colour, ColourRgba line_colour, ColourRgba camera_marker_colour, Vector2d world_center_in_universe)
{
    if (u->world_count >= UNIVERSE_MAX_WORLDS)
    {
        LOG_WARN("Cannot create world: reached max world count (%d).\n", UNIVERSE_MAX_WORLDS);
        return INVALID_ENTITY_ID;
    }

    Vector2d requested_res = (u->next_resolution.x > 0.0f && u->next_resolution.y > 0.0f) ? u->next_resolution : (Vector2d){7.0f, 5.0f}; // sensible fallback

    Basis2d world_basis = ResolveFrameBasis_UserInput(u->next_basis_u, u->next_basis_v);
    u->next_basis_u = world_basis.u;
    u->next_basis_v = world_basis.v;

    GridSpace2d space_g = NewGridSpace2d(world_center_in_universe, requested_res, world_basis, fill_colour, line_colour);
    space_g.object.id = INVALID_ENTITY_ID;
    space_g.object.constraints = ENTITY_CONSTRAINT_NONE;
    space_g.object.status_flags = ENTITY_STATUS_FLAG_ALIVE;
    space_g.object.collision_role_mask = ENTITY_DEFAULT_COLLISION_ROLE_MASK;
    space_g.object.roles = ENTITY_ROLE_WALL;

    int new_index = u->world_count;
    World2d *new_world = &u->worlds[new_index];
    if (!CreateAndBindWorld(u, space_g, u->next_gravity, INVALID_ENTITY_ID, u->camera.tunnel.source_frame, new_world))
    {
        LOG_ERROR("Cannot create world: world initialization failed.\n");
        return INVALID_ENTITY_ID;
    }

    // Sync the world's frame origin to its anchored logical position in the universe
    new_world->grid_space.space.frame.origin_in_parent = world_center_in_universe;
    new_world->uni_coords_center = world_center_in_universe;

    World_RefreshBoundsFromFrame(new_world);

    // Advance the default spawn so the next world is offset by default.
    u->next_spawn = VectorSum_2d(u->next_spawn, u->spawn_step);

    // Place marker in world-local space; world placement is applied by world transforms.
    Vector2d cam_local_coords = {0.5f, 0.5f};
    Newtonoid2d cam = CreateNewtonoid2d_Symmetric(24, 0.45f, camera_marker_colour, 1.0f,
                                                  cam_local_coords, ZERO_VECTOR_2D, ZERO_VECTOR_2D);

    // Camera markers are visual-only entities and therefore do not participate in collisions.
    Newtonoid_ConfigureMetadata(&cam, ENTITY_ROLE_CAMERA | ENTITY_ROLE_EFFECT, ENTITY_ROLE_NONE,
                                ENTITY_CAPABILITY_NONE, ENTITY_CONSTRAINT_NONE,
                                ENTITY_STATUS_FLAG_ALIVE, camera_marker_colour,
                                camera_marker_colour);
    new_world->camera_marker_id = AddObjectToWorld(new_world, &cam, new_world->grid_space.object.id);

    // Populate the new world with randomly placed starter objects.
    PopulateStarterObjects(new_world, u->next_object_count);

    u->world_count++;

    LOG_INFO("Universe_CreateWorld -> world #%u universe_pos=(%.1f,%.1f) res=(%.0fx%.0f)\n", (unsigned)EntityId_GetSlotIndex(new_world->grid_space.object.id),
             new_world->grid_space.space.frame.origin_in_parent.x, new_world->grid_space.space.frame.origin_in_parent.y,
             requested_res.x, requested_res.y);

    return new_world->grid_space.object.id;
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
        if (u->worlds[world_index].grid_space.object.id == world_id)
        {
            index = world_index;
            break;
        }
    }
    if (index < 0)
    {
        return false;
    }

    DestroyWorld(&u->worlds[index]);

    // Compact the world array by shifting all worlds after the deleted one down by one slot.
    int last_world_index = u->world_count - 1;
    for (int world_index = index; world_index < last_world_index; world_index++)
    {
        u->worlds[world_index] = u->worlds[world_index + 1];
    }
    MemorySet(&u->worlds[last_world_index], 0, sizeof(u->worlds[last_world_index]));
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
    World2d *world = Universe_GetWorldById(u, world_id);
    if (!world || world == &u->root_world)
    {
        return false;
    }

    Basis2d normalised_basis;
    if (!Basis2d_NormaliseAndValidate((Basis2d){basis_u, basis_v}, &normalised_basis))
    {
        return false;
    }

    world->grid_space.space.frame.basis = normalised_basis;
    RebuildSpaceCells(&world->grid_space.space);

    // A basis edit moves the world's composed matrix, so every descendant is rebound too.
    Universe_RebindSubtree(u, world_id);
    RefreshWorldSpatialMap(world);
    return true;
}

// Transform the lattice rectangle [x0,x1) x [y0,y1) of a world's grid into universe space as a quad
// (corner order is irrelevant to the separating-axis test, only that it traces the perimeter).
static void Universe_LatticeRectToQuad(const World2d *world, int x0, int y0, int x1, int y1, Vector2d out_quad[4])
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
    const World2d *world = NULL;
    for (int i = 0; u && i < u->world_count; i++)
    {
        if (u->worlds[i].grid_space.object.id == world_id)
        {
            world = &u->worlds[i];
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
        if (&u->worlds[i] == world ||
            u->worlds[i].grid_space.object.parent_id != world->grid_space.object.parent_id)
        {
            continue;
        }
        const Space2d *other = &u->worlds[i].grid_space.space;
        int ox = (int)other->grid_origin.x;
        int oy = (int)other->grid_origin.y;
        Vector2d other_quad[4];
        Universe_LatticeRectToQuad(&u->worlds[i], ox, oy, ox + other->columns, oy + other->rows, other_quad);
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
    World2d *world = Universe_GetWorldById(u, world_id);
    if (!world || world == &u->root_world)
    {
        LOG_WARN("World growth refused: invalid or root world #%u (the root world is never grown).\n", (unsigned)EntityId_GetSlotIndex(world_id));
        return WORLD_GROWTH_INVALID_WORLD;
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
    RefreshWorldSpatialMap(world);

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
    World2d *world = Universe_GetWorldById(u, world_id);
    if (!world || world == &u->root_world)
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
    const Newtonoid2d *objects = (const Newtonoid2d *)world->objects.items;
    for (size_t i = 0; objects && i < world->objects.count; i++)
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

    GridGrowthPlan plan;
    if (WorldGrowth_PlanToRect(space->columns, space->rows, origin_x, origin_y, x0, y0, x1, y1,
                               MAX_WORLD_GRID_DIMENSION, &plan) != GROWTH_OK)
    {
        return false; // Entities pinned the box to the full grid, or the plan was invalid: nothing to do.
    }

    if (!Space_ResizeCells(space, &plan))
    {
        return false; // Space_ResizeCells already logged; the world is untouched and simply stays larger.
    }

    // Same refresh sequence as growth: origin_in_parent and the basis are untouched, so the world does not move.
    Universe_RebindSubtree(u, world_id);
    RefreshWorldSpatialMap(world);

    LOG_INFO("World #%u trimmed: %dx%d origin (%d,%d) -> %dx%d origin (%d,%d)\n", (unsigned)EntityId_GetSlotIndex(world_id),
             plan.old_columns, plan.old_rows, plan.old_origin_x, plan.old_origin_y,
             plan.new_columns, plan.new_rows, plan.new_origin_x, plan.new_origin_y);
    return true;
}
// ---------------------------------------------------------------------------
void World_SetBounds(World2d *world, Vector2d min_bound, Vector2d max_bound)
{
    if (!world)
        return;

    world->bounds = (Matrix2x2){min_bound, max_bound};
    world->bounds_valid = true;
}

// Recomputes the cached ROOT-space bounds from the world's frame; shared by create/basis-edit/drag paths.
// A root-level world uses the frame AABB in universe space exactly as before. A hosted world transforms the four
// corners of its grid rectangle through its composed local-to-root matrix, so its tunnel must already be bound.
void World_RefreshBoundsFromFrame(World2d *world)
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
    const World2d *world = (u && !Universe_IsRootWorldId(u, world_id)) ? LookupWorld(u, world_id) : NULL;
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
        const World2d *world = LookupWorld(u, current);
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
        if (u->worlds[i].grid_space.object.parent_id == parent_id)
        {
            out_ids[count++] = u->worlds[i].grid_space.object.id;
        }
    }
    return count;
}

// True when any world is hosted directly in `world_id` (a plain scan; no allocation).
bool Universe_HasChildren(const Universe *u, EntityId world_id)
{
    for (int i = 0; u && world_id != INVALID_ENTITY_ID && i < u->world_count; i++)
    {
        if (u->worlds[i].grid_space.object.parent_id == world_id)
        {
            return true;
        }
    }
    return false;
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
        if (u->worlds[i].grid_space.object.parent_id == parent_id)
        {
            EntityId id = u->worlds[i].grid_space.object.id;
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
    return AppendDrawOrder(u, u->root_world.grid_space.object.id, out_ids, 0, capacity, 0);
}

// Rebind one world, then recurse into its children (parents are always bound before their children). `hops` bounds
// the recursion so a corrupt chain cannot recurse forever.
static void RebindSubtreeRecursive(Universe *u, World2d *world, bool is_root, int hops)
{
    BindWorldTunnel(world, &u->camera);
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
        World2d *child = Universe_GetWorldById(u, children[i]);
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
    World2d *world = u ? Universe_GetWorldById(u, world_id) : NULL;
    if (world)
    {
        RebindSubtreeRecursive(u, world, world == &u->root_world, 0);
    }
}

// Carry a root-space point into the local space of the world's PARENT. A root-level world's parent frame is universe
// space itself, so the point is returned unchanged (bit-identical to pre-nesting behaviour).
Vector2d Universe_ParentLocalFromRoot(const Universe *u, EntityId world_id, Vector2d root_point)
{
    const World2d *world = u ? LookupWorld(u, world_id) : NULL;
    const World2d *parent = world ? ParentIfNested(world) : NULL;
    return parent ? TransformCoordinates(parent->tunnel.dest_to_source_mtx, root_point) : root_point;
}

// Effective pause: the world's own mode, or any NON-ROOT ancestor's. The root is skipped because its mode is never
// set and reads as PAUSED, which would otherwise stop every world.
bool Universe_IsWorldPaused(const Universe *u, const World2d *world)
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
    const World2d *ancestor = ParentIfNested(world);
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

// Move a nested world by writing its origin in the parent's local lattice units, then rebind its whole subtree.
bool Universe_SetWorldOrigin(Universe *u, EntityId world_id, Vector2d origin_in_parent)
{
    World2d *world = u ? Universe_GetWorldById(u, world_id) : NULL;
    if (!world || world == &u->root_world || !isfinite(origin_in_parent.x) || !isfinite(origin_in_parent.y))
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
bool Universe_WorldContainsRootPoint(const World2d *world, Vector2d root_point, Vector2d *out_local)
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
static EntityId FindDeepestWorldBelow(const Universe *u, EntityId parent_id, Vector2d root_point, int hops)
{
    const World2d *hit = NULL;
    for (int i = 0; i < u->world_count; i++)
    {
        const World2d *candidate = &u->worlds[i];
        if (candidate->grid_space.object.parent_id == parent_id &&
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
    EntityId deeper = FindDeepestWorldBelow(u, hit_id, root_point, hops + 1);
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
    return FindDeepestWorldBelow(u, u->root_world.grid_space.object.id, universe_point, 1);
}

Newtonoid2d *Universe_GetEntityByID(const Universe *u, EntityId entity_id, EntityId *world_id_out)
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
    Newtonoid2d *entity = EntityRegistry_GetEntity(entity_id);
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

// Confirm both entity identity and the world that currently owns the entity.
bool Universe_IsEntityOwnedByWorld(const Universe *u, const World2d *world, const Newtonoid2d *entity)
{
    if (!u || !world || !entity)
    {
        return false;
    }

    return EntityRegistry_GetEntityWorldId(entity->id) == world->grid_space.object.id &&
           EntityRegistry_GetEntity(entity->id) == entity;
}

// ---------------------------------------------------------------------------
void Universe_Draw(Universe *u)
{
    // Root world's local space is universe space, so the universe->pixel matrix applies directly.
    Matrix3x3 universe_to_pixel_mtx = ResolveWorldToPixelMatrix(&u->root_world, &u->camera);
    DrawNewtonoids(&u->root_world.objects, universe_to_pixel_mtx);
    GeometryEditor_DrawHandles(&u->root_world, &u->camera);

    // Depth-first order draws each parent before the worlds it hosts, so a child is never hidden behind its parent
    // regardless of array order. Without hosted worlds this is exactly array order.
    EntityId draw_order[UNIVERSE_MAX_WORLDS];
    int draw_count = Universe_GetDrawOrder(u, draw_order, UNIVERSE_MAX_WORLDS);
    for (int i = 0; i < draw_count; i++)
    {
        World2d *w = Universe_GetWorldById(u, draw_order[i]);
        if (w)
        {
            DrawWorldRegion(w, &u->camera);
        }
    }
}

// ---------------------------------------------------------------------------
int Universe_GetWorldCount(const Universe *u)
{
    return u->world_count;
}

World2d *Universe_GetWorld(Universe *u, int index)
{
    if (!u)
        return NULL;
    if (index < 0 || index >= u->world_count)
        return NULL;
    return &u->worlds[index];
}

// Resolve a stable world root ID to the current world-array address.
World2d *Universe_GetWorldById(Universe *u, EntityId world_id)
{
    if (!u || world_id == INVALID_ENTITY_ID)
    {
        return NULL;
    }

    if (u->root_world.grid_space.object.id == world_id)
    {
        return &u->root_world;
    }

    for (int world_index = 0; world_index < u->world_count; world_index++)
    {
        if (u->worlds[world_index].grid_space.object.id == world_id)
        {
            return &u->worlds[world_index];
        }
    }

    return NULL;
}

// Id of the universe's root world; stable for the process lifetime once Universe_Init has run.
EntityId Universe_GetRootWorldId(const Universe *u)
{
    return u ? u->root_world.grid_space.object.id : INVALID_ENTITY_ID;
}

// True only for a valid id that names the root world (INVALID_ENTITY_ID is never root).
bool Universe_IsRootWorldId(const Universe *u, EntityId id)
{
    return u && id != INVALID_ENTITY_ID && id == u->root_world.grid_space.object.id;
}

// Turn a loop index over the nested worlds into that world's stable id (INVALID_ENTITY_ID when out of range).
EntityId Universe_GetWorldIdByIndex(const Universe *u, int index)
{
    if (!u || index < 0 || index >= u->world_count)
    {
        return INVALID_ENTITY_ID;
    }
    return u->worlds[index].grid_space.object.id;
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
        if (u->worlds[world_index].grid_space.object.id == world_id)
        {
            return world_index;
        }
    }

    return -1;
}

// ---------------------------------------------------------------------------
Camera2d *Universe_GetCamera(Universe *u)
{
    return &u->camera;
}
