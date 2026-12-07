/**********************************************************************************************
*
WORLD 3D MODULE (implementation)
*
The fixed-step rigid-body solver of 3D worlds (see world3d.h for the step and the static surroundings).
*
**********************************************************************************************/
#include "world/world3d.h"

#include <math.h>
#include "common/log.h"
#include "math/coordinate_space.h" // Space2d, Cell, Cell_IsPresent, CELL_FLAG_SOLID
#include "memory/cmemory.h"
#include "world/world.h"
#include "world/world_kind.h"

// Contact key kinds (the top four bits of a key, so a key is never 0).
enum
{
    KEY_KIND_PAIR = 1,
    KEY_KIND_FLOOR = 2,
    KEY_KIND_WALL = 3,
    KEY_KIND_BLOCK = 4
};

// Contact features below 8 are a box's own corners (against a plane); this names a sphere's.
#define FEATURE_SPHERE 16      // A sphere's single contact

// A contact key: its kind, body A, the other side (body B, the wall or the cell) and the feature. Keys depend only on
// indices, so a contact is matched from step to step while the same corner touches the same thing.
static uint64_t ContactKey3d(int kind, int body_a, int other, int feature)
{
    return ((uint64_t)kind << 60) | ((uint64_t)(body_a & 0xFFFFFF) << 36) | ((uint64_t)(other & 0xFFFFFF) << 12) |
           (uint64_t)(feature & 0xFFF);
}

// The smallest power of two >= value (at least `minimum`), and its log2.
static int NextPow2(int value, int minimum, int *out_log2)
{
    int capacity = minimum;
    int log2 = 0;
    while ((1 << log2) < capacity)
    {
        log2++;
    }
    while ((1 << log2) < value && log2 < 30)
    {
        log2++;
    }
    *out_log2 = log2;
    return 1 << log2;
}

// Grow an array of `element_bytes` elements to at least `needed` (doubling). False when memory runs out (the array is
// then unchanged).
static bool GrowArray(void **items, int *capacity, int needed, size_t element_bytes)
{
    if (needed <= *capacity)
    {
        return true;
    }
    int fresh = (*capacity > 0) ? *capacity : 16;
    while (fresh < needed)
    {
        fresh *= 2;
    }
    void *grown = TryAllocateBytes((size_t)fresh * element_bytes);
    if (!grown)
    {
        return false;
    }
    if (*items)
    {
        MemoryCopy(grown, *items, (size_t)(*capacity) * element_bytes);
        Deallocate(items, (size_t)(*capacity) * element_bytes);
    }
    *items = grown;
    *capacity = fresh;
    return true;
}

//----------------------------------------------------------------------------------
// Life cycle
//----------------------------------------------------------------------------------

bool World3d_AttachToWorld(World2d *world)
{
    if (!world || world->kind == WORLD_KIND_3D || (world->universe && world == &world->universe->root_world))
    {
        return false;
    }
    World3d *world3d = (World3d *)TryAllocateBytes(sizeof(World3d));
    if (!world3d)
    {
        LOG_ERROR("World3d_AttachToWorld: out of memory.\n");
        return false;
    }
    // The 2D solver's settings (Kp, beta, slop, restitution threshold ...), with twice its velocity iterations: a face
    // resting on a face has four contacts here where the 2D engine has one, and a stack of four cubes settles to rest
    // at K = 8 but still rocks at K = 4 (measured, .agents/tasks/3d-engine-phase3/world3d_test.c).
    world3d->config = ContactSolverConfig_Default();
    world3d->config.velocity_iterations = 8;
    // The static world's material is the world's container material (its walls and solid cells in 2D).
    world3d->restitution = world->grid_space.object.restitution;
    world3d->friction = world->grid_space.object.friction;
    world->world3d = world3d;
    world->kind = WORLD_KIND_3D;
    return true;
}

void World3d_Destroy(World3d **world3d)
{
    if (!world3d || !*world3d)
    {
        return;
    }
    World3d *w = *world3d;
    if (w->bodies)
    {
        Deallocate((void **)&w->bodies, (size_t)w->body_capacity * sizeof(Body3d));
    }
    if (w->contacts)
    {
        Deallocate((void **)&w->contacts, (size_t)w->contact_capacity * sizeof(Contact3d));
    }
    if (w->warm)
    {
        Deallocate((void **)&w->warm, (size_t)w->warm_capacity * sizeof(World3dWarm));
    }
    if (w->inv_inertia)
    {
        Deallocate((void **)&w->inv_inertia, (size_t)w->scratch_capacity * sizeof(Basis3d));
    }
    if (w->position_delta)
    {
        Deallocate((void **)&w->position_delta, (size_t)w->scratch_capacity * sizeof(Vector3d));
    }
    Deallocate((void **)world3d, sizeof(World3d));
}

int World3d_AddBody(World3d *world3d, const Body3d *body)
{
    if (!world3d || !body || world3d->body_count >= WORLD3D_MAX_BODIES ||
        !GrowArray((void **)&world3d->bodies, &world3d->body_capacity, world3d->body_count + 1, sizeof(Body3d)))
    {
        return -1;
    }
    world3d->bodies[world3d->body_count] = *body;
    return world3d->body_count++;
}

//----------------------------------------------------------------------------------
// Detection
//----------------------------------------------------------------------------------

// What a step's detection needs to know about the world around the bodies.
typedef struct StaticWorld
{
    const Space2d *space;
    float origin_x; // World-local corner of the grid
    float origin_y;
    float restitution;
    float friction;
} StaticWorld;

