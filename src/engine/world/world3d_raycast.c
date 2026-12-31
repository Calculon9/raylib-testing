/**********************************************************************************************
*
WORLD 3D RAY CASTING MODULE (implementation)
*
Ray casts and picking in 3D worlds: against the static surroundings (border walls and blocks), against a body's pieces
and matter cells, against all bodies of a world and of the universe, and against the world's drawn grid (floor and
blocks). Read-only: nothing here changes a world. The shared types and helpers are in world/world3d_internal.h.
*
**********************************************************************************************/
#include "world/world3d_internal.h"

// Where the ray enters a sphere body (t >= 0, or from inside, 0); false when it misses. The direction need not be
// unit: |o + t d - c|^2 = r^2 is a t^2 + 2 b t + c = 0 with a = d.d.
static bool RayHitsSphere(const Body3dPiecePose *body, Ray3d ray, float *out_t)
{
    Vector3d offset = VectorDiff_3d(ray.origin, body->position);
    float a = VectorDot_3d(ray.direction, ray.direction);
    float b = VectorDot_3d(offset, ray.direction);
    float c = VectorDot_3d(offset, offset) - (body->half_extents.x * body->half_extents.x);
    float discriminant = (b * b) - (a * c);
    if (a <= 0.0f || discriminant < 0.0f)
    {
        return false;
    }
    float root = sqrtf(discriminant);
    float t_near = (-b - root) / a;
    float t_far = (-b + root) / a;
    if (t_far < 0.0f)
    {
        return false;
    }
    *out_t = (t_near > 0.0f) ? t_near : 0.0f;
    return true;
}

// Where the ray enters a placed box or hull piece: the interval of t inside every face's half-space (dot(n, p) <=
// offset), narrowed one face at a time (a convex solid is the meeting of its faces' half-spaces). False when it is
// empty or behind the origin.
static bool RayHitsPrism(const Body3dPiecePose *pose, Ray3d ray, float *out_t)
{
    Polyhedron solid;
    PolyhedronOfPose(pose, &solid);
    float t_enter = 0.0f;
    float t_exit = INFINITY;
    for (int f = 0; f < solid.face_count; f++)
    {
        float along = VectorDot_3d(solid.face_normal[f], ray.direction);
        float height = VectorDot_3d(solid.face_normal[f], ray.origin) - solid.face_offset[f]; // > 0: outside this face
        if (fabsf(along) < 1e-9f)
        {
            if (height > 0.0f)
            {
                return false; // Parallel to the face and outside it
            }
            continue;
        }
        float t = -height / along;
        if (along < 0.0f)
        {
            t_enter = fmaxf(t_enter, t); // Entering through this face
        }
        else
        {
            t_exit = fminf(t_exit, t); // Leaving through it
        }
        if (t_enter > t_exit)
        {
            return false;
        }
    }
    *out_t = t_enter;
    return true;
}

void World3d_CollectConvexSolids(const struct Universe *u)
{
    if (!u || !Body3dConvex_WantsCollect())
    {
        return;
    }
    // Mark every convex piece of every body of every 3D world (the root world is never 3D); the rest are freed.
    Body3dConvex_BeginCollect();
    for (int w = 0; w < u->world_count; w++)
    {
        const World3d *world3d = World_AsConst3d(&u->worlds[w].base);
        for (int i = 0; world3d && i < world3d->bodies.count; i++)
        {
            const Body3d *body = &BODIES(world3d)[i];
            for (int p = 0; p < body->piece_count; p++)
            {
                if (body->pieces[p].shape == BODY3D_SHAPE_CONVEX)
                {
                    Body3dConvex_Mark(body->pieces[p].convex);
                }
            }
        }
    }
    Body3dConvex_EndCollect();
}

