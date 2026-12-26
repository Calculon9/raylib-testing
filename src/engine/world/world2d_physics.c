/**********************************************************************************************
 *
 * WORLD PHYSICS
 *
 **********************************************************************************************/

#include "world/world2d_internal.h"
#include "system/entities/damage_system.h"
#include "entities/entity_registry.h"
#include "system/entities/portal_system.h"
#include "system/entities/gear_system.h" // GearSystem_AreMeshed: meshed gears skip contact
#include "world/entity_gizmos.h" // IsGizmoEnabled(GIZMO_COLLISIONS): gates collision-marker creation
#include "world/collision_pair_key.h"
#include "world/container_correction.h"
#include "world/contact_point.h"
#include "entities/matter.h"     // MatterComponent (a matter entity's cells, which it collides by)
#include "physics/matter_grid.h" // MatterGrid_ChunkBoxes (the cells' collision boxes)

// Apply a local basis to a vector using the project's standard basis-apply idiom
// (the same maths as Body2d_TransformVertices / Frame_TransformPoint_ToParent):
// result = u * v.x + v * v.y. Used to warp an entity's motion vectors through a
// cell's local warp_basis.
static inline Vector2d WarpApplyBasis(Basis2d basis, Vector2d v)
{
    return VectorSum_2d(VectorScale_2d(basis.u, v.x), VectorScale_2d(basis.v, v.y));
}

// Return true when the given basis is the identity basis, so inert cells can be
// skipped cheaply. Exact float comparison is valid because identity cells are
// written with the IDENTITY_BASIS_2D literal at the fresh-build site.
static inline bool WarpIsIdentity(Basis2d b)
{
    return b.u.x == 1.0f && b.u.y == 0.0f && b.v.x == 0.0f && b.v.y == 1.0f;
}

// Find the scalar projection interval of a polygon onto an axis. SAT reduces
// each 2D shape to this 1D interval using projection = vertex dot unit_axis.
static void FindMinMaxProjection(Vector2d *vertices, size_t count, Vector2d axis, float *out_min, float *out_max)
{
    *out_min = INFINITY;
    *out_max = -INFINITY;

    for (size_t i = 0; i < count; i++)
    {
        float proj = VectorDot_2d(vertices[i], axis);
        if (proj < *out_min)
            *out_min = proj;
        if (proj > *out_max)
            *out_max = proj;
    }
}

// Calculate interval overlap as min(max_a, max_b) - max(min_a, min_b).
// A non-positive result is a separating gap (or only a touching boundary).
static float CalculateOverlap(float a_min, float a_max, float b_min, float b_max)
{
    return (a_max < b_max ? a_max : b_max) - (a_min > b_min ? a_min : b_min);
}

// Find the vertex furthest along one side of an axis. The selected extreme is
// used as the contact point for debug markers.
Vector2d FindDeepestVertex(Vector2d *vertices, size_t count, Vector2d axis, bool find_minimum)
{
    Vector2d deepest = vertices[0];
    float extreme_proj = VectorDot_2d(vertices[0], axis);

    for (size_t i = 1; i < count; i++)
    {
        float proj = VectorDot_2d(vertices[i], axis);
        if ((find_minimum && proj < extreme_proj) || (!find_minimum && proj > extreme_proj))
        {
            extreme_proj = proj;
            deepest = vertices[i];
        }
    }

    return deepest;
}

// One entity's collider pieces in world space, gathered once so every piece pair reuses them.
typedef struct WorldPieces
{
    int count;
    int point_counts[COLLIDER2D_MAX_PIECES];
    Matrix2x2 bounds[COLLIDER2D_MAX_PIECES];                                    // Tight world AABB of each piece (cheap reject)
    Vector2d points[COLLIDER2D_MAX_PIECES][COLLIDER2D_MAX_PIECE_POINTS];        // Each piece's world corners (convex, CCW)
} WorldPieces;
// Fill `out` with every usable (3+ corner) piece of the entity in world space. Returns the piece count.
static int GatherWorldPieces(const Body2d *entity, WorldPieces *out)
{
    out->count = 0;
    for (int index = 0; index < entity->collider.piece_count; index++)
    {
        int written = Collider2d_WorldPiece(entity, index, out->points[out->count], COLLIDER2D_MAX_PIECE_POINTS);
        if (written < 3)
            continue; // Degenerate piece: ignore it
        out->point_counts[out->count] = written;
        out->bounds[out->count] = CalcAABBCoords_Tight(out->points[out->count], written, ZERO_VECTOR_2D);
        out->count++;
    }
    return out->count;
}
// One collision box of a 2D matter entity's cells (MatterGrid_ChunkBoxes) placed in the world: its rectangle (convex,
// counter-clockwise), the rectangle's world box, and the outward normals of its closed edges (edges inside the matter,
// which nothing may be pushed out through, as a 3D cell box's closed faces).
typedef struct CellRect
{
    Vector2d points[4];
    Matrix2x2 bounds;
    Vector2d closed_normals[4];
    int closed_count;
} CellRect;