bool World3d_IsBlockCell(const Space2d *space, int col, int row)
{
    if (col < 0 || row < 0 || col >= space->columns || row >= space->rows)
    {
        return true;
    }
    int index = (row * space->columns) + col;
    if (!Cell_IsPresent(space, index))
    {
        return true;
    }
    const Cell *cell = (const Cell *)((const char *)space->cells.items + ((size_t)index * space->cells.elem_bytes));
    return (cell->flags & CELL_FLAG_SOLID) != 0;
}

// Add one contact (body_b < 0 for the static world); dropped when memory runs out.
static void EmitContact(World3d *w, int body_a, int body_b, Vector3d normal, Vector3d point, float depth, uint64_t key)
{
    if (depth <= 0.0f || !GrowArray((void **)&w->contacts, &w->contact_capacity, w->contact_count + 1, sizeof(Contact3d)))
    {
        return;
    }
    w->contacts[w->contact_count++] =
        (Contact3d){.body_a = body_a, .body_b = body_b, .normal = normal, .point = point, .depth0 = depth, .key = key};
}

// Body `index` against the plane dot(n, p) = d (n points out of the solid side): a sphere's lowest point, or each box
// corner, below it is a contact.
static void CollidePlane(World3d *w, int index, Vector3d n, float d, int key_kind, int key_other)
{
    const Body3d *body = &w->bodies[index];
    float centre_height = VectorDot_3d(n, body->position) - d;
    if (centre_height > Body3d_BoundingRadius(body))
    {
        return;
    }
    if (body->shape == BODY3D_SHAPE_SPHERE)
    {
        float radius = body->half_extents.x;
        Vector3d point = VectorDiff_3d(body->position, VectorScale_3d(n, radius));
        EmitContact(w, index, -1, n, point, radius - centre_height, ContactKey3d(key_kind, index, key_other, FEATURE_SPHERE));
        return;
    }
    Vector3d corners[8];
    Body3d_BoxCorners(body, corners);
    for (int k = 0; k < 8; k++)
    {
        float height = VectorDot_3d(n, corners[k]) - d;
        if (height < 0.0f)
        {
            EmitContact(w, index, -1, n, corners[k], -height, ContactKey3d(key_kind, index, key_other, k));
        }
    }
}

// The nearest face of an axis-aligned block through which the point `p` (inside it) can leave: the open faces only
// (`open` bit 0..5: -x, +x, -y, +y, -z, +z). False when no face is open. Writes the face's outward normal and depth.
static bool NearestOpenFace(Vector3d p, Vector3d min, Vector3d max, unsigned open, Vector3d *out_normal, float *out_depth)
{
    const float depths[6] = {p.x - min.x, max.x - p.x, p.y - min.y, max.y - p.y, p.z - min.z, max.z - p.z};
    const Vector3d normals[6] = {{-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}};
    int best = -1;
    for (int f = 0; f < 6; f++)
    {
        if ((open & (1u << f)) && (best < 0 || depths[f] < depths[best]))
        {
            best = f;
        }
    }
    if (best < 0)
    {
        return false;
    }
    *out_normal = normals[best];
    *out_depth = depths[best];
    return true;
}

// ---- Box against box (separating axes) ------------------------------------------------------------------------------
// Two boxes touch only if their shadows overlap on every one of 15 axes: the three face directions of each and the nine
// cross products of an edge of one with an edge of the other. The axis with the least overlap is the contact normal.
// When it is a face direction, that face is the reference face: the other box's face that most opposes it (the
// incident face) is clipped to the reference face's sides, and each clipped corner below the reference face is a
// contact, so a box resting on another gets up to four. When it is an edge pair, the closest points of the two edges
// give one contact. Faces are preferred over edges (and A's faces over B's) unless clearly worse, so a resting contact
// does not flicker between them.

// An oriented box: centre, unit axes and half extents.
typedef struct Obb
{
    Vector3d centre;
    Vector3d axis[3];
    float half[3];
} Obb;

// The oriented box of a box body.
static Obb ObbOfBody(const Body3d *body)
{
    Basis3d r = Quaternion_ToBasis(body->orientation);
    return (Obb){body->position, {r.basis_u, r.basis_v, r.basis_w},
                 {body->half_extents.x, body->half_extents.y, body->half_extents.z}};
}

// Half the length of a box's shadow on the unit axis `l`.
static float ObbProjection(const Obb *box, Vector3d l)
{
    return (box->half[0] * fabsf(VectorDot_3d(box->axis[0], l))) + (box->half[1] * fabsf(VectorDot_3d(box->axis[1], l))) +
           (box->half[2] * fabsf(VectorDot_3d(box->axis[2], l)));
}

// The sign of x, with 0 counted as +.
static float SignOf(float x)
{
    return (x < 0.0f) ? -1.0f : 1.0f;
}

// A point of a clipped face with an id that names it the same way every step (for warm starting): 0..3 an incident
// face corner, 4 + 4 * plane + corner a crossing of the clip plane `plane` on the edge leaving that corner.
typedef struct ClipPoint
{
    Vector3d p;
    int id;
} ClipPoint;

// Clip the polygon `in` (count points) to the half-space dot(p - origin, n) <= limit (clip plane number `plane`);
// returns the points kept (<= 8). A point on the plane is kept once, and an edge only makes a new point when it truly
// crosses (one end each side), so a face lying exactly along a side keeps the same points from step to step.
static int ClipPolygon(const ClipPoint *in, int count, Vector3d origin, Vector3d n, float limit, int plane, ClipPoint *out)
{
    int kept = 0;
    for (int i = 0; i < count; i++)
    {
        const ClipPoint *p = &in[i];
        const ClipPoint *q = &in[(i + 1) % count];
        float dp = VectorDot_3d(VectorDiff_3d(p->p, origin), n) - limit;
        float dq = VectorDot_3d(VectorDiff_3d(q->p, origin), n) - limit;
        if (dp <= 0.0f && kept < 8)
        {
            out[kept++] = *p;
        }
        if (((dp < 0.0f && dq > 0.0f) || (dp > 0.0f && dq < 0.0f)) && kept < 8)
        {
            // The edge crosses the plane: keep the crossing point, named by the plane and the edge's first corner.
            out[kept++] = (ClipPoint){VectorSum_3d(p->p, VectorScale_3d(VectorDiff_3d(q->p, p->p), dp / (dp - dq))),
                                      4 + (4 * plane) + (p->id & 3)};
        }
    }
    return kept;
}

