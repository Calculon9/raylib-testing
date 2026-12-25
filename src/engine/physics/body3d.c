/**********************************************************************************************
*
BODY 3D MODULE (implementation)
*
**********************************************************************************************/
#include "physics/body3d.h"

#include <math.h>
#include <string.h>            // memcmp (the convex store's lookups)
#include "memory/cmemory.h"    // TryAllocateBytes / Deallocate / MemorySet (the convex store)
#include "physics/newtonoid.h" // NEWTONOID_DEFAULT_LINE_WIDTH / NEWTONOID_MAX_LINE_WIDTH (a 2D entity's outline rules)

// Whether every component of v is finite.
static bool Vector3dIsFinite(Vector3d v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

// The diagonal matrix with d on its diagonal.
static Basis3d DiagonalBasis(Vector3d d)
{
    return (Basis3d){{d.x, 0.0f, 0.0f}, {0.0f, d.y, 0.0f}, {0.0f, 0.0f, d.z}};
}

// The z of the cross product (b - a) x (c - a): > 0 when a, b, c turn counter-clockwise.
static float Turn(Vector2d a, Vector2d b, Vector2d c)
{
    return ((b.x - a.x) * (c.y - a.y)) - ((b.y - a.y) * (c.x - a.x));
}

// Most points ConvexHull2d takes: every piece's outline seen from above (the whole body's outline wraps them all).
#define HULL2D_MAX_POINTS (BODY3D_MAX_PIECES * BODY3D_MAX_OUTLINE_POINTS)

// The convex hull of `count` points into `out` (counter-clockwise, no collinear corners), by the monotone chain:
// sort the points by x (then y), build the lower hull left to right and the upper hull right to left, each time
// dropping the last corner while it does not turn left. Returns the hull's corner count (0 for invalid input).
static int ConvexHull2d(const Vector2d *points, int count, Vector2d *out)
{
    if (count < 3 || count > HULL2D_MAX_POINTS)
    {
        return 0;
    }
    Vector2d sorted[HULL2D_MAX_POINTS];
    for (int i = 0; i < count; i++)
    {
        // Insertion sort: a few dozen points at most in practice.
        Vector2d p = points[i];
        int j = i;
        while (j > 0 && (sorted[j - 1].x > p.x || (sorted[j - 1].x == p.x && sorted[j - 1].y > p.y)))
        {
            sorted[j] = sorted[j - 1];
            j--;
        }
        sorted[j] = p;
    }
    Vector2d hull[2 * HULL2D_MAX_POINTS];
    int k = 0;
    for (int i = 0; i < count; i++) // Lower hull
    {
        while (k >= 2 && Turn(hull[k - 2], hull[k - 1], sorted[i]) <= 1e-9f)
        {
            k--;
        }
        hull[k++] = sorted[i];
    }
    for (int i = count - 2, lower = k + 1; i >= 0; i--) // Upper hull
    {
        while (k >= lower && Turn(hull[k - 2], hull[k - 1], sorted[i]) <= 1e-9f)
        {
            k--;
        }
        hull[k++] = sorted[i];
    }
    k--; // The last point repeats the first
    for (int i = 0; i < k; i++)
    {
        out[i] = hull[i];
    }
    return (k >= 3) ? k : 0;
}

// The area integrals of a counter-clockwise polygon about the origin, summed over its edges (each edge with the origin
// is a triangle of signed area cross / 2): the area, the first moments (for the centroid) and the second moments
// sum_x2 = integral of x^2, sum_y2 = of y^2, sum_xy = of x y over the area.
typedef struct PolygonMoments
{
    float area, first_x, first_y, sum_x2, sum_y2, sum_xy;
} PolygonMoments;

static PolygonMoments PolygonMomentsOf(const Vector2d *p, int count)
{
    PolygonMoments m = {0};
    for (int i = 0; i < count; i++)
    {
        Vector2d a = p[i];
        Vector2d b = p[(i + 1) % count];
        float cross = (a.x * b.y) - (b.x * a.y);
        m.area += cross * 0.5f;
        m.first_x += (a.x + b.x) * cross / 6.0f;
        m.first_y += (a.y + b.y) * cross / 6.0f;
        m.sum_x2 += ((a.x * a.x) + (a.x * b.x) + (b.x * b.x)) * cross / 12.0f;
        m.sum_y2 += ((a.y * a.y) + (a.y * b.y) + (b.y * b.y)) * cross / 12.0f;
        m.sum_xy += ((a.x * b.y) + (2.0f * a.x * a.y) + (2.0f * b.x * b.y) + (b.x * a.y)) * cross / 24.0f;
    }
    return m;
}

// The sum of two 3x3 matrices.
static Basis3d BasisSum(Basis3d a, Basis3d b)
{
    return (Basis3d){VectorSum_3d(a.basis_u, b.basis_u), VectorSum_3d(a.basis_v, b.basis_v),
                     VectorSum_3d(a.basis_w, b.basis_w)};
}

// A 3x3 matrix scaled by s.
static Basis3d BasisScale(Basis3d a, float s)
{
    return (Basis3d){VectorScale_3d(a.basis_u, s), VectorScale_3d(a.basis_v, s), VectorScale_3d(a.basis_w, s)};
}

// The parallel-axis term of a unit mass at offset d from the centre: |d|^2 E - d d^T (columns are basis_u, v, w).
static Basis3d ParallelAxisTerm(Vector3d d)
{
    const float dd = VectorDot_3d(d, d);
    return (Basis3d){{dd - (d.x * d.x), -(d.y * d.x), -(d.z * d.x)},
                     {-(d.x * d.y), dd - (d.y * d.y), -(d.z * d.y)},
                     {-(d.x * d.z), -(d.y * d.z), dd - (d.z * d.z)}};
}

// ---- Convex pieces: the 3D convex hull and its mass properties ------------------------------------------------------

// The plane through three points (unit normal `n` and offset dot(n, p) = d); false when they are (nearly) in a line.
static bool PlaneOfPoints(Vector3d a, Vector3d b, Vector3d c, Vector3d *out_n, float *out_d)
{
    Vector3d n = VectorCross_3d(VectorDiff_3d(b, a), VectorDiff_3d(c, a));
    float length = VectorMagnitude_3d(n);
    if (!(length > 1e-12f))
    {
        return false;
    }
    *out_n = VectorScale_3d(n, 1.0f / length);
    *out_d = VectorDot_3d(*out_n, a);
    return true;
}

// Order the face corners `ids` (count of them, all on the plane with outward normal `n`) counter-clockwise seen from
// outside, keeping only true corners: their 2D convex hull in the plane (u, v = n x u), so a point inside the face or
// part way along one of its edges is dropped. Returns the corner count (written back into `ids`).
static int OrderFaceCorners(const Vector3d *points, int *ids, int count, Vector3d n)
{
    // A basis of the plane: u along any direction not parallel to n, v = n x u (counter-clockwise about n).
    Vector3d helper = (fabsf(n.x) < 0.9f) ? (Vector3d){1.0f, 0.0f, 0.0f} : (Vector3d){0.0f, 1.0f, 0.0f};
    Vector3d u = VectorNormalize_3d(VectorCross_3d(helper, n));
    Vector3d v = VectorCross_3d(n, u);
    Vector2d flat[BODY3D_MAX_CONVEX_POINTS];
    Vector2d hull[BODY3D_MAX_CONVEX_POINTS];
    for (int i = 0; i < count; i++)
    {
        flat[i] = (Vector2d){VectorDot_3d(points[ids[i]], u), VectorDot_3d(points[ids[i]], v)};
    }
    int corners = ConvexHull2d(flat, count, hull);
    // Map each hull corner back to its point (the hull copies the 2D points exactly).
    int ordered[BODY3D_MAX_CONVEX_POINTS];
    for (int k = 0; k < corners; k++)
    {
        for (int i = 0; i < count; i++)
        {
            if (flat[i].x == hull[k].x && flat[i].y == hull[k].y)
            {
                ordered[k] = ids[i];
                break;
            }
        }
    }
    for (int k = 0; k < corners; k++)
    {
        ids[k] = ordered[k];
    }
    return corners;
}

// Build the solid of a convex piece from its corners (`convex->points`, point_count of them): the 3D convex hull,
// found by testing every plane through three points for one with all the points on one side (at most 24 points, so
// the 2,024 triples are cheap, and this runs only when a piece is made). Planes found more than once are one face;
// each face's corners are put in order (OrderFaceCorners); corners on no face are dropped and the rest renumbered;
// edges are read off the face loops and grouped by direction. Duplicate points (within a hair) are merged first. False
// when the points span no volume (fewer than four, or all in one plane) or the limits are passed.
static bool BuildConvexSolid(Body3dConvex *convex)
{
    // Merge duplicate points; the tolerance follows the points' spread.
    Vector3d points[BODY3D_MAX_CONVEX_POINTS];
    int count = 0;
    float spread = 0.0f;
    for (int i = 0; i < convex->point_count; i++)
    {
        spread = fmaxf(spread, VectorMagnitude_3d(VectorDiff_3d(convex->points[i], convex->points[0])));
    }
    const float eps = fmaxf(spread, 1e-3f) * 1e-4f;
    for (int i = 0; i < convex->point_count && i < BODY3D_MAX_CONVEX_POINTS; i++)
    {
        bool duplicate = false;
        for (int k = 0; k < count && !duplicate; k++)
        {
            duplicate = VectorMagnitude_3d(VectorDiff_3d(points[k], convex->points[i])) < eps;
        }
        if (!duplicate && Vector3dIsFinite(convex->points[i]))
        {
            points[count++] = convex->points[i];
        }
    }
    if (count < 4)
    {
        return false;
    }

    // Every supporting plane (all points on its inner side), once each.
    Vector3d face_n[BODY3D_MAX_CONVEX_FACES];
    float face_d[BODY3D_MAX_CONVEX_FACES];
    int faces = 0;
    for (int i = 0; i < count; i++)
    {
        for (int j = i + 1; j < count; j++)
        {
            for (int k = j + 1; k < count; k++)
            {
                Vector3d n;
                float d;
                if (!PlaneOfPoints(points[i], points[j], points[k], &n, &d))
                {
                    continue;
                }
                bool above = false, below = false;
                for (int m = 0; m < count && !(above && below); m++)
                {
                    float s = VectorDot_3d(n, points[m]) - d;
                    above = above || s > eps;
                    below = below || s < -eps;
                }
                if (above && below)
                {
                    continue; // Points on both sides: not a face
                }
                if (above)
                {
                    n = VectorScale_3d(n, -1.0f); // Outward is away from the points
                    d = -d;
                }
                bool known = false;
                for (int f = 0; f < faces && !known; f++)
                {
                    known = VectorDot_3d(face_n[f], n) > 1.0f - 1e-5f && fabsf(face_d[f] - d) < eps * 4.0f;
                }
                if (!known)
                {
                    if (faces >= BODY3D_MAX_CONVEX_FACES)
                    {
                        return false;
                    }
                    face_n[faces] = n;
                    face_d[faces] = d;
                    faces++;
                }
            }
        }
    }
    if (faces < 4)
    {
        return false; // Flat: no volume
    }

    // Each face's corners in order, then the corners used, renumbered.
    int loop[BODY3D_MAX_CONVEX_FACES][BODY3D_MAX_CONVEX_POINTS];
    int loop_count[BODY3D_MAX_CONVEX_FACES];
    int used_faces = 0;
    for (int f = 0; f < faces; f++)
    {
        int ids[BODY3D_MAX_CONVEX_POINTS];
        int on = 0;
        for (int m = 0; m < count; m++)
        {
            if (fabsf(VectorDot_3d(face_n[f], points[m]) - face_d[f]) <= eps * 4.0f)
            {
                ids[on++] = m;
            }
        }
        on = (on >= 3) ? OrderFaceCorners(points, ids, on, face_n[f]) : 0;
        if (on >= 3)
        {
            for (int k = 0; k < on; k++)
            {
                loop[used_faces][k] = ids[k];
            }
            loop_count[used_faces++] = on;
        }
    }
    // The corners some face uses, renumbered in their given order, so a solid whose corners are all true corners keeps
    // every corner's index (the corner editor relies on this while a corner is dragged).
    bool used[BODY3D_MAX_CONVEX_POINTS] = {false};
    for (int f = 0; f < used_faces; f++)
    {
        for (int k = 0; k < loop_count[f]; k++)
        {
            used[loop[f][k]] = true;
        }
    }
    int remap[BODY3D_MAX_CONVEX_POINTS];
    Body3dConvex made = {0};
    for (int m = 0; m < count; m++)
    {
        remap[m] = used[m] ? made.point_count : -1;
        if (used[m])
        {
            made.points[made.point_count++] = points[m];
        }
    }
    // Faces and edges (each edge from the loop that runs it from its lower-numbered corner, so once).
    int index = 0;
    for (int f = 0; f < used_faces; f++)
    {
        if (index + loop_count[f] > 2 * BODY3D_MAX_CONVEX_EDGES)
        {
            return false;
        }
        made.face_first[made.face_count++] = (unsigned char)index;
        for (int k = 0; k < loop_count[f]; k++)
        {
            const int a = remap[loop[f][k]];
            const int b = remap[loop[f][(k + 1) % loop_count[f]]];
            made.face_index[index++] = (unsigned char)a;
            bool known = false;
            for (int e = 0; e < made.edge_count && !known; e++)
            {
                known = (made.edge_v0[e] == a && made.edge_v1[e] == b) || (made.edge_v0[e] == b && made.edge_v1[e] == a);
            }
            if (!known)
            {
                if (made.edge_count >= BODY3D_MAX_CONVEX_EDGES)
                {
                    return false;
                }
                made.edge_v0[made.edge_count] = (unsigned char)a;
                made.edge_v1[made.edge_count] = (unsigned char)b;
                made.edge_count++;
            }
        }
    }
    made.face_first[made.face_count] = (unsigned char)index;
    // Direction groups: an edge joins the first group whose first edge it runs parallel to (within about 0.06 deg).
    int group_rep[BODY3D_MAX_CONVEX_EDGES];
    for (int e = 0; e < made.edge_count; e++)
    {
        const Vector3d dir = VectorNormalize_3d(VectorDiff_3d(made.points[made.edge_v1[e]], made.points[made.edge_v0[e]]));
        int group = -1;
        for (int g = 0; g < made.group_count && group < 0; g++)
        {
            const int r = group_rep[g];
            const Vector3d rep = VectorNormalize_3d(VectorDiff_3d(made.points[made.edge_v1[r]], made.points[made.edge_v0[r]]));
            group = (VectorMagnitude_3d(VectorCross_3d(dir, rep)) < 1e-3f) ? g : -1;
        }
        if (group < 0)
        {
            group = made.group_count++;
            group_rep[group] = e;
        }
        made.edge_group[e] = (unsigned char)group;
    }
    *convex = made;
    return true;
}

Vector3d Body3d_ConvexFaceNormal(const Body3dConvex *convex, int face)
{
    // Newell's method: the sum over the loop's edges of the cross products' parts, which is the loop's area vector.
    Vector3d n = ZERO_VECTOR_3D;
    const int first = convex->face_first[face];
    const int count = convex->face_first[face + 1] - first;
    for (int k = 0; k < count; k++)
    {
        const Vector3d a = convex->points[convex->face_index[first + k]];
        const Vector3d b = convex->points[convex->face_index[first + ((k + 1) % count)]];
        n.x += (a.y - b.y) * (a.z + b.z);
        n.y += (a.z - b.z) * (a.x + b.x);
        n.z += (a.x - b.x) * (a.y + b.y);
    }
    return VectorNormalize_3d(n);
}

// The volume, centre and inertia per unit of mass (about that centre, in the piece's axes) of a made convex solid, by
// splitting it into tetrahedra from a point inside it (the corners' mean) to each face's triangle fan. For a
// tetrahedron with one corner at the origin and the others at w1, w2, w3, the second moment (covariance) matrix is
// det(w1 w2 w3) / 120 (sum w_i w_i^T + (sum w_i)(sum w_i)^T); summed, moved to the centre of mass (C - V m m^T), the
// inertia per unit volume is trace(C) E - C, and per unit mass that over V. False for a solid with no volume.
static bool ConvexMassProperties(const Body3dConvex *convex, float *out_volume, Vector3d *out_centre,
                                 Basis3d *out_unit_inertia)
{
    Vector3d inside = ZERO_VECTOR_3D;
    for (int i = 0; i < convex->point_count; i++)
    {
        inside = VectorSum_3d(inside, convex->points[i]);
    }
    inside = VectorScale_3d(inside, 1.0f / (float)convex->point_count);
    float volume = 0.0f;
    Vector3d first_moment = ZERO_VECTOR_3D;
    float c[3][3] = {{0}};
    for (int f = 0; f < convex->face_count; f++)
    {
        const int first = convex->face_first[f];
        const int count = convex->face_first[f + 1] - first;
        const Vector3d p0 = VectorDiff_3d(convex->points[convex->face_index[first]], inside);
        for (int k = 1; k + 1 < count; k++)
        {
            const Vector3d p1 = VectorDiff_3d(convex->points[convex->face_index[first + k]], inside);
            const Vector3d p2 = VectorDiff_3d(convex->points[convex->face_index[first + k + 1]], inside);
            const float det = VectorDot_3d(p0, VectorCross_3d(p1, p2)); // Six times the (outward-wound) volume
            volume += det / 6.0f;
            const Vector3d sum = VectorSum_3d(VectorSum_3d(p0, p1), p2);
            first_moment = VectorSum_3d(first_moment, VectorScale_3d(sum, det / 24.0f));
            const float w[3][3] = {{p0.x, p0.y, p0.z}, {p1.x, p1.y, p1.z}, {p2.x, p2.y, p2.z}};
            const float s[3] = {sum.x, sum.y, sum.z};
            for (int r = 0; r < 3; r++)
            {
                for (int q = 0; q < 3; q++)
                {
                    float term = s[r] * s[q];
                    for (int v = 0; v < 3; v++)
                    {
                        term += w[v][r] * w[v][q];
                    }
                    c[r][q] += det * term / 120.0f;
                }
            }
        }
    }
    if (!(volume > 1e-9f) || !isfinite(volume))
    {
        return false;
    }
    const Vector3d m = VectorScale_3d(first_moment, 1.0f / volume); // Centre of mass, from `inside`
    const float mv[3] = {m.x, m.y, m.z};
    for (int r = 0; r < 3; r++)
    {
        for (int q = 0; q < 3; q++)
        {
            c[r][q] -= volume * mv[r] * mv[q];
        }
    }
    const float trace = c[0][0] + c[1][1] + c[2][2];
    // Inertia per unit mass: (trace E - C) / V; Basis3d columns are basis_u, v, w (the matrix is symmetric).
    *out_unit_inertia = (Basis3d){{(trace - c[0][0]) / volume, -c[1][0] / volume, -c[2][0] / volume},
                                  {-c[0][1] / volume, (trace - c[1][1]) / volume, -c[2][1] / volume},
                                  {-c[0][2] / volume, -c[1][2] / volume, (trace - c[2][2]) / volume}};
    *out_volume = volume;
    *out_centre = VectorSum_3d(inside, m);
    return true;
}

//----------------------------------------------------------------------------------
// Shared convex solids (see body3d.h)
//----------------------------------------------------------------------------------
// Each solid is its own allocation (so a pointer to one stays put while the slot array grows); id = slot + 1. A hash
// table (open addressing, linear probing, a power of two at most half full) finds a solid by its corners, so the same
// solid is stored once. Freed slots are reused by later solids.

static Body3dConvex **s_convex = NULL; // Per slot: the solid, or NULL when free
static uint32_t *s_convex_hash = NULL; // Per slot: its corners' hash
static bool *s_convex_marked = NULL;   // Per slot: marked by the collection in progress
static int s_convex_slots = 0;         // Slots in use or freed (the highest id given out)
static int s_convex_capacity = 0;
static int s_convex_live = 0;          // Solids held
static int s_convex_live_after_collect = 0;
static Body3dConvexId *s_convex_table = NULL; // Hash table of ids (0 = empty)
static int s_convex_table_capacity = 0;

// FNV-1a over a solid's corner count and corners, as bytes (equal corners hash equal).
static uint32_t ConvexHash(const Body3dConvex *convex)
{
    uint32_t hash = 2166136261u;
    const unsigned char *bytes = (const unsigned char *)convex->points;
    const size_t length = (size_t)convex->point_count * sizeof(Vector3d);
    hash = (hash ^ (uint32_t)convex->point_count) * 16777619u;
    for (size_t i = 0; i < length; i++)
    {
        hash = (hash ^ bytes[i]) * 16777619u;
    }
    return hash;
}

// Put id `id` (with hash `hash`) into the hash table, which has room.
static void ConvexTableInsert(Body3dConvexId id, uint32_t hash)
{
    const uint32_t mask = (uint32_t)s_convex_table_capacity - 1u;
    uint32_t at = hash & mask;
    while (s_convex_table[at] != BODY3D_NO_CONVEX)
    {
        at = (at + 1u) & mask;
    }
    s_convex_table[at] = id;
}

// Rebuild the hash table at a capacity with room for every held solid at most half full. False when memory runs out
// (the old table is kept).
static bool ConvexTableRebuild(int wanted_live)
{
    int capacity = 64;
    while (capacity < wanted_live * 2)
    {
        capacity *= 2;
    }
    Body3dConvexId *table = (Body3dConvexId *)TryAllocateBytes((size_t)capacity * sizeof(Body3dConvexId));
    if (!table)
    {
        return false;
    }
    if (s_convex_table)
    {
        Deallocate((void **)&s_convex_table, (size_t)s_convex_table_capacity * sizeof(Body3dConvexId));
    }
    s_convex_table = table;
    s_convex_table_capacity = capacity;
    for (int slot = 0; slot < s_convex_slots; slot++)
    {
        if (s_convex[slot])
        {
            ConvexTableInsert((Body3dConvexId)(slot + 1), s_convex_hash[slot]);
        }
    }
    return true;
}

// Grow the per-slot arrays to at least `wanted` slots. False when memory runs out (nothing changed).
static bool ConvexGrowSlots(int wanted)
{
    if (wanted <= s_convex_capacity)
    {
        return true;
    }
    int capacity = (s_convex_capacity > 0) ? s_convex_capacity : 64;
    while (capacity < wanted)
    {
        capacity *= 2;
    }
    Body3dConvex **solids = (Body3dConvex **)TryAllocateBytes((size_t)capacity * sizeof(Body3dConvex *));
    uint32_t *hashes = (uint32_t *)TryAllocateBytes((size_t)capacity * sizeof(uint32_t));
    bool *marked = (bool *)TryAllocateBytes((size_t)capacity * sizeof(bool));
    if (!solids || !hashes || !marked)
    {
        if (solids) Deallocate((void **)&solids, (size_t)capacity * sizeof(Body3dConvex *));
        if (hashes) Deallocate((void **)&hashes, (size_t)capacity * sizeof(uint32_t));
        if (marked) Deallocate((void **)&marked, (size_t)capacity * sizeof(bool));
        return false;
    }
    for (int slot = 0; slot < s_convex_slots; slot++)
    {
        solids[slot] = s_convex[slot];
        hashes[slot] = s_convex_hash[slot];
    }
    if (s_convex)
    {
        Deallocate((void **)&s_convex, (size_t)s_convex_capacity * sizeof(Body3dConvex *));
        Deallocate((void **)&s_convex_hash, (size_t)s_convex_capacity * sizeof(uint32_t));
        Deallocate((void **)&s_convex_marked, (size_t)s_convex_capacity * sizeof(bool));
    }
    s_convex = solids;
    s_convex_hash = hashes;
    s_convex_marked = marked;
    s_convex_capacity = capacity;
    return true;
}

static Body3dConvexId ConvexStore(const Body3dConvex *given);

Body3dConvexId Body3dConvex_FromPoints(const Vector3d *points, int count)
{
    if (!points || count < 4 || count > BODY3D_MAX_CONVEX_POINTS)
    {
        return BODY3D_NO_CONVEX;
    }
    // The solid of the corners (built on the stack; stored only when the store does not have it yet).
    Body3dConvex solid;
    MemorySet(&solid, 0, sizeof solid); // Unused bytes zeroed, so equal solids are equal byte for byte
    solid.point_count = count;
    for (int i = 0; i < count; i++)
    {
        if (!Vector3dIsFinite(points[i]))
        {
            return BODY3D_NO_CONVEX;
        }
        solid.points[i] = points[i];
    }
    if (!BuildConvexSolid(&solid))
    {
        return BODY3D_NO_CONVEX;
    }
    return ConvexStore(&solid);
}

// The id of solid `solid` (already built) in the store: the held one with the same corners, or a new copy.
// BODY3D_NO_CONVEX when memory runs out.
static Body3dConvexId ConvexStore(const Body3dConvex *given)
{
    const Body3dConvex solid = *given;
    const uint32_t hash = ConvexHash(&solid);
    // Already held: the same corners (and so the same solid: it is worked out from them alone).
    if (s_convex_table)
    {
        const uint32_t mask = (uint32_t)s_convex_table_capacity - 1u;
        for (uint32_t at = hash & mask; s_convex_table[at] != BODY3D_NO_CONVEX; at = (at + 1u) & mask)
        {
            const int slot = (int)s_convex_table[at] - 1;
            const Body3dConvex *held = s_convex[slot];
            if (s_convex_hash[slot] == hash && held->point_count == solid.point_count &&
                memcmp(held->points, solid.points, (size_t)solid.point_count * sizeof(Vector3d)) == 0)
            {
                return s_convex_table[at];
            }
        }
    }
    // A new one: a free slot (or a new one at the end), the table kept at most half full.
    if ((s_convex_live + 1) * 2 > s_convex_table_capacity && !ConvexTableRebuild(s_convex_live + 1))
    {
        return BODY3D_NO_CONVEX;
    }
    int slot = 0;
    while (slot < s_convex_slots && s_convex[slot])
    {
        slot++;
    }
    if (slot == s_convex_slots && !ConvexGrowSlots(s_convex_slots + 1))
    {
        return BODY3D_NO_CONVEX;
    }
    Body3dConvex *stored = (Body3dConvex *)TryAllocateBytes(sizeof(Body3dConvex));
    if (!stored)
    {
        return BODY3D_NO_CONVEX;
    }
    *stored = solid;
    s_convex[slot] = stored;
    s_convex_hash[slot] = hash;
    s_convex_marked[slot] = false;
    if (slot == s_convex_slots)
    {
        s_convex_slots++;
    }
    s_convex_live++;
    ConvexTableInsert((Body3dConvexId)(slot + 1), hash);
    return (Body3dConvexId)(slot + 1);
}

const Body3dConvex *Body3dConvex_Get(Body3dConvexId id)
{
    if (id == BODY3D_NO_CONVEX || (int)id > s_convex_slots)
    {
        return NULL;
    }
    return s_convex[id - 1];
}

bool Body3dConvex_WantsCollect(void)
{
    // Worth it once the store has grown well past what was in use after the last collection (edits make a solid per
    // change; most of those are soon unused).
    return s_convex_live > (s_convex_live_after_collect * 2) + 64;
}

void Body3dConvex_BeginCollect(void)
{
    for (int slot = 0; slot < s_convex_slots; slot++)
    {
        s_convex_marked[slot] = false;
    }
}

void Body3dConvex_Mark(Body3dConvexId id)
{
    if (id != BODY3D_NO_CONVEX && (int)id <= s_convex_slots)
    {
        s_convex_marked[id - 1] = true;
    }
}

void Body3dConvex_EndCollect(void)
{
    for (int slot = 0; slot < s_convex_slots; slot++)
    {
        if (s_convex[slot] && !s_convex_marked[slot])
        {
            Deallocate((void **)&s_convex[slot], sizeof(Body3dConvex)); // Sets the slot to NULL (free)
            s_convex_live--;
        }
    }
    // Trailing free slots are given back, so ids stay low; then the table is rebuilt without the freed solids.
    while (s_convex_slots > 0 && !s_convex[s_convex_slots - 1])
    {
        s_convex_slots--;
    }
    s_convex_live_after_collect = s_convex_live;
    if (s_convex_table)
    {
        MemorySet(s_convex_table, 0, (size_t)s_convex_table_capacity * sizeof(Body3dConvexId));
        for (int slot = 0; slot < s_convex_slots; slot++)
        {
            if (s_convex[slot])
            {
                ConvexTableInsert((Body3dConvexId)(slot + 1), s_convex_hash[slot]);
            }
        }
    }
}

int Body3dConvex_Count(void)
{
    return s_convex_live;
}

void Body3dConvex_Shutdown(void)
{
    for (int slot = 0; slot < s_convex_slots; slot++)
    {
        if (s_convex[slot])
        {
            Deallocate((void **)&s_convex[slot], sizeof(Body3dConvex));
        }
    }
    if (s_convex)
    {
        Deallocate((void **)&s_convex, (size_t)s_convex_capacity * sizeof(Body3dConvex *));
        Deallocate((void **)&s_convex_hash, (size_t)s_convex_capacity * sizeof(uint32_t));
        Deallocate((void **)&s_convex_marked, (size_t)s_convex_capacity * sizeof(bool));
    }
    if (s_convex_table)
    {
        Deallocate((void **)&s_convex_table, (size_t)s_convex_table_capacity * sizeof(Body3dConvexId));
    }
    s_convex_slots = 0;
    s_convex_capacity = 0;
    s_convex_live = 0;
    s_convex_live_after_collect = 0;
    s_convex_table_capacity = 0;
}

// One piece as Body3d_Make prepares it: checked, its orientation made unit length, a hull's footprint made convex and
// centred (the centring moved into the offset), its reach filled in, and its volume and inertia per unit of mass about
// its own centre in its own axes. False when the piece is unusable.
static bool PreparePiece(const Body3dPiece *in, Body3dPiece *out, float *out_volume, Basis3d *out_unit_inertia)
{
    const Vector3d h = in->half_extents;
    if (in->shape < 0 || in->shape >= BODY3D_SHAPE_COUNT || !Vector3dIsFinite(in->offset) ||
        !isfinite(in->orientation.x) || !isfinite(in->orientation.y) || !isfinite(in->orientation.z) ||
        !isfinite(in->orientation.w) || (in->follows_segment && in->segment < 0))
    {
        return false;
    }
    // The segment link is carried as it is (the mesh animation system reads it; an index past the mesh's segments is
    // simply not followed).
    *out = (Body3dPiece){.shape = in->shape, .offset = in->offset, .orientation = Quaternion_Normalize(in->orientation),
                         .follows_segment = in->follows_segment, .segment = in->follows_segment ? in->segment : 0};
    switch (in->shape)
    {
    case BODY3D_SHAPE_SPHERE:
    {
        if (!isfinite(h.x) || !(h.x > 0.0f))
        {
            return false;
        }
        out->half_extents = (Vector3d){h.x, h.x, h.x};
        const float i = 0.4f * h.x * h.x;
        *out_volume = (4.0f / 3.0f) * PI * h.x * h.x * h.x;
        *out_unit_inertia = DiagonalBasis((Vector3d){i, i, i});
        return true;
    }
    case BODY3D_SHAPE_CONVEX:
    {
        // The hull of its corners, centred on its centre of mass (the centring moved into the offset, so its corners
        // stay where they were in the body), its reach along each own axis as its half extents.
        const Body3dConvex *given = Body3dConvex_Get(in->convex);
        Vector3d centre;
        if (!given || !ConvexMassProperties(given, out_volume, &centre, out_unit_inertia))
        {
            return false;
        }
        // A solid already centred (a made piece's, or a saved one's) is shared as it is, as a hull's footprint is left;
        // otherwise its corners are moved so the centre of mass is at 0 and the moved solid is the piece's. The inertia
        // per unit of mass about the centre does not change with the move.
        out->convex = in->convex;
        if (VectorMagnitude_3d(centre) < 1e-5f)
        {
            centre = ZERO_VECTOR_3D;
        }
        else
        {
            // The same solid with its corners moved (faces and edges are by corner index, so they carry over).
            Body3dConvex moved = *given;
            for (int i = 0; i < moved.point_count; i++)
            {
                moved.points[i] = VectorDiff_3d(moved.points[i], centre);
            }
            out->convex = ConvexStore(&moved);
            if (out->convex == BODY3D_NO_CONVEX)
            {
                return false;
            }
        }
        const Body3dConvex *solid = Body3dConvex_Get(out->convex);
        Vector3d reach = ZERO_VECTOR_3D;
        for (int i = 0; i < solid->point_count; i++)
        {
            const Vector3d p = solid->points[i];
            reach = (Vector3d){fmaxf(reach.x, fabsf(p.x)), fmaxf(reach.y, fabsf(p.y)), fmaxf(reach.z, fabsf(p.z))};
        }
        out->half_extents = reach;
        out->offset = VectorSum_3d(out->offset, Quaternion_RotateVector(out->orientation, centre));
        return true;
    }
    case BODY3D_SHAPE_BOX:
        if (!Vector3dIsFinite(h) || !(h.x > 0.0f) || !(h.y > 0.0f) || !(h.z > 0.0f))
        {
            return false;
        }
        out->half_extents = h;
        // A box of half extents a, b, c: about x, 1/12 ((2b)^2 + (2c)^2) = (b^2 + c^2) / 3 per unit mass, and so on.
        *out_volume = 8.0f * h.x * h.y * h.z;
        *out_unit_inertia = DiagonalBasis((Vector3d){((h.y * h.y) + (h.z * h.z)) / 3.0f, ((h.x * h.x) + (h.z * h.z)) / 3.0f,
                                                     ((h.x * h.x) + (h.y * h.y)) / 3.0f});
        return true;
    default:
    {
        if (!isfinite(h.z) || !(h.z > 0.0f) || in->hull_count < 3 || in->hull_count > BODY3D_MAX_HULL_POINTS)
        {
            return false;
        }
        for (int i = 0; i < in->hull_count; i++)
        {
            if (!isfinite(in->hull_points[i].x) || !isfinite(in->hull_points[i].y))
            {
                return false;
            }
        }
        // The footprint's convex hull, moved so its area centroid is at 0, 0 (the piece's centre).
        out->hull_count = ConvexHull2d(in->hull_points, in->hull_count, out->hull_points);
        PolygonMoments raw = PolygonMomentsOf(out->hull_points, out->hull_count);
        if (out->hull_count < 3 || !(raw.area > 1e-6f))
        {
            return false;
        }
        Vector2d centroid = {raw.first_x / raw.area, raw.first_y / raw.area};
        // A footprint already centred (a saved body's) is left exactly as it is: taking away a rounding-sized centroid
        // would move its corners by a hair on every load.
        if (fabsf(centroid.x) < 1e-5f && fabsf(centroid.y) < 1e-5f)
        {
            centroid = (Vector2d){0.0f, 0.0f};
        }
        float reach_x = 0.0f, reach_y = 0.0f;
        for (int i = 0; i < out->hull_count; i++)
        {
            out->hull_points[i] = VectorDiff_2d(out->hull_points[i], centroid);
            reach_x = fmaxf(reach_x, fabsf(out->hull_points[i].x));
            reach_y = fmaxf(reach_y, fabsf(out->hull_points[i].y));
        }
        out->half_extents = (Vector3d){reach_x, reach_y, h.z};
        // The centring moves the piece's centre, in its own x, y, so its corners stay where they were.
        out->offset = VectorSum_3d(out->offset, Quaternion_RotateVector(out->orientation, (Vector3d){centroid.x, centroid.y, 0.0f}));

        // A prism of height H over a footprint of area A, per unit of mass (density 1 / (A H)). With the footprint's
        // second moments Sxx = integral x^2, Syy = y^2, Sxy = x y (about its centroid) and integral z^2 over the
        // height = H^3 / 12: Ixx = Syy / A + H^2 / 12, Iyy = Sxx / A + H^2 / 12, Izz = (Sxx + Syy) / A, and the product
        // of inertia -Sxy / A between x and y (none with z: the prism is symmetric in z).
        PolygonMoments c = PolygonMomentsOf(out->hull_points, out->hull_count);
        const float height = 2.0f * h.z;
        const float cap = height * height / 12.0f;
        const float ixx = (c.sum_y2 / c.area) + cap;
        const float iyy = (c.sum_x2 / c.area) + cap;
        const float izz = (c.sum_x2 + c.sum_y2) / c.area;
        const float ixy = -c.sum_xy / c.area;
        *out_volume = c.area * height;
        *out_unit_inertia = (Basis3d){{ixx, ixy, 0.0f}, {ixy, iyy, 0.0f}, {0.0f, 0.0f, izz}};
        return true;
    }
    }
}

// Body3d_Make's work. *out_centre receives the centre of mass in the params' piece frame (body axes), which every
// offset has been moved by.
static bool MakeBody(const Body3dParams *params, Body3d *out, Vector3d *out_centre)
{
    if (!params || !out || params->piece_count < 0 || params->piece_count > BODY3D_MAX_PIECES)
    {
        return false;
    }
    if (!isfinite(params->mass) || params->mass < 0.0f || !Vector3dIsFinite(params->position) ||
        !Vector3dIsFinite(params->linear_velocity) || !Vector3dIsFinite(params->angular_velocity) ||
        !isfinite(params->restitution) || params->restitution < 0.0f || params->restitution > 1.0f ||
        !isfinite(params->friction) || params->friction < 0.0f)
    {
        return false;
    }

    // The pieces: the params' list, or its single shape as one piece at the centre in the body's axes.
    Body3dPiece single = {0};
    const Body3dPiece *given = params->pieces;
    int count = params->piece_count;
    if (count == 0)
    {
        single = (Body3dPiece){.shape = params->shape, .half_extents = params->half_extents,
                               .hull_count = params->hull_count, .orientation = IDENTITY_QUATERNION};
        for (int i = 0; i < params->hull_count && i < BODY3D_MAX_HULL_POINTS; i++)
        {
            single.hull_points[i] = params->hull_points[i];
        }
        given = &single;
        count = 1;
    }

    Body3d body = {0};
    float volume[BODY3D_MAX_PIECES];
    Basis3d unit_inertia[BODY3D_MAX_PIECES];
    float total_volume = 0.0f;
    Vector3d weighted = ZERO_VECTOR_3D;
    for (int i = 0; i < count; i++)
    {
        if (!PreparePiece(&given[i], &body.pieces[i], &volume[i], &unit_inertia[i]))
        {
            return false;
        }
        total_volume += volume[i];
        weighted = VectorSum_3d(weighted, VectorScale_3d(body.pieces[i].offset, volume[i]));
    }
    body.piece_count = count;
    if (!(total_volume > 0.0f) || !isfinite(total_volume))
    {
        return false;
    }
    // The centre of mass (the volume-weighted centre, or the given one); the offsets are measured from it. A
    // rounding-sized one (a lone piece at the centre) is taken as exactly 0, so a saved body's pieces never drift.
    // A lone piece's centre is its own offset exactly (no rounding through the weighting), so it lands at 0.
    const bool given_mass = params->has_mass_properties;
    if (given_mass && (!Vector3dIsFinite(params->mass_centre) || !Vector3dIsFinite(params->mass_inertia.basis_u) ||
                       !Vector3dIsFinite(params->mass_inertia.basis_v) || !Vector3dIsFinite(params->mass_inertia.basis_w)))
    {
        return false;
    }
    Vector3d centre = given_mass ? params->mass_centre
                                 : ((count == 1) ? body.pieces[0].offset : VectorScale_3d(weighted, 1.0f / total_volume));
    if (fabsf(centre.x) < 1e-6f && fabsf(centre.y) < 1e-6f && fabsf(centre.z) < 1e-6f)
    {
        centre = ZERO_VECTOR_3D;
    }

    // The inertia about the centre of mass: the given one, or each piece's own (R J R^T, turned into the body's axes)
    // plus the parallel-axis term of its offset, times its mass (its share of the volume).
    const float m = params->mass;
    Basis3d inertia = given_mass ? params->mass_inertia : (Basis3d){{0}};
    for (int i = 0; i < count; i++)
    {
        Body3dPiece *piece = &body.pieces[i];
        piece->offset = VectorDiff_3d(piece->offset, centre);
        if (given_mass)
        {
            continue;
        }
        const Basis3d r = Quaternion_ToBasis(piece->orientation);
        const Basis3d own = Basis3d_Multiply(Basis3d_Multiply(r, unit_inertia[i]), Basis3d_Transpose(r));
        const float piece_mass = m * (volume[i] / total_volume);
        inertia = BasisSum(inertia, BasisScale(BasisSum(own, ParallelAxisTerm(piece->offset)), piece_mass));
    }

    body.position = params->position;
    body.orientation = Quaternion_Normalize(params->orientation);
    body.linear_velocity = params->linear_velocity;
    body.angular_velocity = params->angular_velocity;
    body.restitution = params->restitution;
    body.friction = params->friction;
    body.flags = params->has_flags ? params->flags : Body3d_DefaultFlags();
    if (params->sensor)
    {
        body.flags.capabilities |= ENTITY_CAPABILITY_SENSOR;
    }
    body.fill_colour = params->fill_colour;
    body.line_colour = params->line_colour;
    body.emissive = (isfinite(params->emissive) && params->emissive > 0.0f) ? params->emissive : 0.0f;
    // A 2D entity's defaults when not given: full gravity, the default outline (a non-finite value also gives them).
    body.gravity_scale = (params->has_gravity_scale && isfinite(params->gravity_scale)) ? params->gravity_scale : 1.0f;
    body.line_width = (params->has_line_width && isfinite(params->line_width))
                          ? fminf(fmaxf(params->line_width, 0.0f), NEWTONOID_MAX_LINE_WIDTH)
                          : NEWTONOID_DEFAULT_LINE_WIDTH;
    body.mass = m;

    // Mass properties: zero mass is a static body (zero inverses).
    if (m > 0.0f)
    {
        Basis3d inverse;
        if (!Basis3d_Invert(inertia, &inverse))
        {
            return false;
        }
        body.inv_mass = 1.0f / m;
        body.inv_inertia_local = inverse;
        body.free_inv_inertia = inverse; // Kept for letting it go after it is held (Body3d_ApplyFlags)
    }
    // Its native state from its flags (a sensor, held still); a body just made is never held, so nothing is rebuilt.
    Body3d_ApplyFlags(&body);
    *out = body;
    *out_centre = centre;
    return true;
}

bool Body3d_Make(const Body3dParams *params, Body3d *out)
{
    Vector3d centre;
    return MakeBody(params, out, &centre);
}

bool Body3d_MakeInPlace(const Body3dParams *params, Body3d *out)
{
    Vector3d centre;
    if (!MakeBody(params, out, &centre))
    {
        return false;
    }
    // The pieces were measured again from the centre of mass, so the body's centre moves there (in the world).
    out->position = VectorSum_3d(out->position, Quaternion_RotateVector(out->orientation, centre));
    return true;
}

Body3dFlags Body3d_DefaultFlags(void)
{
    return (Body3dFlags){.roles = ENTITY_ROLE_NEWTONOID,
                         .collision_role_mask = ENTITY_DEFAULT_COLLISION_ROLE_MASK,
                         .capabilities = ENTITY_CAPABILITY_NONE,
                         .constraints = ENTITY_CONSTRAINT_NONE,
                         .status_flags = ENTITY_STATUS_FLAG_ALIVE | ENTITY_STATUS_DEFAULT_PRESENTATION};
}

void Body3d_ApplyFlags(Body3d *body)
{
    if (!body)
    {
        return;
    }
    body->sensor = (body->flags.capabilities & ENTITY_CAPABILITY_SENSOR) ||
                   (body->flags.constraints & ENTITY_CONSTRAINT_NO_CONTACT_RESPONSE);
    if (body->flags.constraints & (ENTITY_CONSTRAINT_STATIC | ENTITY_CONSTRAINT_PINNED))
    {
        // Held: nothing moves it and gravity does not pull it. Its mass stays, for when it is let go.
        body->inv_mass = 0.0f;
        body->inv_inertia_local = (Basis3d){{0}};
        body->linear_velocity = ZERO_VECTOR_3D;
        body->angular_velocity = ZERO_VECTOR_3D;
        return;
    }
    if (body->inv_mass <= 0.0f && body->mass > 0.0f)
    {
        // Let go: the inverse inertia it was made with, when kept (so given mass properties survive being held);
        // otherwise its mass properties made again from its kept mass and shape (the fresh body is not held, so this
        // does not come back here).
        const Basis3d *kept = &body->free_inv_inertia;
        const bool has_kept = kept->basis_u.x != 0.0f || kept->basis_v.y != 0.0f || kept->basis_w.z != 0.0f;
        if (has_kept)
        {
            body->inv_mass = 1.0f / body->mass;
            body->inv_inertia_local = *kept;
            return;
        }
        const Body3dParams params = Body3d_ParamsOf(body);
        Body3d fresh;
        if (Body3d_Make(&params, &fresh))
        {
            body->inv_mass = fresh.inv_mass;
            body->inv_inertia_local = fresh.inv_inertia_local;
            body->free_inv_inertia = fresh.inv_inertia_local;
        }
    }
}

bool Body3d_FlagsCollide(const Body3dFlags *a, const Body3dFlags *b)
{
    return (a->collision_role_mask & b->roles) && (b->collision_role_mask & a->roles);
}

Basis3d Body3d_WorldInverseInertia(const Body3d *body)
{
    // R * I^-1 * R^T: the tensor taken from the body's axes to the world's.
    Basis3d r = Quaternion_ToBasis(body->orientation);
    return Basis3d_Multiply(Basis3d_Multiply(r, body->inv_inertia_local), Basis3d_Transpose(r));
}

float Body3d_PieceRadius(const Body3dPiece *piece)
{
    if (piece->shape == BODY3D_SHAPE_SPHERE)
    {
        return piece->half_extents.x;
    }
    if (piece->shape == BODY3D_SHAPE_HULL)
    {
        float reach_sq = 0.0f;
        for (int i = 0; i < piece->hull_count; i++)
        {
            Vector2d p = piece->hull_points[i];
            reach_sq = fmaxf(reach_sq, (p.x * p.x) + (p.y * p.y));
        }
        return sqrtf(reach_sq + (piece->half_extents.z * piece->half_extents.z));
    }
    if (piece->shape == BODY3D_SHAPE_CONVEX)
    {
        const Body3dConvex *convex = Body3dConvex_Get(piece->convex);
        float reach = 0.0f;
        for (int i = 0; convex && i < convex->point_count; i++)
        {
            reach = fmaxf(reach, VectorMagnitude_3d(convex->points[i]));
        }
        return reach;
    }
    return VectorMagnitude_3d(piece->half_extents);
}

float Body3d_BoundingRadius(const Body3d *body)
{
    float reach = 0.0f;
    for (int i = 0; i < body->piece_count; i++)
    {
        // Where the piece is this frame: its placement while the body is placed (an animated piece), else at rest.
        const Vector3d offset = body->placed ? body->placements[i].offset : body->pieces[i].offset;
        reach = fmaxf(reach, VectorMagnitude_3d(offset) + Body3d_PieceRadius(&body->pieces[i]));
    }
    return reach;
}

// Piece `index` of `body` in the world with its centre at `offset` and its axes at `orientation` (both in the body's
// axes): the body's pose after the piece's own (its offset turned by the body).
static Body3dPiecePose PieceAt(const Body3d *body, int index, Vector3d offset, Quaternion3d orientation)
{
    const Body3dPiece *piece = &body->pieces[index];
    return (Body3dPiecePose){
        .shape = piece->shape,
        .position = VectorSum_3d(body->position, Quaternion_RotateVector(body->orientation, offset)),
        .orientation = Quaternion_Multiply(body->orientation, orientation),
        .half_extents = piece->half_extents,
        .hull_count = piece->hull_count,
        .hull_points = piece->hull_points,
        .convex = Body3dConvex_Get(piece->convex)};
}

Body3dPiecePose Body3d_PiecePose(const Body3d *body, int index)
{
    if (body->placed)
    {
        return PieceAt(body, index, body->placements[index].offset, body->placements[index].orientation);
    }
    return PieceAt(body, index, body->pieces[index].offset, body->pieces[index].orientation);
}

Body3dPiecePose Body3d_RestPiecePose(const Body3d *body, int index)
{
    return PieceAt(body, index, body->pieces[index].offset, body->pieces[index].orientation);
}

int Body3d_PieceFootprint(const Body3dPiece *piece, Vector2d out_points[BODY3D_MAX_HULL_POINTS])
{
    if (piece->shape == BODY3D_SHAPE_HULL)
    {
        for (int i = 0; i < piece->hull_count; i++)
        {
            out_points[i] = piece->hull_points[i];
        }
        return piece->hull_count;
    }
    if (piece->shape == BODY3D_SHAPE_BOX)
    {
        // The box's cross-section, counter-clockwise from its -x -y corner (its centroid is its centre).
        const float hx = piece->half_extents.x;
        const float hy = piece->half_extents.y;
        out_points[0] = (Vector2d){-hx, -hy};
        out_points[1] = (Vector2d){hx, -hy};
        out_points[2] = (Vector2d){hx, hy};
        out_points[3] = (Vector2d){-hx, hy};
        return 4;
    }
    return 0;
}

int Body3d_PoseCorners(const Body3dPiecePose *pose, Vector3d out_corners[2 * BODY3D_MAX_HULL_POINTS])
{
    const Basis3d r = Quaternion_ToBasis(pose->orientation);
    if (pose->shape == BODY3D_SHAPE_BOX)
    {
        // The piece's own axes, scaled by the half extents, added or taken away by each corner's bits.
        Vector3d ax = VectorScale_3d(r.basis_u, pose->half_extents.x);
        Vector3d ay = VectorScale_3d(r.basis_v, pose->half_extents.y);
        Vector3d az = VectorScale_3d(r.basis_w, pose->half_extents.z);
        for (int i = 0; i < 8; i++)
        {
            Vector3d p = pose->position;
            p = VectorSum_3d(p, VectorScale_3d(ax, (i & 1) ? 1.0f : -1.0f));
            p = VectorSum_3d(p, VectorScale_3d(ay, (i & 2) ? 1.0f : -1.0f));
            p = VectorSum_3d(p, VectorScale_3d(az, (i & 4) ? 1.0f : -1.0f));
            out_corners[i] = p;
        }
        return 8;
    }
    if (pose->shape == BODY3D_SHAPE_CONVEX)
    {
        if (!pose->convex)
        {
            return 0;
        }
        for (int i = 0; i < pose->convex->point_count; i++)
        {
            out_corners[i] = VectorSum_3d(pose->position, Basis3d_MultiplyVector(r, pose->convex->points[i]));
        }
        return pose->convex->point_count;
    }
    if (pose->shape != BODY3D_SHAPE_HULL)
    {
        return 0;
    }
    Vector3d up = VectorScale_3d(r.basis_w, pose->half_extents.z);
    const int n = pose->hull_count;
    for (int i = 0; i < n; i++)
    {
        Vector3d across = VectorSum_3d(VectorScale_3d(r.basis_u, pose->hull_points[i].x),
                                       VectorScale_3d(r.basis_v, pose->hull_points[i].y));
        Vector3d middle = VectorSum_3d(pose->position, across);
        out_corners[i] = VectorDiff_3d(middle, up);
        out_corners[n + i] = VectorSum_3d(middle, up);
    }
    return 2 * n;
}

void Body3d_LocalBounds(const Body3d *body, Vector3d *out_min, Vector3d *out_max)
{
    Vector3d low = {INFINITY, INFINITY, INFINITY};
    Vector3d high = {-INFINITY, -INFINITY, -INFINITY};
    for (int i = 0; i < body->piece_count; i++)
    {
        // Each piece placed in the body's own frame (a body at the origin, unturned).
        const Body3dPiece *piece = &body->pieces[i];
        const Body3dPiecePose pose = {.shape = piece->shape, .position = piece->offset, .orientation = piece->orientation,
                                      .half_extents = piece->half_extents, .hull_count = piece->hull_count,
                                      .hull_points = piece->hull_points, .convex = Body3dConvex_Get(piece->convex)};
        Vector3d corners[2 * BODY3D_MAX_HULL_POINTS];
        int count = Body3d_PoseCorners(&pose, corners);
        if (count == 0)
        {
            // A sphere: its centre plus and minus its radius.
            const float r = piece->half_extents.x;
            corners[0] = VectorDiff_3d(piece->offset, (Vector3d){r, r, r});
            corners[1] = VectorSum_3d(piece->offset, (Vector3d){r, r, r});
            count = 2;
        }
        for (int k = 0; k < count; k++)
        {
            low = (Vector3d){fminf(low.x, corners[k].x), fminf(low.y, corners[k].y), fminf(low.z, corners[k].z)};
            high = (Vector3d){fmaxf(high.x, corners[k].x), fmaxf(high.y, corners[k].y), fmaxf(high.z, corners[k].z)};
        }
    }
    *out_min = low;
    *out_max = high;
}

bool Body3d_PieceContains(const Body3dPiece *piece, Vector3d point)
{
    // The point in the piece's own axes.
    const Vector3d local = Quaternion_RotateVector(Quaternion_Conjugate(piece->orientation),
                                                   VectorDiff_3d(point, piece->offset));
    const Vector3d h = piece->half_extents;
    switch (piece->shape)
    {
    case BODY3D_SHAPE_SPHERE:
        return VectorMagnitude_3d(local) <= h.x;
    case BODY3D_SHAPE_BOX:
        return fabsf(local.x) <= h.x && fabsf(local.y) <= h.y && fabsf(local.z) <= h.z;
    case BODY3D_SHAPE_HULL:
    {
        // Within the height, and on the inner side of every edge of the counter-clockwise footprint.
        if (fabsf(local.z) > h.z)
        {
            return false;
        }
        for (int i = 0; i < piece->hull_count; i++)
        {
            const Vector2d a = piece->hull_points[i];
            const Vector2d b = piece->hull_points[(i + 1) % piece->hull_count];
            if ((b.x - a.x) * (local.y - a.y) - (b.y - a.y) * (local.x - a.x) < 0.0f)
            {
                return false;
            }
        }
        return true;
    }
    default:
    {
        // A convex solid: behind (or on) the plane of every face.
        const Body3dConvex *solid = Body3dConvex_Get(piece->convex);
        if (!solid)
        {
            return false;
        }
        for (int f = 0; f < solid->face_count; f++)
        {
            const Vector3d corner = solid->points[solid->face_index[solid->face_first[f]]];
            if (VectorDot_3d(Body3d_ConvexFaceNormal(solid, f), VectorDiff_3d(local, corner)) > 0.0f)
            {
                return false;
            }
        }
        return true;
    }
    }
}

Vector3d Body3d_CentreShift(const Body3dParams *params, const Body3d *made)
{
    // The body moved by the shift in the world; turned back through its orientation that is the shift in its axes.
    return Quaternion_RotateVector(Quaternion_Conjugate(made->orientation), VectorDiff_3d(made->position, params->position));
}

bool Body3d_ScaleParams(Body3dParams *params, Vector3d scale)
{
    if (!params || !Vector3dIsFinite(scale) || !(scale.x > 0.0f) || !(scale.y > 0.0f) || !(scale.z > 0.0f))
    {
        return false;
    }
    if (params->piece_count == 0)
    {
        // The single shape as one piece at the centre, so both forms are scaled alike.
        Body3dPiece single = {.shape = params->shape, .half_extents = params->half_extents,
                              .hull_count = params->hull_count, .orientation = IDENTITY_QUATERNION};
        for (int i = 0; i < params->hull_count && i < BODY3D_MAX_HULL_POINTS; i++)
        {
            single.hull_points[i] = params->hull_points[i];
        }
        if (single.shape == BODY3D_SHAPE_SPHERE)
        {
            single.half_extents = (Vector3d){params->half_extents.x, params->half_extents.x, params->half_extents.x};
        }
        params->pieces[0] = single;
        params->piece_count = 1;
    }
    for (int i = 0; i < params->piece_count; i++)
    {
        Body3dPiece *piece = &params->pieces[i];
        piece->offset = (Vector3d){piece->offset.x * scale.x, piece->offset.y * scale.y, piece->offset.z * scale.z};
        // The body scale seen along each of the piece's own axes: the length of the scaled axis. A piece on the body's
        // axes (or a quarter turn off them) takes exactly the body scale of the axis it lies along.
        const Basis3d r = Quaternion_ToBasis(piece->orientation);
        const Vector3d axes[3] = {r.basis_u, r.basis_v, r.basis_w};
        float k[3];
        for (int a = 0; a < 3; a++)
        {
            Vector3d scaled = {axes[a].x * scale.x, axes[a].y * scale.y, axes[a].z * scale.z};
            k[a] = VectorMagnitude_3d(scaled);
        }
        switch (piece->shape)
        {
        case BODY3D_SHAPE_SPHERE:
        {
            const float radius = piece->half_extents.x * ((k[0] + k[1] + k[2]) / 3.0f);
            piece->half_extents = (Vector3d){radius, radius, radius};
            break;
        }
        case BODY3D_SHAPE_BOX:
            piece->half_extents = (Vector3d){piece->half_extents.x * k[0], piece->half_extents.y * k[1],
                                             piece->half_extents.z * k[2]};
            break;
        case BODY3D_SHAPE_CONVEX:
        {
            // A scaled copy of the solid (scaling along the piece's axes keeps every face flat, so its faces and edges
            // carry over by corner index), as another shared solid.
            const Body3dConvex *given = Body3dConvex_Get(piece->convex);
            if (!given)
            {
                return false;
            }
            Body3dConvex scaled = *given;
            for (int c = 0; c < scaled.point_count; c++)
            {
                const Vector3d q = scaled.points[c];
                scaled.points[c] = (Vector3d){q.x * k[0], q.y * k[1], q.z * k[2]};
            }
            piece->convex = ConvexStore(&scaled);
            if (piece->convex == BODY3D_NO_CONVEX)
            {
                return false;
            }
            break;
        }
        default:
            for (int c = 0; c < piece->hull_count; c++)
            {
                piece->hull_points[c] = (Vector2d){piece->hull_points[c].x * k[0], piece->hull_points[c].y * k[1]};
            }
            piece->half_extents.z *= k[2];
            break;
        }
    }
    return true;
}

Vector3d Body3d_PointVelocity(const Body3d *body, Vector3d point)
{
    Vector3d arm = VectorDiff_3d(point, body->position);
    return VectorSum_3d(body->linear_velocity, VectorCross_3d(body->angular_velocity, arm));
}

void Body3d_ApplyImpulse(Body3d *body, Vector3d impulse, Vector3d point, const Basis3d *world_inv_inertia)
{
    if (body->inv_mass <= 0.0f)
    {
        return;
    }
    // Linear: dv = J / m. Angular: dw = I^-1 (r x J).
    Vector3d arm = VectorDiff_3d(point, body->position);
    body->linear_velocity = VectorSum_3d(body->linear_velocity, VectorScale_3d(impulse, body->inv_mass));
    body->angular_velocity =
        VectorSum_3d(body->angular_velocity, Basis3d_MultiplyVector(*world_inv_inertia, VectorCross_3d(arm, impulse)));
}

void Body3d_Wake(Body3d *body)
{
    if (body)
    {
        body->asleep = false;
        body->sleep_timer = 0.0f;
    }
}

Body3dParams Body3d_ParamsOf(const Body3d *body)
{
    Body3dParams params = {.piece_count = body->piece_count,
                           .position = body->position,
                           .orientation = body->orientation,
                           .linear_velocity = body->linear_velocity,
                           .angular_velocity = body->angular_velocity,
                           .mass = body->mass,
                           .restitution = body->restitution,
                           .friction = body->friction,
                           .has_flags = true, // The flags hold its sensor (the native field is derived)
                           .flags = body->flags,
                           .fill_colour = body->fill_colour,
                           .line_colour = body->line_colour,
                           .emissive = body->emissive,
                           .has_gravity_scale = true,
                           .gravity_scale = body->gravity_scale,
                           .has_line_width = true,
                           .line_width = body->line_width};
    for (int i = 0; i < body->piece_count && i < BODY3D_MAX_PIECES; i++)
    {
        params.pieces[i] = body->pieces[i];
    }
    // The single-shape fields mirror piece 0 too, for code that reads a one-piece body's shape from its params.
    params.shape = body->pieces[0].shape;
    params.half_extents = body->pieces[0].half_extents;
    params.hull_count = body->pieces[0].hull_count;
    for (int i = 0; i < body->pieces[0].hull_count && i < BODY3D_MAX_HULL_POINTS; i++)
    {
        params.hull_points[i] = body->pieces[0].hull_points[i];
    }
    return params;
}

int Body3d_PoseOutlineFromAbove(const Body3dPiecePose *pose, Vector2d out_points[BODY3D_MAX_OUTLINE_POINTS],
                                float *out_base, float *out_top)
{
    if (pose->shape == BODY3D_SHAPE_SPHERE)
    {
        // A ball looks round from above whatever its turn: a circle of its radius, its height its diameter.
        const float r = pose->half_extents.x;
        for (int i = 0; i < BODY3D_MAX_HULL_POINTS; i++)
        {
            float angle = (2.0f * PI) * (float)i / (float)BODY3D_MAX_HULL_POINTS;
            out_points[i] = (Vector2d){pose->position.x + (r * cosf(angle)), pose->position.y + (r * sinf(angle))};
        }
        *out_base = pose->position.z - r;
        *out_top = pose->position.z + r;
        return BODY3D_MAX_HULL_POINTS;
    }
    // A box or hull: its corners, dropped onto the floor plane, wrapped.
    Vector3d corners[2 * BODY3D_MAX_HULL_POINTS];
    const int count = Body3d_PoseCorners(pose, corners);
    Vector2d projected[2 * BODY3D_MAX_HULL_POINTS];
    float base = INFINITY, top = -INFINITY;
    for (int i = 0; i < count; i++)
    {
        projected[i] = (Vector2d){corners[i].x, corners[i].y};
        base = fminf(base, corners[i].z);
        top = fmaxf(top, corners[i].z);
    }
    *out_base = base;
    *out_top = top;
    return ConvexHull2d(projected, count, out_points);
}

int Body3d_OutlineFromAbove(const Body3d *body, Vector2d out_points[BODY3D_MAX_OUTLINE_POINTS], float *out_base,
                            float *out_top)
{
    // Every piece's outline, then their convex wrap.
    Vector2d all[HULL2D_MAX_POINTS];
    int count = 0;
    float base = INFINITY, top = -INFINITY;
    for (int i = 0; i < body->piece_count; i++)
    {
        const Body3dPiecePose pose = Body3d_PiecePose(body, i);
        float piece_base = 0.0f, piece_top = 0.0f;
        count += Body3d_PoseOutlineFromAbove(&pose, &all[count], &piece_base, &piece_top);
        base = fminf(base, piece_base);
        top = fmaxf(top, piece_top);
    }
    *out_base = base;
    *out_top = top;
    if (body->piece_count == 1)
    {
        // One piece's outline is already its convex wrap.
        for (int i = 0; i < count; i++)
        {
            out_points[i] = all[i];
        }
        return count;
    }
    Vector2d wrap[HULL2D_MAX_POINTS];
    const int wrapped = ConvexHull2d(all, count, wrap);
    // Thinned evenly to the outline's budget (every (wrapped / budget)-th corner, still counter-clockwise).
    const int kept = (wrapped > BODY3D_MAX_OUTLINE_POINTS) ? BODY3D_MAX_OUTLINE_POINTS : wrapped;
    for (int i = 0; i < kept; i++)
    {
        out_points[i] = wrap[(int)(((long)i * wrapped) / kept)];
    }
    return kept;
}