// SAT between two convex world polygons (the per-pair body of the narrow phase). On overlap returns true with the
// least-overlap axis (unit, oriented from A toward B by the projection-interval centres on that axis), its depth
// and which polygon supplied the axis (1 = A, 2 = B). The interval-centre sign stays right for a body lying inside
// a concave cup, where an anchor-to-anchor test would not. With a `guard` (a cell rectangle: A when `guard_is_a`, else
// B), an axis is not taken as the contact when the push it describes, from the rectangle toward the other polygon,
// leaves through a closed edge (within about 45 degrees of its outward normal); it still separates. False when the
// polygons do not overlap, or overlap only along guarded axes.
static bool CollidePolygonsGuarded(const Vector2d *a, int a_count, const Vector2d *b, int b_count, const CellRect *guard,
                                   bool guard_is_a, Vector2d *out_axis, float *out_depth, int *out_owner)
{
    float min_overlap = INFINITY;
    Vector2d best_axis = {0};
    float best_a_centre = 0.0f, best_b_centre = 0.0f;
    int owner = 0;
    // The Separating Axis Theorem says two convex polygons are disjoint if at least one axis has non-overlapping
    // projections. Testing the perpendicular of each edge of both shapes is sufficient.
    for (int side = 0; side < 2; side++)
    {
        const Vector2d *edge_owner = side == 0 ? a : b;
        int edge_count = side == 0 ? a_count : b_count;
        for (int i = 0; i < edge_count; i++)
        {
            Vector2d p1 = edge_owner[i];
            Vector2d p2 = edge_owner[(i + 1) % edge_count];
            Vector2d edge_unit = VectorNormalize_2d((Vector2d){p2.x - p1.x, p2.y - p1.y});
            Vector2d axis = (Vector2d){-edge_unit.y, edge_unit.x};
            // Project both polygons onto the candidate normal and reject on the first separating gap; otherwise
            // keep the smallest overlap, the minimum translation depth that describes the contact.
            float a_min, a_max, b_min, b_max;
            FindMinMaxProjection((Vector2d *)a, (size_t)a_count, axis, &a_min, &a_max);
            FindMinMaxProjection((Vector2d *)b, (size_t)b_count, axis, &b_min, &b_max);
            float overlap = CalculateOverlap(a_min, a_max, b_min, b_max);
            if (overlap <= 0.0f)
                return false;
            if (overlap < min_overlap && guard && guard->closed_count > 0)
            {
                // The push from the rectangle toward the other polygon along this axis.
                const float sign = ((0.5f * (b_min + b_max)) < (0.5f * (a_min + a_max))) ? -1.0f : 1.0f; // A toward B
                const Vector2d push = VectorScale_2d(axis, guard_is_a ? sign : -sign);
                bool leaves_closed = false;
                for (int k = 0; k < guard->closed_count && !leaves_closed; k++)
                {
                    leaves_closed = VectorDot_2d(push, guard->closed_normals[k]) > 0.7f;
                }
                if (leaves_closed)
                    continue;
            }
            if (overlap < min_overlap)
            {
                min_overlap = overlap;
                best_axis = axis;
                best_a_centre = 0.5f * (a_min + a_max);
                best_b_centre = 0.5f * (b_min + b_max);
                owner = side + 1;
            }
        }
    }
    if (owner == 0)
        return false;
    // Orient the axis from A toward B so later response code has one consistent normal sign.
    if (best_b_centre < best_a_centre)
        best_axis = (Vector2d){-best_axis.x, -best_axis.y};
    *out_axis = best_axis;
    *out_depth = min_overlap;
    *out_owner = owner;
    return true;
}

// CollidePolygonsGuarded without a guard: plain SAT between two convex world polygons.
static bool CollidePolygons(const Vector2d *a, int a_count, const Vector2d *b, int b_count, Vector2d *out_axis,
                            float *out_depth, int *out_owner)
{
    return CollidePolygonsGuarded(a, a_count, b, b_count, NULL, false, out_axis, out_depth, out_owner);
}
// True when two convex world polygons overlap or are closer than `margin` along every edge axis of both.
static bool PolygonsWithinMargin(const Vector2d *a, int a_count, const Vector2d *b, int b_count, float margin)
{
    for (int side = 0; side < 2; side++)
    {
        const Vector2d *edge_owner = side == 0 ? a : b;
        int edge_count = side == 0 ? a_count : b_count;
        for (int i = 0; i < edge_count; i++)
        {
            Vector2d p1 = edge_owner[i], p2 = edge_owner[(i + 1) % edge_count];
            Vector2d edge_unit = VectorNormalize_2d((Vector2d){p2.x - p1.x, p2.y - p1.y});
            Vector2d axis = (Vector2d){-edge_unit.y, edge_unit.x};
            float a_min, a_max, b_min, b_max;
            FindMinMaxProjection((Vector2d *)a, (size_t)a_count, axis, &a_min, &a_max);
            FindMinMaxProjection((Vector2d *)b, (size_t)b_count, axis, &b_min, &b_max);
            if (CalculateOverlap(a_min, a_max, b_min, b_max) < -margin)
                return false;
        }
    }
    return true;
}

// Combine two material coefficients using the geometric mean:
//
//     e_collision = sqrt(e_a * e_b)
//
// This keeps the result symmetric and ensures a zero-restitution material
// removes the normal bounce even when it collides with a highly elastic
// material.
float CalcCollisionRestitution(const Body2d *a, const Body2d *b)
{
    float restitution_a = fmaxf(0.0f, fminf(a->restitution, 1.0f));
    float restitution_b = fmaxf(0.0f, fminf(b->restitution, 1.0f));
    float restitution_product = restitution_a * restitution_b;
    return sqrtf(fmaxf(restitution_product, 0.0f));
}

// Combine two material friction coefficients using the geometric mean:
//
//     mu_collision = sqrt(mu_a * mu_b)
//
// Friction is not limited to one because some material models use coefficients
// greater than one; only negative values are invalid.
float CalcCollisionFriction(const Body2d *a, const Body2d *b)
{
    float friction_a = fmaxf(a->friction, 0.0f);
    float friction_b = fmaxf(b->friction, 0.0f);
    float friction_product = friction_a * friction_b;
    return sqrtf(fmaxf(friction_product, 0.0f));
}