bool World3d_RayCastStatic(const World3d *world, Ray3d ray, float max_t, float *out_t)
{
    if (!world || !(max_t >= 0.0f))
    {
        return false;
    }
    const Space2d *space = &world->base.grid_space.space;
    const float x0 = space->grid_origin.x;
    const float y0 = space->grid_origin.y;
    const float x1 = x0 + (float)space->columns;
    const float y1 = y0 + (float)space->rows;
    const Vector3d o = ray.origin;
    const Vector3d d = ray.direction;
    float end = max_t;
    bool hit = false;

    // The border walls (upright planes of unlimited height): from inside the grid, where the ray leaves it across x or y.
    const bool inside = o.x >= x0 && o.x <= x1 && o.y >= y0 && o.y <= y1;
    if (inside)
    {
        const float t_x = (d.x > 1e-12f) ? (x1 - o.x) / d.x : ((d.x < -1e-12f) ? (x0 - o.x) / d.x : INFINITY);
        const float t_y = (d.y > 1e-12f) ? (y1 - o.y) / d.y : ((d.y < -1e-12f) ? (y0 - o.y) / d.y : INFINITY);
        const float t_wall = fminf(t_x, t_y);
        if (t_wall <= end)
        {
            end = t_wall;
            hit = true;
        }
    }
    else
    {
        return false; // Outside the grid: the walls face inward and there are no blocks out there to meet
    }

    // The footprint walls of absent cells, cell by cell along the ray (Amanatides and Woo's grid traversal): a wall has no
    // top, so the ray meets one where it enters its cell.
    int col = (int)floorf(o.x - x0);
    int row = (int)floorf(o.y - y0);
    col = col >= space->columns ? space->columns - 1 : col;
    row = row >= space->rows ? space->rows - 1 : row;
    const int step_x = (d.x > 0.0f) ? 1 : -1;
    const int step_y = (d.y > 0.0f) ? 1 : -1;
    // The t of the next cell edge across x and across y, and the t one cell's width takes.
    const float delta_x = (fabsf(d.x) > 1e-12f) ? 1.0f / fabsf(d.x) : INFINITY;
    const float delta_y = (fabsf(d.y) > 1e-12f) ? 1.0f / fabsf(d.y) : INFINITY;
    float next_x = (fabsf(d.x) > 1e-12f) ? ((x0 + (float)(col + (step_x > 0 ? 1 : 0))) - o.x) / d.x : INFINITY;
    float next_y = (fabsf(d.y) > 1e-12f) ? ((y0 + (float)(row + (step_y > 0 ? 1 : 0))) - o.y) / d.y : INFINITY;
    float t_enter = 0.0f;
    const int max_cells = space->columns + space->rows + 2;
    for (int n = 0; n < max_cells && t_enter <= end; n++)
    {
        if (World3d_IsFootprintWall(space, col, row))
        {
            end = t_enter;
            hit = true;
            break;
        }
        // On to the neighbouring cell across whichever edge comes first.
        if (next_x < next_y)
        {
            t_enter = next_x;
            next_x += delta_x;
            col += step_x;
        }
        else
        {
            t_enter = next_y;
            next_y += delta_y;
            row += step_y;
        }
        if (col < 0 || row < 0 || col >= space->columns || row >= space->rows)
        {
            break; // Out of the grid: the border wall (found above) is what it meets
        }
    }
    // The volume's cells (a matter grid in the world's own frame, so the ray is already in its frame), up to whatever
    // was met so far.
    const MatterGrid *volume = World3d_Volume(world);
    float t_volume = 0.0f;
    if (volume && volume->solid_count > 0 && MatterGrid_RayCast(volume, o, d, end, &t_volume) && t_volume <= end)
    {
        end = t_volume;
        hit = true;
    }
    if (hit && out_t)
    {
        *out_t = end;
    }
    return hit;
}

// Where `ray` first meets a cell of `grid`, the cells of the matter body `body`: the ray is turned into the body's axes
// (the grid's frame) and walked through the cells, so it passes through holes the hull would stop at.
static bool RayHitsCells(const Body3d *body, const MatterGrid *grid, Ray3d ray, float *out_t)
{
    const Basis3d axes = Quaternion_ToBasis(body->orientation);
    const Vector3d from_body = VectorDiff_3d(ray.origin, body->position);
    // Projecting onto the orthonormal axes turns both vectors without scaling them, so t keeps its meaning.
    const Vector3d origin = Basis3d_TransposeMultiplyVector(axes, from_body);
    const Vector3d direction = Basis3d_TransposeMultiplyVector(axes, ray.direction);
    return MatterGrid_RayCast(grid, origin, direction, INFINITY, out_t);
}

int World3d_RayCastPieces(const Body3d *body, Ray3d ray, float *out_t)
{
    int best = -1;
    float best_t = INFINITY;
    const MatterGrid *cells = body ? CellsOf(body) : NULL;
    int hull = -1; // The piece reported for a hit on the cells
    for (int p = 0; body && p < body->piece_count; p++)
    {
        if (IsDerivedHull(body, p, cells != NULL))
        {
            hull = p;
            continue; // A matter body is hit where its cells are (below), not by its hull
        }
        const Body3dPiecePose pose = Body3d_PiecePose(body, p);
        float t = 0.0f;
        const bool hit = (pose.shape == BODY3D_SHAPE_SPHERE) ? RayHitsSphere(&pose, ray, &t) : RayHitsPrism(&pose, ray, &t);
        if (hit && t < best_t)
        {
            best_t = t;
            best = p;
        }
    }
    // A matter body is hit where its cells are, not its hull (which fills holes and dents, and can sit a little inside
    // the outermost cells): the nearer of the cells and the real pieces it has besides. The hull piece is still the piece
    // reported for a hit on the cells, as the editors pick pieces.
    if (cells)
    {
        float t = 0.0f;
        if (body->piece_count > 0 && RayHitsCells(body, cells, ray, &t) && t < best_t)
        {
            best_t = t;
            best = (hull >= 0) ? hull : 0;
        }
    }
    if (best >= 0 && out_t)
    {
        *out_t = best_t;
    }
    return best;
}