// Box A (body_a) against box B (body_b, or the static world when < 0), with contacts keyed from `key_base`. Only the
// faces of B set in `b_faces` (bit 2k: its -axis k face, bit 2k + 1: its +axis k face) may be the contact face (a
// block's face against another block is inside the solid), and edge contacts are used only when `edges` is set.
static void CollideBoxes(World3d *w, int body_a, int body_b, const Obb *a, const Obb *b, unsigned b_faces, bool edges,
                         uint64_t key_base)
{
    const Vector3d t = VectorDiff_3d(b->centre, a->centre); // From A toward B
    float best_face_a = INFINITY, best_face_b = INFINITY, best_edge = INFINITY;
    int face_a = -1, face_b = -1, edge_i = -1, edge_j = -1;
    Vector3d edge_axis = {0};

    // A's and B's face directions.
    for (int i = 0; i < 3; i++)
    {
        float along = VectorDot_3d(t, a->axis[i]);
        float overlap = ObbProjection(a, a->axis[i]) + ObbProjection(b, a->axis[i]) - fabsf(along);
        if (overlap < 0.0f)
        {
            return;
        }
        // The push this face would give A (from B toward A) must not come out of a closed face of B: one whose outward
        // normal it nearly follows.
        Vector3d push = VectorScale_3d(a->axis[i], -SignOf(along));
        bool allowed = true;
        for (int m = 0; m < 3 && allowed; m++)
        {
            float follow = VectorDot_3d(push, b->axis[m]);
            unsigned face_bit = 1u << ((2 * m) + ((follow > 0.0f) ? 1 : 0));
            allowed = !(fabsf(follow) > 0.7f && !(b_faces & face_bit));
        }
        if (allowed && overlap < best_face_a)
        {
            best_face_a = overlap;
            face_a = i;
        }
    }
    for (int j = 0; j < 3; j++)
    {
        float along = VectorDot_3d(t, b->axis[j]);
        float overlap = ObbProjection(a, b->axis[j]) + ObbProjection(b, b->axis[j]) - fabsf(along);
        if (overlap < 0.0f)
        {
            return;
        }
        // The face of B toward A: A lies on B's - side along this axis when t (A to B) points along +axis.
        unsigned face_bit = 1u << ((2 * j) + ((along > 0.0f) ? 0 : 1));
        if ((b_faces & face_bit) && overlap < best_face_b)
        {
            best_face_b = overlap;
            face_b = j;
        }
    }
    // Edge pairs.
    for (int i = 0; i < 3; i++)
    {
        for (int j = 0; j < 3; j++)
        {
            Vector3d l = VectorCross_3d(a->axis[i], b->axis[j]);
            float length = VectorMagnitude_3d(l);
            if (length < 0.05f)
            {
                // (Nearly) parallel edges, within about 3 degrees: their cross product's direction is mostly rounding
                // error, so it is left to the face directions, which cover it.
                continue;
            }
            l = VectorScale_3d(l, 1.0f / length);
            float overlap = ObbProjection(a, l) + ObbProjection(b, l) - fabsf(VectorDot_3d(t, l));
            if (overlap < 0.0f)
            {
                return;
            }
            if (edges && overlap < best_edge)
            {
                best_edge = overlap;
                edge_i = i;
                edge_j = j;
                edge_axis = l;
            }
        }
    }

    // Choose: A's face, else B's face when clearly less overlapped, else an edge pair when clearly less than both.
    const float face_tolerance = 0.98f;
    const float edge_tolerance = 0.95f;
    const float absolute_tolerance = 0.005f;
    bool use_b = face_b >= 0 && best_face_b < (face_tolerance * best_face_a) - absolute_tolerance;
    float best_face = use_b ? best_face_b : best_face_a;
    if (edge_i >= 0 && best_edge < (edge_tolerance * best_face) - absolute_tolerance)
    {
        // Edge against edge: the edge of each box furthest toward the other, along the axis.
        Vector3d n = VectorScale_3d(edge_axis, SignOf(VectorDot_3d(t, edge_axis))); // From A toward B
        Vector3d pa = a->centre;
        Vector3d pb = b->centre;
        for (int k = 0; k < 3; k++)
        {
            if (k != edge_i)
            {
                pa = VectorSum_3d(pa, VectorScale_3d(a->axis[k], a->half[k] * SignOf(VectorDot_3d(a->axis[k], n))));
            }
            if (k != edge_j)
            {
                pb = VectorSum_3d(pb, VectorScale_3d(b->axis[k], -b->half[k] * SignOf(VectorDot_3d(b->axis[k], n))));
            }
        }
        // The closest points of the two edge lines pa + s da and pb + u db, kept on the edges.
        Vector3d da = a->axis[edge_i];
        Vector3d db = b->axis[edge_j];
        Vector3d r = VectorDiff_3d(pa, pb);
        float dot_ab = VectorDot_3d(da, db);
        float denominator = 1.0f - (dot_ab * dot_ab);
        float s = (denominator > 1e-6f) ? ((dot_ab * VectorDot_3d(db, r)) - VectorDot_3d(da, r)) / denominator : 0.0f;
        s = fminf(fmaxf(s, -a->half[edge_i]), a->half[edge_i]);
        float u = fminf(fmaxf(VectorDot_3d(db, VectorSum_3d(r, VectorScale_3d(da, s))), -b->half[edge_j]), b->half[edge_j]);
        Vector3d on_a = VectorSum_3d(pa, VectorScale_3d(da, s));
        Vector3d on_b = VectorSum_3d(pb, VectorScale_3d(db, u));
        EmitContact(w, body_a, body_b, VectorScale_3d(n, -1.0f), VectorScale_3d(VectorSum_3d(on_a, on_b), 0.5f), best_edge,
                    key_base | (uint64_t)((2 << 10) | ((edge_i * 3) + edge_j)));
        return;
    }

    if ((use_b ? face_b : face_a) < 0)
    {
        return; // Every face that could push is closed (the box is inside the solid between blocks)
    }

    // Face contact: the reference box's face toward the incident box.
    const Obb *ref = use_b ? b : a;
    const Obb *inc = use_b ? a : b;
    const int k = use_b ? face_b : face_a;
    Vector3d to_inc = VectorDiff_3d(inc->centre, ref->centre);
    float side = SignOf(VectorDot_3d(to_inc, ref->axis[k]));
    Vector3d n_ref = VectorScale_3d(ref->axis[k], side); // Out of the reference face, toward the incident box
    Vector3d face_centre = VectorSum_3d(ref->centre, VectorScale_3d(n_ref, ref->half[k]));
    const int ku = (k + 1) % 3;
    const int kv = (k + 2) % 3;

    // The incident face: the incident box's face most against n_ref, as four corners in order.
    int j = 0;
    for (int m = 1; m < 3; m++)
    {
        if (fabsf(VectorDot_3d(inc->axis[m], n_ref)) > fabsf(VectorDot_3d(inc->axis[j], n_ref)))
        {
            j = m;
        }
    }
    Vector3d inc_centre =
        VectorSum_3d(inc->centre, VectorScale_3d(inc->axis[j], -inc->half[j] * SignOf(VectorDot_3d(inc->axis[j], n_ref))));
    Vector3d iu = VectorScale_3d(inc->axis[(j + 1) % 3], inc->half[(j + 1) % 3]);
    Vector3d iv = VectorScale_3d(inc->axis[(j + 2) % 3], inc->half[(j + 2) % 3]);
    ClipPoint polygon[8] = {{VectorSum_3d(inc_centre, VectorSum_3d(iu, iv)), 0},
                            {VectorSum_3d(inc_centre, VectorDiff_3d(iv, iu)), 1},
                            {VectorDiff_3d(inc_centre, VectorSum_3d(iu, iv)), 2},
                            {VectorSum_3d(inc_centre, VectorDiff_3d(iu, iv)), 3}};
    ClipPoint clipped[8];
    int count = 4;
    // Clip it to the reference face's four sides.
    count = ClipPolygon(polygon, count, face_centre, ref->axis[ku], ref->half[ku], 0, clipped);
    count = ClipPolygon(clipped, count, face_centre, VectorScale_3d(ref->axis[ku], -1.0f), ref->half[ku], 1, polygon);
    count = ClipPolygon(polygon, count, face_centre, ref->axis[kv], ref->half[kv], 2, clipped);
    count = ClipPolygon(clipped, count, face_centre, VectorScale_3d(ref->axis[kv], -1.0f), ref->half[kv], 3, polygon);

    // Each point below the reference face is a contact, half way between the two surfaces. The normal from B toward A
    // is the reference normal when B is the reference box, else its reverse.
    Vector3d normal = use_b ? n_ref : VectorScale_3d(n_ref, -1.0f);
    const int face_id = (k * 2) + (side > 0.0f ? 1 : 0);
    for (int p = 0; p < count; p++)
    {
        float separation = VectorDot_3d(VectorDiff_3d(polygon[p].p, face_centre), n_ref);
        if (separation < 0.0f)
        {
            Vector3d point = VectorDiff_3d(polygon[p].p, VectorScale_3d(n_ref, 0.5f * separation));
            EmitContact(w, body_a, body_b, normal, point, -separation,
                        key_base | (uint64_t)(((use_b ? 1 : 0) << 10) | (face_id << 5) | polygon[p].id));
        }
    }
}

