/**********************************************************************************************
*
WORLD 3D SEAMS (implementation)
*
Static bodies laid side by side (floor tiles, wall panels, the pieces of a room) must behave as one surface: a body
sliding from one tile to the next must not catch on the join. The world's own blocks get this from the grid (a block
face against another block is CLOSED, so it never pushes, world3d_collide.c); this module gives static bodies the same
rule. A face of a static body's piece is closed when it is covered by faces of other static pieces that lie against it
(coplanar, facing the other way), or when it lies on the floor facing down. Detection then treats closed faces as
blocks' closed faces: never a contact face, and no push (face, edge or a sphere's nearest point) may come out through
one (CollidePolyhedra, CollidePieces).
*
Found once for a layout, not every step: the layout key hashes every static body's index, shape and pose, and the faces
are found again only when it changes (a static body placed, moved, edited, added or removed). Each static body's closed
faces are folded into its shape key, so pair contacts kept from an earlier layout are not reused (CONTACT REUSE,
world3d.c).
*
COVERAGE. A face is closed only when the faces against it cover all of it: the face is projected into its own plane and
each covering face, in turn, is cut away from what is left of it (the part outside each of the covering face's edges is
a convex piece, tested against the remaining covering faces). The face is covered when nothing of any area is left.
So a long wall panel against two short ones is closed, and a face with a gap beside it stays open.
*
**********************************************************************************************/
#include "world/world3d_internal.h"

// Two faces lie against each other when their planes are this close (world-local units) and their normals opposite to
// within about half a degree. Cell snapping (the transform tool) puts them exactly together.
#define SEAM_PLANE_TOLERANCE 1e-3f
#define SEAM_NORMAL_DOT -0.99996f
// What is left of a face counts as nothing below this area (units squared): float slivers along shared edges.
#define SEAM_AREA_EPSILON 1e-5f
// Most pieces one piece is tested against, and most faces that may cover one face (more leaves it open).
#define SEAM_MAX_NEIGHBOURS 32
#define SEAM_MAX_COVERING 8
// Most corners a face's leftover can have while it is cut (a face's corners plus one per cut).
#define SEAM_MAX_POLYGON (POLY_MAX_FACE_VERTS + SEAM_MAX_COVERING * POLY_MAX_FACE_VERTS)

// Whether body `i` is static geometry for seams: it never moves (no inverse mass), is solid (not a sensor) and collides
// by its pieces (a matter body collides by its cells, whose inner faces are closed already).
static bool IsStaticSolid(const World3d *w, int i)
{
    const Body3d *body = &BODIES(w)[i];
    return body->inv_mass <= 0.0f && !body->sensor && body->piece_count > 0 && !CellsOf(body);
}

// The key of the static layout: every static body's index, shape key (pieces and flags) and pose.
static uint64_t LayoutKey(const World3d *w)
{
    uint64_t key = HASH_FNV1A64_SEED;
    for (int i = 0; i < w->bodies.count; i++)
    {
        if (!IsStaticSolid(w, i))
        {
            continue;
        }
        const Body3d *body = &BODIES(w)[i];
        key = Hash_Fnv1a64(key, &i, sizeof i);
        key = Hash_Fnv1a64(key, &w->shape_key[i], sizeof w->shape_key[i]);
        key = Hash_Fnv1a64(key, &body->position, sizeof body->position);
        key = Hash_Fnv1a64(key, &body->orientation, sizeof body->orientation);
    }
    return key;
}

// Twice the signed area of a 2D polygon (positive counter-clockwise).
static float PolygonArea2(const Vector2d *p, int n)
{
    float sum = 0.0f;
    for (int i = 0; i < n; i++)
    {
        const Vector2d a = p[i];
        const Vector2d b = p[(i + 1) % n];
        sum += (a.x * b.y) - (b.x * a.y);
    }
    return sum;
}

// Clip convex polygon `in` to the left of the line a -> b (Sutherland-Hodgman, one plane); returns the corner count.
static int ClipLeft(const Vector2d *in, int n, Vector2d a, Vector2d b, Vector2d *out)
{
    const Vector2d edge = VectorDiff_2d(b, a);
    int count = 0;
    for (int i = 0; i < n && count < SEAM_MAX_POLYGON - 1; i++)
    {
        const Vector2d p = in[i];
        const Vector2d q = in[(i + 1) % n];
        const float sp = (edge.x * (p.y - a.y)) - (edge.y * (p.x - a.x)); // > 0: left of the line
        const float sq = (edge.x * (q.y - a.y)) - (edge.y * (q.x - a.x));
        if (sp >= 0.0f)
        {
            out[count++] = p;
        }
        if ((sp >= 0.0f) != (sq >= 0.0f))
        {
            const float t = sp / (sp - sq);
            out[count++] = VectorLerp_2d(p, q, t);
        }
    }
    return count;
}

// One face that may cover another, in the covered face's plane (counter-clockwise there).
typedef struct SeamCover
{
    Vector2d corner[POLY_MAX_FACE_VERTS];
    int count;
} SeamCover;