int World3d_RayCast(const World3d *world3d, Ray3d ray, EntityStatusFlags required_status, float *out_t)
{
    return World3d_RayCastExcept(world3d, ray, required_status, -1, out_t);
}
int World3d_RayCastExcept(const World3d *world3d, Ray3d ray, EntityStatusFlags required_status, int skip_index, float *out_t)
{
    if (!world3d)
    {
        return -1;
    }
    int best = -1;
    float best_t = INFINITY;
    for (int i = 0; i < world3d->bodies.count; i++)
    {
        const Body3d *body = &BODIES(world3d)[i];
        if (i == skip_index || (body->flags.status_flags & required_status) != required_status)
        {
            continue; // The ray passes through it (picking: not SELECTABLE)
        }
        // The nearest piece the ray enters is where it enters the body.
        float t = 0.0f;
        if (World3d_RayCastPieces(body, ray, &t) >= 0 && t < best_t)
        {
            best_t = t;
            best = i;
        }
    }
    if (best >= 0 && out_t)
    {
        *out_t = best_t;
    }
    return best;
}

EntityId World3d_PickBodyInWorld(const World3d *world, Ray3d local_ray, float *out_t)
{
    if (!world)
    {
        return INVALID_ENTITY_ID;
    }
    float t = 0.0f;
    // Only bodies that can be picked, as 2D picking takes only ALIVE and SELECTABLE entities.
    int index = World3d_RayCast(world, local_ray, ENTITY_STATUS_FLAG_ALIVE | ENTITY_STATUS_FLAG_SELECTABLE, &t);
    if (index < 0 || BODIES(world)[index].id == INVALID_ENTITY_ID)
    {
        return INVALID_ENTITY_ID;
    }
    if (out_t)
    {
        *out_t = t;
    }
    return BODIES(world)[index].id;
}
EntityId World3d_PickBody(const Universe *u, Ray3d source_ray, float *out_t)
{
    EntityId best = INVALID_ENTITY_ID;
    float best_t = INFINITY;
    for (int i = 0; u && i < u->world_count; i++)
    {
        const World3d *world = World_AsConst3d(&u->worlds[i].base);
        if (!world || !Universe_IsWorldVisible(u, &world->base))
        {
            continue;
        }
        // The ray in the world's local space (the same t names the same point in both, so hits compare directly).
        Ray3d local;
        if (!World3d_RayToLocal(world, source_ray, &local))
        {
            continue;
        }
        float t = 0.0f;
        EntityId id = World3d_PickBodyInWorld(world, local, &t);
        if (id != INVALID_ENTITY_ID && t < best_t)
        {
            best_t = t;
            best = id;
        }
    }
    if (best != INVALID_ENTITY_ID && out_t)
    {
        *out_t = best_t;
    }
    return best;
}
bool World3d_PickVolumeCell(const World3d *world, Ray3d ray, float max_t, World3dCellPick *out)
{
    const MatterGrid *volume = World3d_Volume(world);
    const Vector3d o = ray.origin;
    const Vector3d d = ray.direction;
    const float length = VectorMagnitude_3d(d);
    if (!volume || !out || !(length > 1e-12f) || !(max_t >= 0.0f))
    {
        return false;
    }
    // A step a thousandth of a cell along the ray, either side of a hit point, lands in the cell met or the one before.
    const Vector3d nudge = VectorScale_3d(d, 1e-3f / length);
    float best = max_t;
    bool found = false;
    float t = 0.0f;
    if (volume->solid_count > 0 && MatterGrid_RayCast(volume, o, d, best, &t))
    {
        const Vector3d p = VectorDiff_3d(Ray3d_PointAt(ray, t), volume->origin);
        const Vector3d in = VectorSum_3d(p, nudge);
        const Vector3d before = VectorDiff_3d(p, nudge);
        *out = (World3dCellPick){.t = t, .on_floor = false,
                                 .hit = {(int)floorf(in.x), (int)floorf(in.y), (int)floorf(in.z)},
                                 .place = {(int)floorf(before.x), (int)floorf(before.y), (int)floorf(before.z)}};
        best = t;
        found = true;
    }
    // The floor, from above, over the grid's rectangle.
    if (d.z < -1e-12f)
    {
        const float t_floor = -o.z / d.z;
        const Vector3d p = VectorDiff_3d(Ray3d_PointAt(ray, t_floor), volume->origin);
        const int col = (int)floorf(p.x), row = (int)floorf(p.y);
        if (t_floor >= 0.0f && t_floor < best && col >= 0 && row >= 0 && col < volume->dim_x && row < volume->dim_y)
        {
            *out = (World3dCellPick){.t = t_floor, .on_floor = true, .place = {col, row, 0}};
            found = true;
        }
    }
    return found;
}
bool World3d_IsDrawnBlock(const Space2d *space, int col, int row)
{
    // Present and solid: the cells the volume's layer 0 holds. Absent cells are footprint walls, which draw nothing.
    if (col < 0 || row < 0 || col >= space->columns || row >= space->rows)
    {
        return false;
    }
    const int index = (row * space->columns) + col;
    const Cell *cell = (const Cell *)((const char *)space->cells.items + ((size_t)index * space->cells.elem_bytes));
    return Cell_IsPresent(space, index) && (cell->flags & CELL_FLAG_SOLID) != 0;
}
// Clips the parameter range [*t_in, *t_out] to where origin + t * direction lies within lo .. hi on one axis (the slab
// test). False when nothing is left.
static bool ClipRaySlab(float origin, float direction, float lo, float hi, float *t_in, float *t_out)
{
    if (fabsf(direction) <= 1e-12f)
    {
        return origin >= lo && origin <= hi; // Parallel to the slab: inside it for every t, or never
    }
    float a = (lo - origin) / direction;
    float b = (hi - origin) / direction;
    *t_in = fmaxf(*t_in, fminf(a, b));
    *t_out = fminf(*t_out, fmaxf(a, b));
    return *t_in <= *t_out;
}
bool World3d_RayCastGrid(const Space2d *space, Ray3d ray, float max_t, World3dGridHit *out)
{
    if (!space || !out || space->columns <= 0 || space->rows <= 0 || !(max_t >= 0.0f))
    {
        return false;
    }
    const Vector3d o = ray.origin;
    const Vector3d d = ray.direction;
    if (!isfinite(o.x) || !isfinite(o.y) || !isfinite(o.z) || !isfinite(d.x) || !isfinite(d.y) || !isfinite(d.z) ||
        (d.x == 0.0f && d.y == 0.0f && d.z == 0.0f))
    {
        return false;
    }
    const float x0 = space->grid_origin.x;
    const float y0 = space->grid_origin.y;
    // Both the floor and the blocks lie over the grid rectangle, so only the part of the ray inside it matters.
    float t_in = 0.0f;
    float t_out = max_t;
    if (!ClipRaySlab(o.x, d.x, x0, x0 + (float)space->columns, &t_in, &t_out) ||
        !ClipRaySlab(o.y, d.y, y0, y0 + (float)space->rows, &t_in, &t_out))
    {
        return false;
    }
    // The floor plane z = 0 within that span (met from either side).
    float t_floor = INFINITY;
    if (fabsf(d.z) > 1e-12f)
    {
        const float t = -o.z / d.z;
        if (t >= t_in && t <= t_out)
        {
            t_floor = t;
        }
    }
    // The span of t during which the ray is within the blocks' height 0 .. WORLD3D_BLOCK_HEIGHT.
    float tz_lo = -INFINITY;
    float tz_hi = INFINITY;
    bool within_height = true;
    if (fabsf(d.z) > 1e-12f)
    {
        const float a = -o.z / d.z;
        const float b = (WORLD3D_BLOCK_HEIGHT - o.z) / d.z;
        tz_lo = fminf(a, b);
        tz_hi = fmaxf(a, b);
    }
    else
    {
        within_height = o.z >= 0.0f && o.z <= WORLD3D_BLOCK_HEIGHT;
    }
    // The blocks, cell by cell along the ray (Amanatides and Woo's grid traversal, as World3d_RayCastStatic does, but
    // starting wherever the ray enters the grid). In each cell the ray spends t_enter .. t_leave; a drawn block there
    // is met where that span overlaps the height span.
    float t_block = INFINITY;
    int block_col = 0;
    int block_row = 0;
    if (within_height)
    {
        const float px = o.x + (d.x * t_in);
        const float py = o.y + (d.y * t_in);
        int col = (int)floorf(px - x0);
        int row = (int)floorf(py - y0);
        col = col < 0 ? 0 : (col >= space->columns ? space->columns - 1 : col);
        row = row < 0 ? 0 : (row >= space->rows ? space->rows - 1 : row);
        const int step_x = (d.x > 0.0f) ? 1 : -1;
        const int step_y = (d.y > 0.0f) ? 1 : -1;
        const float delta_x = (fabsf(d.x) > 1e-12f) ? 1.0f / fabsf(d.x) : INFINITY;
        const float delta_y = (fabsf(d.y) > 1e-12f) ? 1.0f / fabsf(d.y) : INFINITY;
        float next_x = (fabsf(d.x) > 1e-12f) ? ((x0 + (float)(col + (step_x > 0 ? 1 : 0))) - o.x) / d.x : INFINITY;
        float next_y = (fabsf(d.y) > 1e-12f) ? ((y0 + (float)(row + (step_y > 0 ? 1 : 0))) - o.y) / d.y : INFINITY;
        float t_enter = t_in;
        const int max_cells = space->columns + space->rows + 2;
        for (int n = 0; n < max_cells && t_enter <= t_out && t_enter <= t_floor; n++)
        {
            const float t_leave = fminf(fminf(next_x, next_y), t_out);
            if (World3d_IsDrawnBlock(space, col, row))
            {
                const float lo = fmaxf(t_enter, tz_lo);
                const float hi = fminf(t_leave, tz_hi);
                if (lo <= hi)
                {
                    t_block = lo;
                    block_col = col;
                    block_row = row;
                    break;
                }
            }
            // On to the neighbouring cell across whichever edge comes first.
            if (next_x < next_y)
            {
                t_enter = next_x;
                next_x += delta_x;
                col += step_x;
            }
            else
            {
                t_enter = next_y;
                next_y += delta_y;
                row += step_y;
            }
            if (col < 0 || row < 0 || col >= space->columns || row >= space->rows)
            {
                break; // Left the grid
            }
        }
    }
    // The nearer of the block and the floor (a block's hit wins a tie: it stands on that floor).
    if (t_block <= t_floor && isfinite(t_block))
    {
        *out = (World3dGridHit){t_block, Ray3d_PointAt(ray, t_block), block_col, block_row};
        return true;
    }
    if (isfinite(t_floor))
    {
        const Vector3d point = Ray3d_PointAt(ray, t_floor);
        int col = (int)floorf(point.x - x0);
        int row = (int)floorf(point.y - y0);
        col = col < 0 ? 0 : (col >= space->columns ? space->columns - 1 : col);
        row = row < 0 ? 0 : (row >= space->rows ? space->rows - 1 : row);
        *out = (World3dGridHit){t_floor, point, col, row};
        return true;
    }
    return false;
}
bool World3d_HitBeats(float t_b, int depth_b, float t_best, int depth_best)
{
    const float eps = WORLD3D_PICK_EPSILON * fmaxf(1.0f, t_best);
    if (fabsf(t_b - t_best) <= eps)
    {
        return depth_b >= depth_best; // A tie: the deeper world (equal depth: the later one, drawn on top)
    }
    return t_b < t_best;
}
bool World3d_GroundBlocksHit(bool ground_valid, float t_ground, float t_hit, bool ground_xy_in_footprint)
{
    // The ground is met first (by more than rounding) and not through the world's own opening in it.
    const float eps = WORLD3D_PICK_EPSILON * fmaxf(1.0f, t_hit);
    return ground_valid && t_ground >= 0.0f && t_ground < t_hit - eps && !ground_xy_in_footprint;
}

bool World3d_RayToLocal(const World3d *world, Ray3d source_ray, Ray3d *out_local)
{
    return world && World_RayToLocal(&world->base, source_ray, out_local);
}
bool World_RayToLocal(const World *world, Ray3d source_ray, Ray3d *out_local)
{
    // The origin is a point (w = 1); the direction a vector (w = 0), not renormalised, so t is kept.
    Matrix4x4 to_local;
    if (!world || !out_local || !Matrix4x4_Invert(World_LocalToRootMatrix(world), &to_local))
    {
        return false;
    }
    Vector4d o = Matrix4x4_MultiplyVector(to_local, (Vector4d){source_ray.origin.x, source_ray.origin.y, source_ray.origin.z, 1.0f});
    Vector4d d = Matrix4x4_MultiplyVector(to_local, (Vector4d){source_ray.direction.x, source_ray.direction.y,
                                                               source_ray.direction.z, 0.0f});
    *out_local = (Ray3d){{o.x, o.y, o.z}, {d.x, d.y, d.z}};
    return true;
}
