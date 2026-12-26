/**********************************************************************************************
*
BODY 3D CONVEX MODULE (implementation)
*
The convex pieces of a 3D body: the 3D convex hull of a piece's corners (faces, edges, mass properties) and the
shared store that keeps one solid per distinct set of corners (see body3d.h). Body3d_Make (body3d.c) reads the store
through Body3dConvex_Store and Body3d_ConvexMassProperties (body3d_internal.h).
*
**********************************************************************************************/
#include "physics/body3d_internal.h"

#include <math.h>
#include <string.h>            // memcmp (the store's lookups)
#include "memory/cmemory.h"    // TryAllocateBytes / Deallocate / MemorySet (the store)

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
bool Body3d_ConvexMassProperties(const Body3dConvex *convex, float *out_volume, Vector3d *out_centre,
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
    return Body3dConvex_Store(&solid);
}

// The id of solid `solid` (already built) in the store: the held one with the same corners, or a new copy.
// BODY3D_NO_CONVEX when memory runs out.
Body3dConvexId Body3dConvex_Store(const Body3dConvex *given)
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