// Whether convex polygon `poly` is covered by the union of covers[first ..]: what lies outside covers[first] (one convex
// piece outside each of its edges, inside the edges before it) must be covered by the rest.
static bool Covered(const Vector2d *poly, int n, const SeamCover *covers, int first, int cover_count)
{
    if (n < 3)
    {
        return true;
    }
    // Nothing left of any size: no area, or a strip thinner than the plane tolerance (its area over its longest side),
    // such as the lip a tile raised by a fraction of a millimetre leaves along its neighbour.
    const float area = fabsf(PolygonArea2(poly, n)) * 0.5f;
    float longest = 0.0f;
    for (int i = 0; i < n; i++)
    {
        longest = fmaxf(longest, VectorMagnitude_2d(VectorDiff_2d(poly[(i + 1) % n], poly[i])));
    }
    if (area <= SEAM_AREA_EPSILON || area < SEAM_PLANE_TOLERANCE * longest)
    {
        return true;
    }
    if (first >= cover_count)
    {
        return false;
    }
    const SeamCover *cover = &covers[first];
    Vector2d inside[SEAM_MAX_POLYGON];
    Vector2d outside[SEAM_MAX_POLYGON];
    int inside_count = n;
    for (int i = 0; i < n; i++)
    {
        inside[i] = poly[i];
    }
    for (int e = 0; e < cover->count && inside_count >= 3; e++)
    {
        const Vector2d a = cover->corner[e];
        const Vector2d b = cover->corner[(e + 1) % cover->count];
        // The part outside this edge (left of b -> a), then keep the part inside it for the next edge.
        const int outside_count = ClipLeft(inside, inside_count, b, a, outside);
        if (!Covered(outside, outside_count, covers, first + 1, cover_count))
        {
            return false;
        }
        Vector2d kept[SEAM_MAX_POLYGON];
        inside_count = ClipLeft(inside, inside_count, a, b, kept);
        for (int i = 0; i < inside_count; i++)
        {
            inside[i] = kept[i];
        }
    }
    return true;
}

// The closed faces of piece polyhedron `p` (bit f: face f), against the `neighbour_count` polyhedra of the static pieces
// near it and the floor.
static uint64_t ClosedFacesOf(const Polyhedron *p, const Polyhedron *neighbours, int neighbour_count)
{
    uint64_t closed = 0;
    for (int f = 0; f < p->face_count && f < 64; f++)
    {
        const Vector3d n = p->face_normal[f];
        // On the floor, facing down: nothing comes from below the floor.
        if (n.z < -0.99996f && fabsf(p->face_offset[f]) <= SEAM_PLANE_TOLERANCE)
        {
            closed |= 1ull << f;
            continue;
        }
        // The face in its own plane: u along its first edge, v = n x u, so it stays counter-clockwise.
        const int first = p->face_first[f];
        const int count = p->face_first[f + 1] - first;
        if (count < 3)
        {
            continue;
        }
        const Vector3d origin = p->vertex[p->face_index[first]];
        const Vector3d u = VectorNormalize_3d(VectorDiff_3d(p->vertex[p->face_index[first + 1]], origin));
        const Vector3d v = VectorCross_3d(n, u);
        Vector2d face[POLY_MAX_FACE_VERTS];
        for (int k = 0; k < count; k++)
        {
            const Vector3d d = VectorDiff_3d(p->vertex[p->face_index[first + k]], origin);
            face[k] = (Vector2d){VectorDot_3d(d, u), VectorDot_3d(d, v)};
        }
        // The neighbours' faces against it (opposite normal, the same plane), turned counter-clockwise in its plane.
        SeamCover covers[SEAM_MAX_COVERING];
        int cover_count = 0;
        bool too_many = false;
        for (int j = 0; j < neighbour_count && !too_many; j++)
        {
            const Polyhedron *q = &neighbours[j];
            for (int g = 0; g < q->face_count; g++)
            {
                if (VectorDot_3d(n, q->face_normal[g]) > SEAM_NORMAL_DOT ||
                    fabsf(p->face_offset[f] + q->face_offset[g]) > SEAM_PLANE_TOLERANCE)
                {
                    continue;
                }
                if (cover_count >= SEAM_MAX_COVERING)
                {
                    too_many = true;
                    break;
                }
                const int g_first = q->face_first[g];
                const int g_count = q->face_first[g + 1] - g_first;
                SeamCover *cover = &covers[cover_count++];
                cover->count = g_count;
                for (int k = 0; k < g_count; k++)
                {
                    // Reversed: counter-clockwise seen from its own outside is clockwise in this face's plane.
                    const Vector3d d = VectorDiff_3d(q->vertex[q->face_index[g_first + (g_count - 1 - k)]], origin);
                    cover->corner[k] = (Vector2d){VectorDot_3d(d, u), VectorDot_3d(d, v)};
                }
            }
        }
        if (!too_many && cover_count > 0 && Covered(face, count, covers, 0, cover_count))
        {
            closed |= 1ull << f;
        }
    }
    return closed;
}