void World2d_PhysicsJob(void *context, int start, int end)
{
    if (!context)
        return;

    World2d *world = (World2d *)context;
    GridSpace2d *space_entity = &world->base.grid_space;
    Space2d *space = &space_entity->space;
    CellOccupancy *occupancy = &world->cell_occupancy;

    // The integration step uses the same clamped delta as World2d_Update (see MAX_PHYSICS_DELTA_TIME).
    float physics_dt = fminf(frame_counter.delta_time, MAX_PHYSICS_DELTA_TIME);

    LArray *objects = &world->bodies;
    Body2d *bodies = (Body2d *)objects->items;
    for (int index = start; index < end && index < (int)objects->count; index++)
    {
        Body2d *obj = &bodies[index];

        if (!(obj->status_flags & ENTITY_STATUS_FLAG_ALIVE) || (obj->roles & ENTITY_ROLE_EFFECT) || obj->parent_id != space_entity->object.id)
            continue;

        // Gravity is an environmental acceleration added for this step only;
        // restore authored acceleration afterwards so it is not accumulated
        // repeatedly into the entity's persistent state.
        Vector2d authored_acceleration = obj->acceleration;
        if (!(obj->constraints & (ENTITY_CONSTRAINT_PINNED | ENTITY_CONSTRAINT_STATIC)))
        {
            obj->acceleration.y += world->base.gravity * obj->gravity_scale; // The body's own scale (0 = ignores gravity)
        }

        // Kinematic LEVEL-2 cell warp: a cell carrying a non-identity warp_basis
        // bends this entity's MOTION for this step only. Point-sample the cell by
        // the entity's centre (anchor_position); GetCellFromCoords returns NULL
        // out of bounds. Mirroring the gravity save/restore idiom above, we save
        // the authored velocity AND acceleration, replace them with their
        // basis-transformed versions so Body2d_Integrate integrates the warped motion,
        // then restore both afterwards — warp is never accumulated into persistent
        // entity state. Re-sampling every frame means boundary transitions need no
        // per-entity state. NOTE: this is deliberately level-2 (motion only): the
        // collision / AABB / spatial-map code below stays world-space via
        // space->frame.basis and is intentionally left unwarped.
        // Only a warped entity needs its velocity saved/restored. The NON-warp path must
        // leave velocity to Body2d_Integrate, which integrates v += a*dt — restoring velocity
        // unconditionally would discard that per-frame integration for EVERY entity (gravity
        // would read as constant drift, not acceleration). So scope the velocity save/restore
        // to the warp branch; acceleration is always restored (its gravity tweak above is the
        // per-step environmental add, never persisted — matching the original behaviour).
        Cell *warp_cell = GetCellFromCoords(space, obj->anchor_position);
        bool warped = (warp_cell && !WarpIsIdentity(warp_cell->warp_basis));
        Vector2d authored_velocity = obj->velocity;
        if (warped)
        {
            obj->velocity = WarpApplyBasis(warp_cell->warp_basis, obj->velocity);
            obj->acceleration = WarpApplyBasis(warp_cell->warp_basis, obj->acceleration);
        }

        Body2d_Integrate(obj, physics_dt, world->base.height_gravity);

        // Restore the authored acceleration always (gravity/warp were per-step only). Restore
        // velocity ONLY when warped, so a non-warped entity keeps Body2d_Integrate' v += a*dt.
        if (warped)
        {
            obj->velocity = authored_velocity;
        }
        obj->acceleration = authored_acceleration;

        // Map the post-integration position so rendering, hit-testing, and the
        // collision broad phase all observe the same location. Use transformed
        // vertices so rotation cannot make the grid footprint too small.
        Vector2d world_vertices[MAX_SHAPE_VERTICES] = {0};
        // The extent holds the outline and the collider pieces, so the map covers the look and the collider.
        Matrix2x2 snapped_aabb_box = Body2d_SnapExtent(Body2d_UpdateBounds(obj, world_vertices));
        MapEntityToASpace(space, obj, snapped_aabb_box, occupancy);
        // Container walls are no longer resolved here: World2d_DetectContainerContacts caches them after the job and the
        // solver corrects them together with the pair contacts.
        Body2d_SyncOrientationToVelocity(obj);
    }
}

static void FillCollisionResult(CollisionResult_SAT *out, Body2d *a, Body2d *b, Vector2d *a_world,
                                size_t a_count, Matrix2x2 a_world_bounds, Vector2d *b_world, size_t b_count,
                                Matrix2x2 b_world_bounds, Vector2d final_u_axis, float min_overlap_u, int normal_owner);

//----------------------------------------------------------------------------------
// Matter entities: collision by their cells (mirrors a 3D matter body's, world3d_collide.c)
//----------------------------------------------------------------------------------
// A 2D matter entity (world/matter_body2d.h) collides with other entities by its CELLS: by the collision boxes of its
// grid's chunks (MatterGrid_ChunkBoxes), each a rectangle in the world, so its holes and dents collide as they are
// drawn. As for pieces, the deepest overlapping rectangle and polygon give the pair's one contact. Its collider pieces
// (the hull) still serve the container walls, the solid cells and the broad phase.

// The cells `entity` collides by (a one-deep grid), or NULL for an entity that collides by its pieces.
static MatterGrid *Cells2dOf(const Body2d *entity)
{
    if (entity->id == INVALID_ENTITY_ID)
        return NULL;
    const MatterComponent *matter = EntityRegistry_GetMatter(entity->id);
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    return (grid && grid->dim_z == 1) ? grid : NULL;
}

// Chunk `chunk`'s collision box `box` of `grid` (the cells of `entity`, placed in its own unturned axes from its anchor)
// as a world rectangle, with its closed edges' outward normals (MatterCellBox.closed: +x, -x, +y, -y).
static void CellRectOf(const Body2d *entity, const MatterGrid *grid, int chunk, const MatterCellBox *box, CellRect *out)
{
    int first[3];
    MatterGrid_ChunkFirstCell(grid, chunk, first);
    const float s = grid->cell_size;
    const float x0 = grid->origin.x + (s * (float)(first[0] + box->lo[0]));
    const float x1 = grid->origin.x + (s * (float)(first[0] + box->hi[0] + 1));
    const float y0 = grid->origin.y + (s * (float)(first[1] + box->lo[1]));
    const float y1 = grid->origin.y + (s * (float)(first[1] + box->hi[1] + 1));
    const float corner[4][2] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
    for (int c = 0; c < 4; c++)
    {
        out->points[c] = VectorSum_2d(entity->anchor_position, VectorSum_2d(VectorScale_2d(entity->local_axis_x, corner[c][0]),
                                                                            VectorScale_2d(entity->local_axis_y, corner[c][1])));
    }
    out->bounds = CalcAABBCoords_Tight(out->points, 4, ZERO_VECTOR_2D);
    const Vector2d normals[4] = {entity->local_axis_x, VectorScale_2d(entity->local_axis_x, -1.0f), entity->local_axis_y,
                                 VectorScale_2d(entity->local_axis_y, -1.0f)};
    out->closed_count = 0;
    for (int d = 0; d < 4; d++)
    {
        if (box->closed & (1u << d))
            out->closed_normals[out->closed_count++] = normals[d];
    }
}

// The deepest contact found so far between a polygon and cell rectangles: its depth and axis (from A toward B), which
// polygon gave the axis, and copies of the two polygons (A's and B's) and their world boxes.
typedef struct CellContact
{
    float depth;
    Vector2d axis;
    int owner;
    Vector2d a_points[COLLIDER2D_MAX_PIECE_POINTS], b_points[COLLIDER2D_MAX_PIECE_POINTS];
    int a_count, b_count;
    Matrix2x2 a_bounds, b_bounds;
} CellContact;

// The cells of `grid` (of the matter entity `matter`) that the world box `bounds`, widened by `margin`, can touch: their
// range along x and y (inclusive). False when it misses the grid's box.
static bool CellRangeOf(const Body2d *matter, const MatterGrid *grid, Matrix2x2 bounds, float margin, int lo[2],
                        int hi[2])
{
    // The box's corners in the entity's own axes from its anchor, then the cells they span.
    const Vector2d corners[4] = {bounds.col1, {bounds.col2.x, bounds.col1.y}, bounds.col2, {bounds.col1.x, bounds.col2.y}};
    float min[2] = {INFINITY, INFINITY}, max[2] = {-INFINITY, -INFINITY};
    for (int c = 0; c < 4; c++)
    {
        const Vector2d d = VectorDiff_2d(corners[c], matter->anchor_position);
        const float local[2] = {VectorDot_2d(d, matter->local_axis_x), VectorDot_2d(d, matter->local_axis_y)};
        for (int a = 0; a < 2; a++)
        {
            min[a] = fminf(min[a], local[a]);
            max[a] = fmaxf(max[a], local[a]);
        }
    }
    const float origin[2] = {grid->origin.x, grid->origin.y};
    const int dims[2] = {grid->dim_x, grid->dim_y};
    for (int a = 0; a < 2; a++)
    {
        lo[a] = (int)floorf((min[a] - margin - origin[a]) / grid->cell_size);
        hi[a] = (int)floorf((max[a] + margin - origin[a]) / grid->cell_size);
        lo[a] = (lo[a] < 0) ? 0 : lo[a];
        hi[a] = (hi[a] >= dims[a]) ? dims[a] - 1 : hi[a];
        if (lo[a] > hi[a])
            return false;
    }
    return true;
}