// Body `index` against the block of cell (col, row). A sphere touches its nearest point (or, when its centre is inside,
// leaves by the nearest open face); a box is collided as a box against the block (CollideBoxes), with only the block's
// open faces as contact faces. Faces against other blocks are closed (see World3d_IsBlockCell).
static void CollideBlock(World3d *w, const StaticWorld *world, int index, int col, int row)
{
    const Body3d *body = &w->bodies[index];
    const Space2d *space = world->space;
    const int cell = (row * space->columns) + col;
    Vector3d min = {world->origin_x + (float)col, world->origin_y + (float)row, 0.0f};
    Vector3d max = {min.x + 1.0f, min.y + 1.0f, WORLD3D_BLOCK_HEIGHT};
    // Open faces: the four sides where the neighbour is not a block, and the top (the bottom stands on the floor).
    unsigned open = (1u << 5);
    open |= World3d_IsBlockCell(space, col - 1, row) ? 0u : (1u << 0);
    open |= World3d_IsBlockCell(space, col + 1, row) ? 0u : (1u << 1);
    open |= World3d_IsBlockCell(space, col, row - 1) ? 0u : (1u << 2);
    open |= World3d_IsBlockCell(space, col, row + 1) ? 0u : (1u << 3);

    if (body->shape == BODY3D_SHAPE_SPHERE)
    {
        const Vector3d c = body->position;
        const float radius = body->half_extents.x;
        Vector3d nearest = {fminf(fmaxf(c.x, min.x), max.x), fminf(fmaxf(c.y, min.y), max.y), fminf(fmaxf(c.z, min.z), max.z)};
        Vector3d gap = VectorDiff_3d(c, nearest);
        float distance = VectorMagnitude_3d(gap);
        if (distance >= radius)
        {
            return;
        }
        Vector3d normal;
        float depth;
        if (distance > 1e-6f)
        {
            normal = VectorScale_3d(gap, 1.0f / distance);
            depth = radius - distance;
        }
        else if (NearestOpenFace(c, min, max, open, &normal, &depth))
        {
            depth += radius;
        }
        else
        {
            return;
        }
        EmitContact(w, index, -1, normal, nearest, depth, ContactKey3d(KEY_KIND_BLOCK, index, cell, FEATURE_SPHERE));
        return;
    }

    // A box: box against the block, as a box of its own (edges are not used: a block's edges meet other blocks or the
    // floor, and its faces carry every contact a resting or sliding box needs).
    Obb box = ObbOfBody(body);
    Obb block = {{(min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f, (min.z + max.z) * 0.5f},
                 {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}},
                 {0.5f, 0.5f, WORLD3D_BLOCK_HEIGHT * 0.5f}};
    CollideBoxes(w, index, -1, &box, &block, open, false, ContactKey3d(KEY_KIND_BLOCK, index, cell, 0));
}