// Grow the per-body table to `count` bodies. False when memory runs out (the seams are then left out).
static bool GrowSeamTable(World3d *w, int count)
{
    if (count <= w->seam_capacity)
    {
        return true;
    }
    int capacity = (w->seam_capacity > 0) ? w->seam_capacity : 16;
    while (capacity < count)
    {
        capacity *= 2;
    }
    int *first = (int *)TryAllocateBytes((size_t)capacity * sizeof(int));
    if (!first)
    {
        return false;
    }
    FreeArray((void **)&w->seam_first, w->seam_capacity, sizeof(int));
    w->seam_first = first;
    w->seam_capacity = capacity;
    return true;
}

// Find every static piece's closed faces afresh (see the file header).
static void Rebuild(World3d *w)
{
    const int count = w->bodies.count;
    w->seam_masks.count = 0;
    for (int i = 0; i < count; i++)
    {
        w->seam_first[i] = -1;
    }
    Polyhedron *neighbours = (Polyhedron *)TryAllocateBytes(SEAM_MAX_NEIGHBOURS * sizeof(Polyhedron));
    if (!neighbours)
    {
        return;
    }
    for (int i = 0; i < count; i++)
    {
        if (!IsStaticSolid(w, i))
        {
            continue;
        }
        const Body3d *body = &BODIES(w)[i];
        uint64_t masks[BODY3D_MAX_PIECES] = {0};
        bool any = false;
        for (int p = 0; p < body->piece_count; p++)
        {
            const Body3dPiecePose pose = Body3d_PiecePose(body, p);
            if (pose.shape == BODY3D_SHAPE_SPHERE)
            {
                continue; // No faces
            }
            const float reach = Body3d_PieceRadius(&body->pieces[p]);
            // The static pieces whose bounding spheres meet this one's (its own body's other pieces too).
            int neighbour_count = 0;
            for (int j = 0; j < count && neighbour_count < SEAM_MAX_NEIGHBOURS; j++)
            {
                if (!IsStaticSolid(w, j))
                {
                    continue;
                }
                const Body3d *other = &BODIES(w)[j];
                for (int q = 0; q < other->piece_count && neighbour_count < SEAM_MAX_NEIGHBOURS; q++)
                {
                    if (j == i && q == p)
                    {
                        continue;
                    }
                    const Body3dPiecePose other_pose = Body3d_PiecePose(other, q);
                    const float meet = reach + Body3d_PieceRadius(&other->pieces[q]) + SEAM_PLANE_TOLERANCE;
                    const Vector3d gap = VectorDiff_3d(pose.position, other_pose.position);
                    if (other_pose.shape == BODY3D_SHAPE_SPHERE || VectorDot_3d(gap, gap) > meet * meet)
                    {
                        continue;
                    }
                    PolyhedronOfPose(&other_pose, &neighbours[neighbour_count++]);
                }
            }
            Polyhedron solid;
            PolyhedronOfPose(&pose, &solid);
            masks[p] = ClosedFacesOf(&solid, neighbours, neighbour_count);
            any = any || masks[p] != 0;
        }
        if (any)
        {
            const int first = w->seam_masks.count;
            bool stored = true;
            for (int p = 0; p < body->piece_count && stored; p++)
            {
                stored = LArray_Push(&w->seam_masks, &masks[p]);
            }
            if (stored)
            {
                w->seam_first[i] = first;
            }
            else
            {
                w->seam_masks.count = first; // Out of memory: this body keeps open faces
            }
        }
    }
    FreeArray((void **)&neighbours, SEAM_MAX_NEIGHBOURS, sizeof(Polyhedron));
}

void World3dSeams_Update(World3d *w)
{
    const int count = w->bodies.count;
    if (!GrowSeamTable(w, count))
    {
        w->seam_valid = false;
        return;
    }
    const uint64_t key = LayoutKey(w);
    if (!w->seam_valid || key != w->seam_key || count != w->seam_body_count)
    {
        Rebuild(w);
        w->seam_key = key;
        w->seam_body_count = count;
        w->seam_valid = true;
    }
    // A static body's closed faces are part of what its contacts depend on (its shape key).
    for (int i = 0; i < count; i++)
    {
        if (w->seam_first[i] >= 0)
        {
            const uint64_t *masks = (const uint64_t *)w->seam_masks.items + w->seam_first[i];
            w->shape_key[i] = Hash_Fnv1a64(w->shape_key[i], masks, (size_t)BODIES(w)[i].piece_count * sizeof(uint64_t));
        }
    }
}

uint64_t World3dSeams_ClosedFaces(const World3d *w, int body, int piece)
{
    if (!w->seam_valid || body < 0 || body >= w->seam_body_count || w->seam_first[body] < 0)
    {
        return 0;
    }
    return ((const uint64_t *)w->seam_masks.items)[w->seam_first[body] + piece];
}

void World3dSeams_Free(World3d *w)
{
    FreeArray((void **)&w->seam_first, w->seam_capacity, sizeof(int));
    w->seam_capacity = 0;
    ClearLArray(&w->seam_masks);
    w->seam_valid = false;
}