// Polygon `poly` (`count` corners, world box `bounds`; A of the pair when `poly_is_a`, else B) against the cells of the
// matter entity `matter`: every collision box in reach is a rectangle tested by guarded SAT, and the deepest overlap
// replaces `best`'s when deeper.
static void CollidePolygonWithCells(const Vector2d *poly, int count, Matrix2x2 bounds, bool poly_is_a,
                                    const Body2d *matter, MatterGrid *grid, CellContact *best)
{
    int lo[2], hi[2];
    if (!CellRangeOf(matter, grid, bounds, 0.0f, lo, hi))
        return;
    for (int cy = lo[1] >> MATTER_CHUNK_SHIFT; cy <= hi[1] >> MATTER_CHUNK_SHIFT; cy++)
    {
        for (int cx = lo[0] >> MATTER_CHUNK_SHIFT; cx <= hi[0] >> MATTER_CHUNK_SHIFT; cx++)
        {
            const int chunk = (cy * grid->chunks_x) + cx;
            int box_count = 0;
            const MatterCellBox *boxes = MatterGrid_ChunkBoxes(grid, chunk, &box_count);
            int first[3];
            MatterGrid_ChunkFirstCell(grid, chunk, first);
            for (int i = 0; i < box_count; i++)
            {
                const MatterCellBox *box = &boxes[i];
                if (first[0] + box->hi[0] < lo[0] || first[0] + box->lo[0] > hi[0] || first[1] + box->hi[1] < lo[1] ||
                    first[1] + box->lo[1] > hi[1])
                    continue;
                CellRect rect;
                CellRectOf(matter, grid, chunk, box, &rect);
                if (!AABB2d_Overlaps(rect.bounds, bounds))
                    continue;
                Vector2d axis;
                float depth;
                int owner;
                const bool hit = poly_is_a ? CollidePolygonsGuarded(poly, count, rect.points, 4, &rect, false, &axis, &depth, &owner)
                                           : CollidePolygonsGuarded(rect.points, 4, poly, count, &rect, true, &axis, &depth, &owner);
                if (!hit || depth <= best->depth)
                    continue;
                best->depth = depth;
                best->axis = axis;
                best->owner = owner;
                const Vector2d *a_poly = poly_is_a ? poly : rect.points;
                const Vector2d *b_poly = poly_is_a ? rect.points : poly;
                best->a_count = poly_is_a ? count : 4;
                best->b_count = poly_is_a ? 4 : count;
                for (int k = 0; k < best->a_count; k++)
                    best->a_points[k] = a_poly[k];
                for (int k = 0; k < best->b_count; k++)
                    best->b_points[k] = b_poly[k];
                best->a_bounds = poly_is_a ? bounds : rect.bounds;
                best->b_bounds = poly_is_a ? rect.bounds : bounds;
            }
        }
    }
}

// The pair a, b with at least one matter entity (`cells_a`, `cells_b`: their cells, or NULL), collided by cells: an
// entity of pieces tests each piece against the matter's cells; two matter entities test each collision box of a near b,
// as a rectangle, against b's cells (only b's closed edges are guarded). The deepest overlap is the pair's contact.
static CollisionResult_SAT CollideMatterPair2d(Body2d *a, Body2d *b, MatterGrid *cells_a, MatterGrid *cells_b)
{
    CollisionResult_SAT result = {0};
    static CellContact best; // Large: kept off the stack (the physics runs on one thread)
    best.depth = 0.0f;
    best.owner = 0;
    if (cells_a && cells_b)
    {
        // a's boxes in reach of b's box, each against b's cells.
        const Matrix2x2 b_box = {b->bounds_origin, VectorSum_2d(b->bounds_origin, b->bounds_size)};
        int lo[2], hi[2];
        if (CellRangeOf(a, cells_a, b_box, 0.0f, lo, hi))
        {
            for (int cy = lo[1] >> MATTER_CHUNK_SHIFT; cy <= hi[1] >> MATTER_CHUNK_SHIFT; cy++)
            {
                for (int cx = lo[0] >> MATTER_CHUNK_SHIFT; cx <= hi[0] >> MATTER_CHUNK_SHIFT; cx++)
                {
                    const int chunk = (cy * cells_a->chunks_x) + cx;
                    int box_count = 0;
                    const MatterCellBox *boxes = MatterGrid_ChunkBoxes(cells_a, chunk, &box_count);
                    for (int i = 0; i < box_count; i++)
                    {
                        CellRect rect;
                        CellRectOf(a, cells_a, chunk, &boxes[i], &rect);
                        if (AABB2d_Overlaps(rect.bounds, b_box))
                            CollidePolygonWithCells(rect.points, 4, rect.bounds, true, b, cells_b, &best);
                    }
                }
            }
        }
    }
    else
    {
        // Every piece of the entity of pieces against the matter's cells.
        Body2d *matter = cells_a ? a : b;
        Body2d *other = cells_a ? b : a;
        MatterGrid *grid = cells_a ? cells_a : cells_b;
        WorldPieces pieces;
        GatherWorldPieces(other, &pieces);
        for (int i = 0; i < pieces.count; i++)
        {
            CollidePolygonWithCells(pieces.points[i], pieces.point_counts[i], pieces.bounds[i], other == a, matter, grid,
                                    &best);
        }
    }
    if (best.owner == 0)
        return result;
    FillCollisionResult(&result, a, b, best.a_points, (size_t)best.a_count, best.a_bounds, best.b_points,
                        (size_t)best.b_count, best.b_bounds, best.axis, best.depth, best.owner);
    return result;
}