// Body `index` against the static world: the floor, the four border walls, and the blocks its bounds overlap.
static void CollideStatic(World3d *w, const StaticWorld *world, int index)
{
    const Body3d *body = &w->bodies[index];
    const Space2d *space = world->space;
    const float x0 = world->origin_x;
    const float y0 = world->origin_y;
    const float x1 = x0 + (float)space->columns;
    const float y1 = y0 + (float)space->rows;

    CollidePlane(w, index, (Vector3d){0.0f, 0.0f, 1.0f}, 0.0f, KEY_KIND_FLOOR, 0);
    CollidePlane(w, index, (Vector3d){1.0f, 0.0f, 0.0f}, x0, KEY_KIND_WALL, 0);
    CollidePlane(w, index, (Vector3d){-1.0f, 0.0f, 0.0f}, -x1, KEY_KIND_WALL, 1);
    CollidePlane(w, index, (Vector3d){0.0f, 1.0f, 0.0f}, y0, KEY_KIND_WALL, 2);
    CollidePlane(w, index, (Vector3d){0.0f, -1.0f, 0.0f}, -y1, KEY_KIND_WALL, 3);

    // Blocks: the cells under the body's bounding sphere, when it reaches down into the blocks' height.
    const float reach = Body3d_BoundingRadius(body);
    if (body->position.z - reach >= WORLD3D_BLOCK_HEIGHT)
    {
        return;
    }
    int col_min = (int)floorf(body->position.x - reach - x0);
    int col_max = (int)floorf(body->position.x + reach - x0);
    int row_min = (int)floorf(body->position.y - reach - y0);
    int row_max = (int)floorf(body->position.y + reach - y0);
    col_min = col_min < 0 ? 0 : col_min;
    row_min = row_min < 0 ? 0 : row_min;
    col_max = col_max >= space->columns ? space->columns - 1 : col_max;
    row_max = row_max >= space->rows ? space->rows - 1 : row_max;
    for (int row = row_min; row <= row_max; row++)
    {
        for (int col = col_min; col <= col_max; col++)
        {
            if (World3d_IsBlockCell(space, col, row))
            {
                CollideBlock(w, world, index, col, row);
            }
        }
    }
}

// A sphere `s` against a box `x`: the normal from the box toward the sphere, the contact point and the depth. False
// when they do not touch.
static bool SphereBoxContact(const Body3d *s, const Body3d *x, Vector3d *out_normal, Vector3d *out_point, float *out_depth)
{
    Basis3d r = Quaternion_ToBasis(x->orientation);
    Vector3d d = VectorDiff_3d(s->position, x->position);
    Vector3d local = {VectorDot_3d(d, r.basis_u), VectorDot_3d(d, r.basis_v), VectorDot_3d(d, r.basis_w)};
    const Vector3d h = x->half_extents;
    Vector3d nearest = {fminf(fmaxf(local.x, -h.x), h.x), fminf(fmaxf(local.y, -h.y), h.y), fminf(fmaxf(local.z, -h.z), h.z)};
    Vector3d gap = VectorDiff_3d(local, nearest);
    float distance = VectorMagnitude_3d(gap);
    const float radius = s->half_extents.x;
    if (distance >= radius)
    {
        return false;
    }
    Vector3d normal_local;
    if (distance > 1e-6f)
    {
        normal_local = VectorScale_3d(gap, 1.0f / distance);
        *out_depth = radius - distance;
    }
    else
    {
        // The centre is inside the box: out through the nearest face.
        float depth[3] = {h.x - fabsf(local.x), h.y - fabsf(local.y), h.z - fabsf(local.z)};
        int axis = (depth[0] < depth[1]) ? ((depth[0] < depth[2]) ? 0 : 2) : ((depth[1] < depth[2]) ? 1 : 2);
        const float side[3] = {local.x, local.y, local.z};
        normal_local = (Vector3d){axis == 0 ? 1.0f : 0.0f, axis == 1 ? 1.0f : 0.0f, axis == 2 ? 1.0f : 0.0f};
        normal_local = VectorScale_3d(normal_local, side[axis] >= 0.0f ? 1.0f : -1.0f);
        *out_depth = radius + depth[axis];
    }
    *out_normal = Basis3d_MultiplyVector(r, normal_local);
    *out_point = VectorSum_3d(x->position, Basis3d_MultiplyVector(r, nearest));
    return true;
}