// Whether polygon `poly` (world box `bounds`) is within `margin` of any of the matter entity's collision boxes (the
// adjacency test of World2d_CheckAdjacencySat, by cells).
static bool PolygonNearCells(const Vector2d *poly, int count, Matrix2x2 bounds, const Body2d *matter, MatterGrid *grid,
                             float margin)
{
    int lo[2], hi[2];
    if (!CellRangeOf(matter, grid, bounds, margin, lo, hi))
        return false;
    for (int cy = lo[1] >> MATTER_CHUNK_SHIFT; cy <= hi[1] >> MATTER_CHUNK_SHIFT; cy++)
    {
        for (int cx = lo[0] >> MATTER_CHUNK_SHIFT; cx <= hi[0] >> MATTER_CHUNK_SHIFT; cx++)
        {
            const int chunk = (cy * grid->chunks_x) + cx;
            int box_count = 0;
            const MatterCellBox *boxes = MatterGrid_ChunkBoxes(grid, chunk, &box_count);
            for (int i = 0; i < box_count; i++)
            {
                CellRect rect;
                CellRectOf(matter, grid, chunk, &boxes[i], &rect);
                if (PolygonsWithinMargin(poly, count, rect.points, 4, margin))
                    return true;
            }
        }
    }
    return false;
}

CollisionResult_SAT World2d_CheckCollisionSat(Body2d *a, Body2d *b)
{
    CollisionResult_SAT result = {0};
    result.is_colliding = false;

    if (!a || !b)
        return result;

    // A matter entity collides by its cells.
    MatterGrid *cells_a = Cells2dOf(a);
    MatterGrid *cells_b = Cells2dOf(b);
    if (cells_a || cells_b)
        return CollideMatterPair2d(a, b, cells_a, cells_b);

    // Every piece in world space, gathered once because each piece pair reuses them. A convex entity is one piece.
    WorldPieces a_pieces, b_pieces;
    if (GatherWorldPieces(a, &a_pieces) == 0 || GatherWorldPieces(b, &b_pieces) == 0)
        return result; // No usable piece (degenerate shape)

    // The DEEPEST overlapping piece pair becomes the entity pair's single contact, so the contact cache and warm
    // start need no change. Each pair is first rejected by the pieces' current (rotated) world boxes.
    float min_overlap_u = 0.0f;
    int best_a = -1, best_b = -1, normal_owner = 0;
    Vector2d final_u_axis = {0};
    for (int i = 0; i < a_pieces.count; i++)
    {
        for (int j = 0; j < b_pieces.count; j++)
        {
            if (!AABB2d_Overlaps(a_pieces.bounds[i], b_pieces.bounds[j]))
                continue;
            Vector2d axis;
            float depth;
            int owner;
            if (!CollidePolygons(a_pieces.points[i], a_pieces.point_counts[i], b_pieces.points[j],
                                 b_pieces.point_counts[j], &axis, &depth, &owner))
                continue;
            if (depth > min_overlap_u)
            {
                min_overlap_u = depth;
                best_a = i;
                best_b = j;
                normal_owner = owner;
                final_u_axis = axis;
            }
        }
    }
    if (best_a < 0)
        return result;

    // The chosen pair's polygons and boxes feed the contact point.
    FillCollisionResult(&result, a, b, a_pieces.points[best_a], (size_t)a_pieces.point_counts[best_a],
                        a_pieces.bounds[best_a], b_pieces.points[best_b], (size_t)b_pieces.point_counts[best_b],
                        b_pieces.bounds[best_b], final_u_axis, min_overlap_u, normal_owner);
    return result;
}

// Fill `result` for the colliding pair a, b from its chosen polygons (A's `a_world` with `a_count` corners and world box
// `a_world_bounds`, B's likewise), the least-overlap axis (from A toward B), its depth and which polygon gave the axis
// (1 = A, 2 = B): the normal, the depth, the contact point and the debug marker's box.
static void FillCollisionResult(CollisionResult_SAT *out, Body2d *a, Body2d *b, Vector2d *a_world,
                                size_t a_count, Matrix2x2 a_world_bounds, Vector2d *b_world, size_t b_count,
                                Matrix2x2 b_world_bounds, Vector2d final_u_axis, float min_overlap_u, int normal_owner)
{
    CollisionResult_SAT result = {0};
    result.is_colliding = true;
    result.entity_a = a;
    result.entity_b = b;

    // The chosen pair's least-overlap axis (already oriented from A toward B by CollidePolygons) is the
    // minimum translation direction.
    result.collision_normal = final_u_axis;
    result.penetration_depth = min_overlap_u;

    // Single-point manifold for the impulse: the centre of the two bodies' common contact face (see
    // contact_point.h). FindDeepestVertex would return an arbitrary corner of a flat face, which under
    // accumulated, warm-started impulses becomes a persistent torque. The tolerance is relative to the
    // penetration and the smaller body's AABB half-diagonal.
    float a_extent = 0.5f * sqrtf((a_world_bounds.col2.x - a_world_bounds.col1.x) * (a_world_bounds.col2.x - a_world_bounds.col1.x) +
                                  (a_world_bounds.col2.y - a_world_bounds.col1.y) * (a_world_bounds.col2.y - a_world_bounds.col1.y));
    float b_extent = 0.5f * sqrtf((b_world_bounds.col2.x - b_world_bounds.col1.x) * (b_world_bounds.col2.x - b_world_bounds.col1.x) +
                                  (b_world_bounds.col2.y - b_world_bounds.col1.y) * (b_world_bounds.col2.y - b_world_bounds.col1.y));
    float face_tolerance = ContactPoint_FaceTolerance(min_overlap_u, fminf(a_extent, b_extent));
    result.contact_point = ContactPoint_FaceCentre(a_world, a_count, b_world, b_count, final_u_axis, face_tolerance);

    // Pick the extreme vertex on the penetrating side for a useful contact
    // marker. This is a visualisation point; the physical response is calculated
    // separately by the contact solver from result.contact_point.
    Vector2d deepest_vertex;
    if (normal_owner == 1)
    {
        result.penetrating_entity = b;
        deepest_vertex = FindDeepestVertex(b_world, b_count, final_u_axis, true);
    }
    else
    {
        result.penetrating_entity = a;
        deepest_vertex = FindDeepestVertex(a_world, a_count, final_u_axis, false);
    }

    result.collision_box.col1 = (Vector2d){deepest_vertex.x - 0.03f, deepest_vertex.y - 0.03f};
    result.collision_box.col2 = (Vector2d){deepest_vertex.x + 0.03f, deepest_vertex.y + 0.03f};
    *out = result;
}