// Bodies a and b (a < b) against each other, when their bounding spheres meet.
static void CollidePair(World3d *w, int a, int b)
{
    const Body3d *body_a = &w->bodies[a];
    const Body3d *body_b = &w->bodies[b];
    Vector3d between = VectorDiff_3d(body_a->position, body_b->position);
    float reach = Body3d_BoundingRadius(body_a) + Body3d_BoundingRadius(body_b);
    if (VectorDot_3d(between, between) >= reach * reach)
    {
        return;
    }
    const uint64_t pair = ContactKey3d(KEY_KIND_PAIR, a, b, 0);

    if (body_a->shape == BODY3D_SHAPE_SPHERE && body_b->shape == BODY3D_SHAPE_SPHERE)
    {
        float distance = VectorMagnitude_3d(between);
        float radii = body_a->half_extents.x + body_b->half_extents.x;
        if (distance < radii && distance > 1e-6f)
        {
            Vector3d normal = VectorScale_3d(between, 1.0f / distance); // From B toward A
            Vector3d point = VectorSum_3d(body_b->position, VectorScale_3d(normal, body_b->half_extents.x));
            EmitContact(w, a, b, normal, point, radii - distance, pair | FEATURE_SPHERE);
        }
        return;
    }
    if (body_a->shape == BODY3D_SHAPE_SPHERE || body_b->shape == BODY3D_SHAPE_SPHERE)
    {
        // Sphere against box; the normal is found from the box toward the sphere, so it is flipped when A is the box.
        bool a_is_sphere = body_a->shape == BODY3D_SHAPE_SPHERE;
        Vector3d normal, point;
        float depth;
        if (SphereBoxContact(a_is_sphere ? body_a : body_b, a_is_sphere ? body_b : body_a, &normal, &point, &depth))
        {
            EmitContact(w, a, b, a_is_sphere ? normal : VectorScale_3d(normal, -1.0f), point, depth, pair | FEATURE_SPHERE);
        }
        return;
    }

    // Box against box, every face and edge allowed.
    Obb box_a = ObbOfBody(body_a);
    Obb box_b = ObbOfBody(body_b);
    CollideBoxes(w, a, b, &box_a, &box_b, 0x3Fu, true, pair);
}

//----------------------------------------------------------------------------------
// Solve
//----------------------------------------------------------------------------------

// Two unit tangents at right angles to the unit normal n and to each other (chosen the same way every step, so warm
// started friction impulses keep their meaning).
static void TangentsOf(Vector3d n, Vector3d *out_t1, Vector3d *out_t2)
{
    Vector3d helper = (fabsf(n.x) < 0.57f) ? (Vector3d){1.0f, 0.0f, 0.0f} : (Vector3d){0.0f, 1.0f, 0.0f};
    *out_t1 = VectorNormalize_3d(VectorCross_3d(n, helper));
    *out_t2 = VectorCross_3d(n, *out_t1);
}

// 1 / the effective mass of the contact along direction `dir`: how much the bodies' relative speed along it changes
// per unit impulse (inverse masses plus the turning each arm adds). 0 when nothing can move.
static float InverseEffectiveMass(const World3d *w, const Contact3d *k, Vector3d dir)
{
    const Body3d *a = &w->bodies[k->body_a];
    float sum = a->inv_mass +
                VectorDot_3d(dir, VectorCross_3d(Basis3d_MultiplyVector(w->inv_inertia[k->body_a], VectorCross_3d(k->arm_a, dir)),
                                                 k->arm_a));
    if (k->body_b >= 0)
    {
        const Body3d *b = &w->bodies[k->body_b];
        sum += b->inv_mass +
               VectorDot_3d(dir, VectorCross_3d(Basis3d_MultiplyVector(w->inv_inertia[k->body_b], VectorCross_3d(k->arm_b, dir)),
                                                k->arm_b));
    }
    return (sum > 1e-9f) ? 1.0f / sum : 0.0f;
}

// The relative velocity of A against B at the contact.
static Vector3d RelativeVelocity(const World3d *w, const Contact3d *k)
{
    Vector3d v = Body3d_PointVelocity(&w->bodies[k->body_a], k->point);
    if (k->body_b >= 0)
    {
        v = VectorDiff_3d(v, Body3d_PointVelocity(&w->bodies[k->body_b], k->point));
    }
    return v;
}

// Apply impulse `p` at the contact: + to A, - to B.
static void ApplyContactImpulse(World3d *w, const Contact3d *k, Vector3d p)
{
    Body3d_ApplyImpulse(&w->bodies[k->body_a], p, k->point, &w->inv_inertia[k->body_a]);
    if (k->body_b >= 0)
    {
        Body3d_ApplyImpulse(&w->bodies[k->body_b], VectorScale_3d(p, -1.0f), k->point, &w->inv_inertia[k->body_b]);
    }
}

// Find last step's impulses for `key`, or NULL.
static const World3dWarm *FindWarm(const World3d *w, uint64_t key)
{
    if (!w->warm || w->warm_capacity <= 0)
    {
        return NULL;
    }
    uint32_t mask = (uint32_t)w->warm_capacity - 1u;
    uint32_t h = ContactWarm_Hash(key, w->warm_log2); // The 2D warm table's hash
    for (int probe = 0; probe < w->warm_capacity; probe++)
    {
        const World3dWarm *entry = &w->warm[h];
        if (entry->key == key)
        {
            return entry;
        }
        if (entry->key == 0u)
        {
            return NULL;
        }
        h = (h + 1u) & mask;
    }
    return NULL;
}