// True when two bodies overlap or are closer than `margin` along every SAT edge axis (same pieces and
// axes as World2d_CheckCollisionSat, but a gap up to `margin` still counts). The axis gap is a lower bound of the
// true distance, so the test can err towards "adjacent" at sharp corners; that is the safe side (a sleeper
// stays asleep a little longer), and the margin is small. Degenerate shapes are never adjacent.
bool World2d_CheckAdjacencySat(Body2d *a, Body2d *b, float margin)
{
    if (!a || !b)
        return false;
    WorldPieces a_pieces, b_pieces;
    if (GatherWorldPieces(a, &a_pieces) == 0 || GatherWorldPieces(b, &b_pieces) == 0)
        return false;
    // A matter entity is adjacent by its cells: the other's pieces (or, for two matter entities, a's collision boxes
    // near b) within the margin of its collision boxes.
    MatterGrid *cells_a = Cells2dOf(a);
    MatterGrid *cells_b = Cells2dOf(b);
    if (cells_a && cells_b)
    {
        const Matrix2x2 b_box = {b->bounds_origin, VectorSum_2d(b->bounds_origin, b->bounds_size)};
        for (int c = 0; c < MatterGrid_ChunkCount(cells_a); c++)
        {
            int box_count = 0;
            const MatterCellBox *boxes = MatterGrid_ChunkBoxes(cells_a, c, &box_count);
            for (int i = 0; i < box_count; i++)
            {
                CellRect rect;
                CellRectOf(a, cells_a, c, &boxes[i], &rect);
                if (AABB2d_Overlaps(rect.bounds, b_box) && PolygonNearCells(rect.points, 4, rect.bounds, b, cells_b, margin))
                    return true;
            }
        }
        return false;
    }
    if (cells_a || cells_b)
    {
        const WorldPieces *pieces = cells_a ? &b_pieces : &a_pieces;
        for (int i = 0; i < pieces->count; i++)
            if (PolygonNearCells(pieces->points[i], pieces->point_counts[i], pieces->bounds[i], cells_a ? a : b,
                                 cells_a ? cells_a : cells_b, margin))
                return true;
        return false;
    }

    // Adjacent when ANY piece pair is within the margin on every edge axis of both pieces.
    for (int i = 0; i < a_pieces.count; i++)
        for (int j = 0; j < b_pieces.count; j++)
            if (PolygonsWithinMargin(a_pieces.points[i], a_pieces.point_counts[i], b_pieces.points[j],
                                     b_pieces.point_counts[j], margin))
                return true;
    return false;
}

bool World2d_CheckCollisionAabb(Body2d a, Body2d b)
{
    // AABB testing is a fast conservative broad phase. It intentionally ignores
    // polygon rotation and shape detail, so callers must use SAT for confirmation.
    return AABB2d_Overlaps(AABB2d_FromOriginDimensions(a.bounds_origin, a.bounds_size),
                           AABB2d_FromOriginDimensions(b.bounds_origin, b.bounds_size));
}

// Return true only for live physical entities that may participate in the
// broad-phase map. Visual effects can remain attached and rendered without
// becoming cell occupants or collision-pair candidates.
bool EntityIsEligbleForSpatialMap(const Body2d *entity)
{
        return entity && (entity->status_flags & ENTITY_STATUS_FLAG_ALIVE) &&
            !(entity->roles & ENTITY_ROLE_EFFECT);
}

// Dispatches interaction behaviour between a sensor trigger volume and an entrant entity.
// SENSOR is deliberately independent from contact response: a sensor may still
// continue into normal projectile and rigid-body handling after this callback.
static void DispatchSensorTrigger(World2d *world, Body2d *sensor, Body2d *entrant,
                                  const CollisionResult_SAT *collision_result)
{
    (void)collision_result;
    if (!world || !sensor || !entrant)
    {
        return;
    }

    // Portal sensor: trigger teleportation to the paired destination portal.
    PortalComponent *portal_component = EntityRegistry_GetPortal(sensor->id);
    if (portal_component)
    {
        PortalSystem_RequestTeleport(world->base.universe, sensor->id, entrant->id);
        return;
    }

    // Additional sensor types (hazards, checkpoints, pickups) can be dispatched here by component type.
}

// The visual height of an entity, which is also its vertical extent for collisions: an extrusion's height, else a standing
// (upright) sprite's height, else 0 (a flat body). Reuses the data the renderer already draws from.
static float EntityVisualHeight(const Body2d *entity)
{
    const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(entity->id);
    if (extrusion)
    {
        return extrusion->height;
    }
    const SpriteComponent *sprite = EntityRegistry_GetSprite(entity->id);
    return (SpriteComponent_HasTexture(sprite) && sprite->upright) ? sprite->size.y : 0.0f;
}

// Do two bodies occupy a common height? Each spans [z, z + visual height]; the ends count as touching, so two bodies on
// the ground (both z = 0, the default) always overlap and every existing scene collides exactly as before.
static bool VerticalExtentsOverlap(const Body2d *a, const Body2d *b)
{
    float a_top = a->z + EntityVisualHeight(a);
    float b_top = b->z + EntityVisualHeight(b);
    return a->z <= b_top && b->z <= a_top;
}