// Rebuild the warm table from this step's contacts (load at most a half). On a failed allocation the table is
// emptied, so the next step simply starts cold.
static void StoreWarm(World3d *w)
{
    int log2 = 0;
    int capacity = NextPow2(w->contact_count * 2, 64, &log2);
    if (capacity != w->warm_capacity)
    {
        if (w->warm)
        {
            Deallocate((void **)&w->warm, (size_t)w->warm_capacity * sizeof(World3dWarm));
        }
        w->warm = (World3dWarm *)TryAllocateBytes((size_t)capacity * sizeof(World3dWarm));
        w->warm_capacity = w->warm ? capacity : 0;
        w->warm_log2 = log2;
        if (!w->warm)
        {
            return;
        }
    }
    else
    {
        MemorySet(w->warm, 0, (size_t)capacity * sizeof(World3dWarm));
    }
    uint32_t mask = (uint32_t)capacity - 1u;
    for (int i = 0; i < w->contact_count; i++)
    {
        const Contact3d *k = &w->contacts[i];
        uint32_t h = ContactWarm_Hash(k->key, log2);
        while (w->warm[h].key != 0u && w->warm[h].key != k->key)
        {
            h = (h + 1u) & mask;
        }
        w->warm[h] = (World3dWarm){k->key, k->lambda_n, k->lambda_t1, k->lambda_t2};
    }
}

// Work out each contact's arms, tangents, effective masses, material and bounce target, and warm start it.
static void PrepareContacts(World3d *w, const StaticWorld *world)
{
    const ContactSolverConfig *config = &w->config;
    for (int i = 0; i < w->contact_count; i++)
    {
        Contact3d *k = &w->contacts[i];
        const Body3d *a = &w->bodies[k->body_a];
        const Body3d *b = (k->body_b >= 0) ? &w->bodies[k->body_b] : NULL;
        k->arm_a = VectorDiff_3d(k->point, a->position);
        k->arm_b = b ? VectorDiff_3d(k->point, b->position) : ZERO_VECTOR_3D;
        TangentsOf(k->normal, &k->tangent1, &k->tangent2);
        k->mass_n = InverseEffectiveMass(w, k, k->normal);
        k->mass_t1 = InverseEffectiveMass(w, k, k->tangent1);
        k->mass_t2 = InverseEffectiveMass(w, k, k->tangent2);

        // Materials combine by geometric mean, as in the 2D engine (a 0.9 body on a 0.4 wall bounces at about 0.6).
        float restitution = sqrtf(a->restitution * (b ? b->restitution : world->restitution));
        k->friction = sqrtf(a->friction * (b ? b->friction : world->friction));
        // Bounce only above the restitution threshold, so resting contacts (about g * dt of closing speed) stay still.
        // Measured here, before any contact is warm started, so the bounce answers the bodies' own approach and not
        // another contact's stored push.
        float closing = VectorDot_3d(k->normal, RelativeVelocity(w, k));
        k->bias = (closing < -config->restitution_threshold) ? -restitution * closing : 0.0f;
    }

    // Warm start: last step's impulses for each contact, applied now; the iterations only correct the change.
    for (int i = 0; i < w->contact_count; i++)
    {
        Contact3d *k = &w->contacts[i];
        const World3dWarm *warm = FindWarm(w, k->key);
        w->warm_hits += warm ? 1 : 0;
        k->lambda_n = warm ? warm->lambda_n : 0.0f;
        k->lambda_t1 = warm ? warm->lambda_t1 : 0.0f;
        k->lambda_t2 = warm ? warm->lambda_t2 : 0.0f;
        if (warm)
        {
            Vector3d p = VectorSum_3d(VectorScale_3d(k->normal, k->lambda_n),
                                      VectorSum_3d(VectorScale_3d(k->tangent1, k->lambda_t1),
                                                   VectorScale_3d(k->tangent2, k->lambda_t2)));
            ApplyContactImpulse(w, k, p);
        }
    }
}

// One contact's friction along a tangent: the impulse that stops sliding along it, the accumulated total clamped to
// the Coulomb limit (friction x the normal impulse).
static void SolveFriction(World3d *w, Contact3d *k, Vector3d tangent, float mass, float *lambda)
{
    float speed = VectorDot_3d(tangent, RelativeVelocity(w, k));
    float limit = k->friction * k->lambda_n;
    float total = fminf(fmaxf(*lambda - (speed * mass), -limit), limit);
    float delta = total - *lambda;
    *lambda = total;
    ApplyContactImpulse(w, k, VectorScale_3d(tangent, delta));
}

// The velocity iterations: friction, then the normal impulse that removes the closing speed (or reaches the bounce
// target), its accumulated total kept >= 0 (a contact pushes, never pulls).
static void VelocityIterations(World3d *w)
{
    for (int iteration = 0; iteration < w->config.velocity_iterations; iteration++)
    {
        for (int i = 0; i < w->contact_count; i++)
        {
            Contact3d *k = &w->contacts[i];
            SolveFriction(w, k, k->tangent1, k->mass_t1, &k->lambda_t1);
            SolveFriction(w, k, k->tangent2, k->mass_t2, &k->lambda_t2);
            float speed = VectorDot_3d(k->normal, RelativeVelocity(w, k));
            float total = fmaxf(k->lambda_n - ((speed - k->bias) * k->mass_n), 0.0f);
            float delta = total - k->lambda_n;
            k->lambda_n = total;
            ApplyContactImpulse(w, k, VectorScale_3d(k->normal, delta));
        }
    }
}

// The position iterations (NGS, as in the 2D solver): each contact's remaining overlap is tracked by projection
// (depth now = depth at detection - n . (dp_a - dp_b)), and a fraction of what is above the slop is removed by moving
// the bodies apart in proportion to their inverse masses (no speed is added, so no energy is injected).
static void PositionIterations(World3d *w)
{
    const ContactSolverConfig *config = &w->config;
    for (int iteration = 0; iteration < config->position_iterations; iteration++)
    {
        for (int i = 0; i < w->contact_count; i++)
        {
            const Contact3d *k = &w->contacts[i];
            const Body3d *a = &w->bodies[k->body_a];
            const float inv_b = (k->body_b >= 0) ? w->bodies[k->body_b].inv_mass : 0.0f;
            const float weights = a->inv_mass + inv_b;
            if (weights <= 0.0f)
            {
                continue;
            }
            Vector3d moved = w->position_delta[k->body_a];
            if (k->body_b >= 0)
            {
                moved = VectorDiff_3d(moved, w->position_delta[k->body_b]);
            }
            float depth = k->depth0 - VectorDot_3d(k->normal, moved);
            float correction = fminf(config->position_beta * (depth - config->linear_slop), config->max_correction);
            if (correction <= 0.0f)
            {
                continue;
            }
            float share = correction / weights;
            w->position_delta[k->body_a] =
                VectorSum_3d(w->position_delta[k->body_a], VectorScale_3d(k->normal, share * a->inv_mass));
            if (k->body_b >= 0)
            {
                w->position_delta[k->body_b] =
                    VectorDiff_3d(w->position_delta[k->body_b], VectorScale_3d(k->normal, share * inv_b));
            }
        }
    }
}

// Grow the per-body scratch arrays (inverse inertia and position deltas) together to at least `count`. False when
// memory runs out (both are then unchanged).
static bool GrowScratch(World3d *w, int count)
{
    if (count <= w->scratch_capacity)
    {
        return true;
    }
    int capacity = w->scratch_capacity > 0 ? w->scratch_capacity : 16;
    while (capacity < count)
    {
        capacity *= 2;
    }
    Basis3d *inertia = (Basis3d *)TryAllocateBytes((size_t)capacity * sizeof(Basis3d));
    Vector3d *deltas = (Vector3d *)TryAllocateBytes((size_t)capacity * sizeof(Vector3d));
    if (!inertia || !deltas)
    {
        if (inertia)
        {
            Deallocate((void **)&inertia, (size_t)capacity * sizeof(Basis3d));
        }
        if (deltas)
        {
            Deallocate((void **)&deltas, (size_t)capacity * sizeof(Vector3d));
        }
        return false;
    }
    if (w->inv_inertia)
    {
        Deallocate((void **)&w->inv_inertia, (size_t)w->scratch_capacity * sizeof(Basis3d));
    }
    if (w->position_delta)
    {
        Deallocate((void **)&w->position_delta, (size_t)w->scratch_capacity * sizeof(Vector3d));
    }
    w->inv_inertia = inertia;
    w->position_delta = deltas;
    w->scratch_capacity = capacity;
    return true;
}

// One fixed step of the whole world (see world3d.h).
static void Step(World3d *w, const StaticWorld *world, Vector3d gravity, float dt)
{
    const int count = w->body_count;
    if (count <= 0 || !GrowScratch(w, count))
    {
        return;
    }
    MemorySet(w->position_delta, 0, (size_t)count * sizeof(Vector3d));

    // 1. Gravity, and this step's world-space inverse inertia of each body.
    for (int i = 0; i < count; i++)
    {
        Body3d *body = &w->bodies[i];
        if (body->inv_mass > 0.0f)
        {
            body->linear_velocity = VectorSum_3d(body->linear_velocity, VectorScale_3d(gravity, dt));
        }
        w->inv_inertia[i] = Body3d_WorldInverseInertia(body);
    }

    // 2. Detect.
    w->contact_count = 0;
    for (int i = 0; i < count; i++)
    {
        if (w->bodies[i].inv_mass > 0.0f)
        {
            CollideStatic(w, world, i);
        }
        for (int j = i + 1; j < count; j++)
        {
            if (w->bodies[i].inv_mass > 0.0f || w->bodies[j].inv_mass > 0.0f)
            {
                CollidePair(w, i, j);
            }
        }
    }

    // 3 to 5. Warm start, velocity iterations, position iterations.
    w->warm_hits = 0;
    PrepareContacts(w, world);
    VelocityIterations(w);
    PositionIterations(w);

    // 6. Integrate, with the position phase's correction, and keep the impulses for the next step.
    for (int i = 0; i < count; i++)
    {
        Body3d *body = &w->bodies[i];
        if (body->inv_mass <= 0.0f)
        {
            continue;
        }
        body->position = VectorSum_3d(body->position,
                                      VectorSum_3d(VectorScale_3d(body->linear_velocity, dt), w->position_delta[i]));
        body->orientation = Quaternion_Integrate(body->orientation, body->angular_velocity, dt);
    }
    StoreWarm(w);
}

void World3d_Update(World2d *world, float frame_dt)
{
    World3d *w = world ? world->world3d : NULL;
    if (!w || !(frame_dt > 0.0f))
    {
        return;
    }
    StaticWorld surroundings = {&world->grid_space.space, world->grid_space.space.grid_origin.x,
                                world->grid_space.space.grid_origin.y, w->restitution, w->friction};
    // The 2D world's two pulls: in-plane along +y, and the height pull, which in 3D is along -z.
    Vector3d gravity = {0.0f, world->gravity, -world->height_gravity};

    // Fixed steps: the frame's time is owed, and paid off one step at a time. A frame slower than WORLD3D_MAX_STEPS
    // steps drops the rest, so the world runs slow rather than spiralling.
    w->accumulator += frame_dt;
    int steps = 0;
    while (w->accumulator >= WORLD3D_FIXED_STEP && steps < WORLD3D_MAX_STEPS)
    {
        Step(w, &surroundings, gravity, WORLD3D_FIXED_STEP);
        w->accumulator -= WORLD3D_FIXED_STEP;
        steps++;
    }
    if (w->accumulator >= WORLD3D_FIXED_STEP)
    {
        w->accumulator = 0.0f;
    }
}