// DETECT half of one candidate pair from the spatial broad phase: gates, SAT, the sensor callback and
// the projectile hit queue (each fires once per pair per frame), then ONE cached contact for the solver. No impulse or
// position change happens here; ContactSolver_* applies the response after every pair has been detected.
bool World2d_DetectPair(World2d *world, EntityId obj_id_a, EntityId obj_id_b, int cell_i,
                          FlatMapInt *resolved_collisions, LArray *scheduled_world_cmds)
{
    // Validate entity IDs before looking up either object.
    if (obj_id_a < 1 || obj_id_b < 1)
    {
        LOG_ERROR("Could not find objects with IDs %d and %d in Cell (index = %d).\n", obj_id_a, obj_id_b, cell_i);
        return false;
    }

    // Resolve both ids through the generation-checked lookup first, so the pair key below is only
    // ever built from live entities (a stale id could otherwise alias a recycled slot).
    Body2d *a = World2d_GetBody(world, obj_id_a);
    Body2d *b = World2d_GetBody(world, obj_id_b);
    if (!a || !b)
    {
        LOG_WARN("Collision pair references missing entities %d and %d in Cell (index = %d).\n",
                 obj_id_a, obj_id_b, cell_i);
        return false;
    }

    // An entity can occupy several broad-phase cells, so the same pair can be
    // discovered repeatedly. Remember the pair after its first result to keep
    // one contact response per frame. The key is symmetric and collision-free
    // (see collision_pair_key.h), so one pair can never mask another.
    int obj_pair_hash_key = CollisionPairKey(obj_id_a, obj_id_b);
    // Must be an int: FlatMapInt_GetValue writes a full int through the pointer. A short here
    // overran the 2-byte stack slot on every duplicate-pair hit (undefined behaviour).
    int is_resolved = 0;
    if (FlatMapInt_GetValue(resolved_collisions, obj_pair_hash_key, &is_resolved))
        return false;

    // Treat this as a defensive boundary in case a stale or future indexing
    // path supplies an effect or dead entity to the pair resolver.
    if (!EntityIsEligbleForSpatialMap(a) || !EntityIsEligbleForSpatialMap(b))
    {
        return false;
    }

    // Height gate (2.5D): footprints that overlap on the ground plane only collide when the bodies are also at a common
    // height, so a shell arcing over a low wall, or landing behind something drawn over its cell, does not touch it. It
    // runs before SAT and every gameplay hook (sensors, damage, sleep carry), so a pair apart in height is as if it
    // never met.
    if (!VerticalExtentsOverlap(a, b))
    {
        return false;
    }

    // Sensors must still be checked while sleeping because overlap can trigger
    // gameplay behaviour. Ordinary sleeping pairs have no active motion that
    // needs a response, so they skip SAT and impulses. Sleepers are static bodies and cannot move,
    // so a pair that touched before still touches: CARRY its persistence record (refresh only) to
    // show both bodies are still enumerated. The pair is deliberately NOT marked resolved: if one end
    // wakes later this frame, World2d_ResolveSleepWakes detects it through this function and the gameplay
    // callbacks below still fire exactly once. Role masks gate the carry, so a dragged entity (mask
    // NONE) is not carried and its pairs expire.
    bool a_is_sensor = (a->capabilities & ENTITY_CAPABILITY_SENSOR) != 0;
    bool b_is_sensor = (b->capabilities & ENTITY_CAPABILITY_SENSOR) != 0;

    // Two STATIC bodies can never move or respond, so overlapping scenery (a row of buildings) needs no SAT and
    // no contact. A static sensor volume is still tested, as an entrant may be passing through it.
    if (!a_is_sensor && !b_is_sensor && (a->constraints & ENTITY_CONSTRAINT_STATIC) && (b->constraints & ENTITY_CONSTRAINT_STATIC))
    {
        return false;
    }
    // Two meshed gears turn together by rule (GearSystem_Update drives the train at the tooth ratio), so their
    // interlocking teeth must not collide and push them apart. The pair is marked resolved so the cells it shares are
    // not tested again this frame; other bodies still collide with the teeth.
    if (GearSystem_AreMeshed(a->id, b->id))
    {
        FlatMapInt_InsertOrUpdate(resolved_collisions, obj_pair_hash_key, 1);
        return false;
    }

    if (!a_is_sensor && !b_is_sensor && (a->status_flags & ENTITY_STATUS_FLAG_SLEEPING) && (b->status_flags & ENTITY_STATUS_FLAG_SLEEPING))
    {
        if ((a->collision_role_mask & b->roles) && (b->collision_role_mask & a->roles))
            ContactPersist_Carry(&world->contact_persist, a->id, b->id);
        return true;
    }

    CollisionResult_SAT collision_result = World2d_CheckCollisionSat(a, b);

    // Mark the pair seen as soon as SAT has run, touching or not: the test does not depend on the cell, so each other
    // shared cell would only repeat it. A pair is then processed (SAT, sensor callback) at most once per frame instead
    // of once per shared cell, which matters for a large entity (a matter plate spans hundreds of cells, and each of
    // its tests walks its cell boxes).
    FlatMapInt_InsertOrUpdate(resolved_collisions, obj_pair_hash_key, 1);
    if (!collision_result.is_colliding)
        return false;

    // Sensors generate gameplay interaction events independently of physical
    // response. A pair with two sensors does not select an entrant, but it may
    // still continue into solid handling if neither side suppresses response.
    if (a_is_sensor || b_is_sensor)
    {
        if (a_is_sensor != b_is_sensor)
        {
            Body2d *sensor = a_is_sensor ? a : b;
            Body2d *entrant = a_is_sensor ? b : a;
            DispatchSensorTrigger(world, sensor, entrant, &collision_result);
        }

        // Sensor interaction and physical contact are separate capabilities.
        // Only an explicit no-contact flag prevents impulses and projectile
        // collision handling from running after the sensor callback.
        if ((a->constraints & ENTITY_CONSTRAINT_NO_CONTACT_RESPONSE) ||
            (b->constraints & ENTITY_CONSTRAINT_NO_CONTACT_RESPONSE))
        {
            FlatMapInt_InsertOrUpdate(resolved_collisions, obj_pair_hash_key, 1);
            return true;
        }
    }

    // Collision masks are a cheap compatibility filter. SAT has already
    // confirmed the polygons overlap, removing broad-phase false positives.
    if (!(a->collision_role_mask & b->roles) || !(b->collision_role_mask & a->roles))
        return false;

    // Damage dealers (projectiles) queue a hit here; DamageSystem_Update applies it before the solve. An owner
    // overlap is IGNORED: no contact at all (the rule is checked inline so the contact can be skipped).
    if (DamageSystem_QueuePair(world, a, b) == DAMAGE_HIT_IGNORED)
    {
        FlatMapInt_InsertOrUpdate(resolved_collisions, obj_pair_hash_key, 1);
        return true;
    }

    // Record the contact before applying response so debug rendering can show
    // where the SAT support vertex reported the impact.
    LArray_Push(&world->collisions, &collision_result.collision_box);
    LOG_INFO("COLLISION detected between Object ID %d and Object ID %d Coord Box Range: [%0.2f,%0.2f] [%0.2f,%0.2f] \n",
             obj_id_a, obj_id_b, collision_result.collision_box.col1.x, collision_result.collision_box.col1.y,
             collision_result.collision_box.col2.x, collision_result.collision_box.col2.y);

    // Cache every physical contact for the solver (normal restitution and tangential friction are applied
    // there), including projectiles that are consumed after impact. Owner-overlap contacts intentionally
    // skip both damage and momentum transfer through the IGNORED result above.
    World2d_EmitPairContact(world, a, b, &collision_result);
    FlatMapInt_InsertOrUpdate(resolved_collisions, obj_pair_hash_key, 1);

    // Collision markers can be switched off from the toolbar (GIZMO_COLLISIONS, default OFF). When
    // off, no marker entity is created at all (no surface allocation, no entity-count clutter);
    // markers already alive simply expire on their scheduled deletion. The contact has already
    // been cached for the solver above, so physics is identical either way.
    if (!IsGizmoEnabled(GIZMO_COLLISIONS))
    {
        return true;
    }

    // Create a short-lived effect at the reported support vertex for debugging.
    Body2d *penetrating_entity = collision_result.penetrating_entity;
    Matrix2x2 collision_box = collision_result.collision_box;
    Vector2d collision_center = CalcGeometricCentre_FromBox(collision_box);
    Vector2d dimensions = {collision_box.col2.x - collision_box.col1.x, collision_box.col2.y - collision_box.col1.y};
    Vector2d collision_vertices_arr[4];
    CalcBoxVertices(dimensions, ZERO_VECTOR_2D, collision_vertices_arr);
    Surface2d collision_surface = {0};
    collision_surface.surface_vectors = MakeLArray(4, sizeof(Vector2d));
    MemoryCopy(collision_surface.surface_vectors.items, collision_vertices_arr, sizeof(collision_vertices_arr));
    collision_surface.surface_vectors.count = 4;
    Body2d collision_obj = Body2d_Make(0.00001f, collision_center, penetrating_entity->velocity,
                                                  penetrating_entity->acceleration, collision_surface);
    collision_obj.roles = ENTITY_ROLE_EFFECT;
    World2d_StickBody(world, &collision_obj, penetrating_entity);
    EntityId id = World2d_AddBody(world, &collision_obj, penetrating_entity->id);

    if (id != INVALID_ENTITY_ID)
    {
        ScheduleEntityDeletion(scheduled_world_cmds, id, ENTITY_STATUS_FLAG_ALIVE, 120, 1, 1);
    }

    return true;
}

// Register an entity in every in-grid cell touched by its snapped AABB, in the sparse occupancy store.
// Absent (carved) in-grid cells still register (wall collision and picking depend on it); out-of-grid
// cells (index < 0) never register. A full cell logs a warning and the entity is simply not tracked there.
void MapEntityToASpace(Space2d *space, Body2d *object, Matrix2x2 snapped_aabb_box, CellOccupancy *occupancy)
{
    // Keep this function as the final admission boundary for cell occupancy so
    // every caller follows the same physical-entity rule.
    if (!space || !occupancy || !EntityIsEligbleForSpatialMap(object))
        return;

    // The spatial grid is a broad-phase index: insert an entity into every cell
    // touched by its snapped AABB, then let SAT remove false-positive pairs.
    float snapped_w = (snapped_aabb_box.col2.x - snapped_aabb_box.col1.x);
    float snapped_h = (snapped_aabb_box.col2.y - snapped_aabb_box.col1.y);
    Vector2d snapped_t_left = snapped_aabb_box.col1;
    Vector2d snapped_b_right = snapped_aabb_box.col2;

    for (size_t y = 0; y < snapped_h; y++)
    {
        for (size_t x = 0; x < snapped_w; x++)
        {
            Vector2d cell_coords = (Vector2d){snapped_t_left.x + x, snapped_t_left.y + y};
            int cell_i = GetIndexFromCoords(space, cell_coords);
            if (cell_i < 0)
            {
                // Out-of-grid cells are never registered (index -1).
                continue;
            }

            // No cell flag is consulted: absent in-grid cells register occupants too.
            OccupancyAddResult result = CellOccupancy_Add(occupancy, cell_i, object->id);
            if (result == CELL_OCC_FULL)
            {
                // One line per second at most: a dense pile refuses hundreds of inserts per frame and each stderr
                // write is costly (see Log_LimiterAllow in log.c).
                LOG_WARN_LIMIT(1, 1.0f, "Cell index %d full. ID %d not tracked spatially.", cell_i, object->id);
            }
            else if (result == CELL_OCC_OUT_OF_RANGE)
            {
                // Layout invariant broken (store not rebuilt after a resize); skip rather than mis-register.
                LOG_ERROR("Cell index %d outside the occupancy store range. ID %d not tracked spatially.\n", cell_i, object->id);
            }
            else if (result == CELL_OCC_ALLOC_FAILED && CellOccupancy_TakeAllocFailureReport(occupancy))
            {
                LOG_ERROR("Cell occupancy store allocation failed. Some entities are not tracked spatially this tick.\n");
            }
        }
    }
}

// Remove every listing of entity_id from the in-grid cells covered by a previously snapped AABB.
// Out-of-grid cells (index < 0) are skipped; an emptied block simply stays in the pool with count 0.
static void RemoveEntityFromASpace(Space2d *space, EntityId entity_id, Matrix2x2 snapped_aabb_box, CellOccupancy *occupancy)
{
    if (!occupancy)
        return;

    float snapped_w = snapped_aabb_box.col2.x - snapped_aabb_box.col1.x;
    float snapped_h = snapped_aabb_box.col2.y - snapped_aabb_box.col1.y;

    for (size_t y = 0; y < snapped_h; y++)
    {
        for (size_t x = 0; x < snapped_w; x++)
        {
            Vector2d cell_coords = {snapped_aabb_box.col1.x + x, snapped_aabb_box.col1.y + y};
            int cell_i = GetIndexFromCoords(space, cell_coords);
            if (cell_i < 0)
                continue;

            CellOccupancy_Remove(occupancy, cell_i, entity_id);
        }
    }
}

// Move an entity's occupancy from its previous snapped box to its current one.
void RemapEntityInASpace(Space2d *space, Body2d *object, Matrix2x2 previous_snapped_aabb_box, CellOccupancy *occupancy)
{
    if (!space || !object)
        return;

    RemoveEntityFromASpace(space, object->id, previous_snapped_aabb_box, occupancy);

    // Remove stale membership if necessary, but never reinsert an entity that
    // is dead or exists only as a visual effect.
    if (!EntityIsEligbleForSpatialMap(object))
        return;

    Matrix2x2 current_snapped_aabb_box = Body2d_SnappedWorldExtent(object);
    MapEntityToASpace(space, object, current_snapped_aabb_box, occupancy);
}

void RefreshWorldSpatialMap(World2d *world)
{
    if (!world)
        return;

    Space2d *space = &world->base.grid_space.space;
    if (!space->cells.items)
        return;

    // Rewind the sparse store (O(occupied cells)) and stamp the current cell count, then re-map.
    CellOccupancy_Reset(&world->cell_occupancy, (int)space->cells.count);

    LArray *object_array = &world->bodies;
    Body2d *objects = (Body2d *)object_array->items;
    for (size_t index = 0; index < object_array->count; index++)
    {
        Body2d *object = &objects[index];
        if (!EntityIsEligbleForSpatialMap(object) ||
            object->parent_id != world->base.grid_space.object.id)
        {
            continue;
        }

        Vector2d world_vertices[MAX_SHAPE_VERTICES] = {0};
        Matrix2x2 snapped_aabb_box = Body2d_SnapExtent(Body2d_UpdateBounds(object, world_vertices));
        MapEntityToASpace(space, object, snapped_aabb_box, &world->cell_occupancy);
    }
}

