/**********************************************************************************************
*
WORLD 3D COLLISION DETECTION (implementation)
*
The narrow phase of the 3D world: turns the bodies' poses into contacts. It holds the static world's tests (the floor,
the border walls and the blocks), sphere tests, convex polyhedra by separating axes with face clipping, the matter
bodies' cell collision (boxes of cells, and sampled surface cells for two matter bodies) and the per-pair dispatch.
The step (world3d.c) calls CollideStatic and CollidePair; everything else here is private to this file apart from what
world3d_internal.h shares (PolyhedronOfPose, CellsOf, BodyReach). It mirrors world2d_contacts.c for the 2D world.
*
**********************************************************************************************/
#include "world/world3d_internal.h" // The shared includes, key helpers and types (also used by world3d.c, world3d_solver.c, world3d_raycast.c)

//----------------------------------------------------------------------------------
// Detection: the static world, planes and spheres
//----------------------------------------------------------------------------------

// Add one contact (body_b < 0 for the static world); dropped when memory runs out.
static void EmitContact(World3d *w, int body_a, int body_b, Vector3d normal, Vector3d point, float depth, uint64_t key)
{
    if (depth <= 0.0f)
    {
        return;
    }
    Contact3d contact = {.body_a = body_a, .body_b = body_b, .normal = normal, .point = point, .depth0 = depth, .key = key};
    LArray_Push(&w->contacts, &contact);
}

// Whether piece `p` of `body` is the hull matter derived from its cells (`has_cells`: the body is matter). Such a piece
// stands for the cells in the broad phase, shadows and ray casts, but a body collides by its cells, not by it.
bool IsDerivedHull(const Body3d *body, int p, bool has_cells)
{
    return has_cells && body->pieces[p].role == PIECE_ROLE_MATTER_HULL;
}
// Body `index` against the plane dot(n, p) = d (n points out of the solid side), piece by piece: a sphere's lowest
// point, or each corner of a box or hull, below it is a contact. `has_cells`: the body is matter, so its derived hull is
// left out (CollidePlaneCells tests its cells).
static void CollidePlane(World3d *w, int index, Vector3d n, float d, int key_kind, int key_other, bool has_cells)
{
    const Body3d *body = &BODIES(w)[index];
    if (VectorDot_3d(n, body->position) - d > Body3d_BoundingRadius(body))
    {
        return;
    }
    for (int p = 0; p < body->piece_count; p++)
    {
        if (IsDerivedHull(body, p, has_cells))
        {
            continue;
        }
        const Body3dPiecePose pose = Body3d_PiecePose(body, p);
        const float centre_height = VectorDot_3d(n, pose.position) - d;
        if (centre_height > Body3d_PieceRadius(&body->pieces[p]))
        {
            continue;
        }
        const uint64_t key = ContactKey3d(key_kind, index, key_other, 0) | PieceBits(p, 0);
        if (pose.shape == BODY3D_SHAPE_SPHERE)
        {
            float radius = pose.half_extents.x;
            Vector3d point = VectorDiff_3d(pose.position, VectorScale_3d(n, radius));
            EmitContact(w, index, -1, n, point, radius - centre_height, key | FEATURE_SPHERE);
            continue;
        }
        Vector3d corners[2 * BODY3D_MAX_HULL_POINTS];
        int count = Body3d_PoseCorners(&pose, corners);
        for (int k = 0; k < count; k++)
        {
            float height = VectorDot_3d(n, corners[k]) - d;
            if (height < 0.0f)
            {
                EmitContact(w, index, -1, n, corners[k], -height, key | (uint64_t)k);
            }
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

// The sign of x, with 0 counted as +.
static float SignOf(float x)
{
    return (x < 0.0f) ? -1.0f : 1.0f;
}

// A sphere piece `s` against a box or hull piece `x` (both placed, Body3d_PiecePose): the normal from `x` toward the
// sphere, the contact point and the depth. Worked out in x's own axes, where a box is (-h, h) on each axis and a hull
// is its footprint times (-h.z, h.z): the nearest point of the shape to the centre, or, with the centre inside, the
// nearest face to leave by. False when they do not touch.
static bool SphereSolidContact(const Body3dPiecePose *s, const Body3dPiecePose *x, Vector3d *out_normal,
                               Vector3d *out_point, float *out_depth)
{
    Basis3d r = Quaternion_ToBasis(x->orientation);
    Vector3d d = VectorDiff_3d(s->position, x->position);
    Vector3d local = Basis3d_TransposeMultiplyVector(r, d);
    const Vector3d h = x->half_extents;
    const float radius = s->half_extents.x;

    // The nearest point across (x, y): a box clamps; a hull keeps the point when it is inside the footprint, else
    // takes the nearest point of its outline. `inside_depth` / `inside_normal` are the nearest side to leave by.
    Vector2d across = {local.x, local.y};
    bool inside_across = true;
    float inside_depth = INFINITY;
    Vector2d inside_normal = {0.0f, 0.0f};
    if (x->shape == BODY3D_SHAPE_BOX)
    {
        inside_across = fabsf(local.x) < h.x && fabsf(local.y) < h.y;
        across = (Vector2d){ClampFloat(local.x, -h.x, h.x), ClampFloat(local.y, -h.y, h.y)};
        bool by_x = (h.x - fabsf(local.x)) < (h.y - fabsf(local.y));
        inside_depth = by_x ? h.x - fabsf(local.x) : h.y - fabsf(local.y);
        inside_normal = by_x ? (Vector2d){SignOf(local.x), 0.0f} : (Vector2d){0.0f, SignOf(local.y)};
    }
    else
    {
        float best_outside = INFINITY;
        for (int i = 0; i < x->hull_count; i++)
        {
            Vector2d a = x->hull_points[i];
            Vector2d b = x->hull_points[(i + 1) % x->hull_count];
            Vector2d edge = VectorDiff_2d(b, a);
            float length = VectorMagnitude_2d(edge);
            if (length < 1e-9f)
            {
                continue;
            }
            Vector2d outward = {edge.y / length, -edge.x / length}; // Right of a counter-clockwise edge
            float out_distance = ((across.x - a.x) * outward.x) + ((across.y - a.y) * outward.y);
            if (out_distance > 0.0f)
            {
                inside_across = false;
            }
            if (-out_distance < inside_depth)
            {
                inside_depth = -out_distance;
                inside_normal = outward;
            }
            // The nearest point of this edge to the centre (kept when it is the nearest of all edges).
            float t = ClampFloat((((local.x - a.x) * edge.x) + ((local.y - a.y) * edge.y)) / (length * length), 0.0f, 1.0f);
            Vector2d on_edge = {a.x + (edge.x * t), a.y + (edge.y * t)};
            float gap_sq = ((local.x - on_edge.x) * (local.x - on_edge.x)) + ((local.y - on_edge.y) * (local.y - on_edge.y));
            if (gap_sq < best_outside)
            {
                best_outside = gap_sq;
                if (!inside_across || out_distance > 0.0f)
                {
                    across = on_edge;
                }
            }
        }
        if (inside_across)
        {
            across = (Vector2d){local.x, local.y};
        }
    }

    Vector3d nearest = {across.x, across.y, ClampFloat(local.z, -h.z, h.z)};
    Vector3d gap = VectorDiff_3d(local, nearest);
    float distance = VectorMagnitude_3d(gap);
    Vector3d normal_local;
    if (distance > 1e-6f)
    {
        if (distance >= radius)
        {
            return false;
        }
        normal_local = VectorScale_3d(gap, 1.0f / distance);
        *out_depth = radius - distance;
    }
    else
    {
        // The centre is inside: out through the nearest side or cap.
        float cap_depth = h.z - fabsf(local.z);
        if (cap_depth < inside_depth)
        {
            normal_local = (Vector3d){0.0f, 0.0f, SignOf(local.z)};
            *out_depth = radius + cap_depth;
        }
        else
        {
            normal_local = (Vector3d){inside_normal.x, inside_normal.y, 0.0f};
            *out_depth = radius + inside_depth;
        }
    }
    *out_normal = Basis3d_MultiplyVector(r, normal_local);
    *out_point = VectorSum_3d(x->position, Basis3d_MultiplyVector(r, nearest));
    return true;
}

//----------------------------------------------------------------------------------
// Detection: convex polyhedra (boxes, hulls, blocks) by separating axes
//----------------------------------------------------------------------------------
// Two convex solids touch only if their shadows overlap on every axis that could separate them: each face normal of
// either, and the cross product of each edge direction of one with each of the other. The axis with the least overlap
// is the contact normal. On a face axis that face is the reference face: the other solid's face most against it (the
// incident face) is clipped to the reference face's sides, and each clipped point below the reference face is a
// contact (reduced to four). On an edge axis the closest points of the two edges give one contact. Faces are
// preferred over edges (and A's over B's) unless clearly worse, so a resting contact does not flicker between them.
// A solid is any convex polyhedron: its corners, its faces as corner loops, and its edges grouped by direction (parallel
// edges share a group, so each direction is crossed with the other solid's once; the edge that meets is then picked
// from the group, SupportEdge). Prisms (boxes, hulls, blocks) and convex pieces are built into the same form.

// The polyhedron type and its size limits (POLY_MAX_*, CLIP_MAX_POINTS) are in world/world3d_internal.h, as ray
// casting (world3d_raycast.c) reads them too.

// The vertex indices of face `f`, in counter-clockwise order seen from outside; returns how many.
static int FaceVertices(const Polyhedron *p, int f, int *out)
{
    const int first = p->face_first[f];
    const int count = p->face_first[f + 1] - first;
    for (int k = 0; k < count; k++)
    {
        out[k] = p->face_index[first + k];
    }
    return count;
}

// A prism: the counter-clockwise footprint `points` (n of them, in the solid's own x, y) from -half_height to
// +half_height along its own z, placed at `centre` with axes `r`. Every face is open.
static void BuildPrism(Polyhedron *p, Vector3d centre, Basis3d r, const Vector2d *points, int n, float half_height)
{
    p->centre = centre;
    Vector3d up = VectorScale_3d(r.basis_w, half_height);
    for (int i = 0; i < n; i++)
    {
        Vector3d across = VectorSum_3d(VectorScale_3d(r.basis_u, points[i].x), VectorScale_3d(r.basis_v, points[i].y));
        p->vertex[i] = VectorSum_3d(centre, VectorDiff_3d(across, up));
        p->vertex[n + i] = VectorSum_3d(centre, VectorSum_3d(across, up));
    }
    // Faces: caps along -z and +z, sides to the right of each counter-clockwise footprint edge.
    p->face_count = n + 2;
    p->face_normal[0] = VectorScale_3d(r.basis_w, -1.0f);
    p->face_normal[1] = r.basis_w;
    for (int i = 0; i < n; i++)
    {
        Vector2d a = points[i];
        Vector2d b = points[(i + 1) % n];
        Vector2d e = VectorNormalize_2d(VectorDiff_2d(b, a));
        p->face_normal[2 + i] = VectorSum_3d(VectorScale_3d(r.basis_u, e.y), VectorScale_3d(r.basis_v, -e.x));
    }
    p->face_offset[0] = VectorDot_3d(p->face_normal[0], p->vertex[0]);
    p->face_offset[1] = VectorDot_3d(p->face_normal[1], p->vertex[n]);
    for (int i = 0; i < n; i++)
    {
        p->face_offset[2 + i] = VectorDot_3d(p->face_normal[2 + i], p->vertex[i]);
    }
    for (int f = 0; f < p->face_count; f++)
    {
        p->face_open[f] = true;
    }
    // Face loops: the bottom (seen from below it runs the other way), the top, then each side.
    p->vertex_count = 2 * n;
    int index = 0;
    p->face_first[0] = index;
    for (int i = 0; i < n; i++)
    {
        p->face_index[index++] = n - 1 - i;
    }
    p->face_first[1] = index;
    for (int i = 0; i < n; i++)
    {
        p->face_index[index++] = n + i;
    }
    for (int i = 0; i < n; i++)
    {
        const int j = (i + 1) % n;
        p->face_first[2 + i] = index;
        p->face_index[index++] = i;
        p->face_index[index++] = j;
        p->face_index[index++] = n + j;
        p->face_index[index++] = n + i;
    }
    p->face_first[n + 2] = index;
    // Edges: the bottom and top outlines, then the uprights. Groups: bottom edge i with top edge n + i (group i), and
    // every upright (group n), so each direction is crossed once.
    p->edge_count = 3 * n;
    p->group_count = n + 1;
    for (int i = 0; i < n; i++)
    {
        p->edge_group[i] = i;
        p->edge_group[n + i] = i;
        p->edge_group[(2 * n) + i] = n;
        p->group_rep[i] = i;
    }
    p->group_rep[n] = 2 * n;
    for (int i = 0; i < n; i++)
    {
        int j = (i + 1) % n;
        p->edge_v0[i] = i;
        p->edge_v1[i] = j;
        p->edge_v0[n + i] = n + i;
        p->edge_v1[n + i] = n + j;
        p->edge_v0[(2 * n) + i] = i;
        p->edge_v1[(2 * n) + i] = n + i;
    }
    for (int e = 0; e < p->edge_count; e++)
    {
        p->edge_dir[e] = VectorNormalize_3d(VectorDiff_3d(p->vertex[p->edge_v1[e]], p->vertex[p->edge_v0[e]]));
    }
}

// A placed convex piece: its corners turned and moved into the world, its faces' normals turned with them, its edges
// and direction groups as the piece has them. Every face is open.
static void BuildConvex(Polyhedron *p, Vector3d centre, Basis3d r, const Body3dConvex *convex)
{
    p->centre = centre;
    p->vertex_count = convex->point_count;
    for (int i = 0; i < convex->point_count; i++)
    {
        p->vertex[i] = VectorSum_3d(centre, Basis3d_MultiplyVector(r, convex->points[i]));
    }
    p->face_count = convex->face_count;
    for (int f = 0; f < convex->face_count; f++)
    {
        p->face_normal[f] = Basis3d_MultiplyVector(r, Body3d_ConvexFaceNormal(convex, f));
        p->face_offset[f] = VectorDot_3d(p->face_normal[f], p->vertex[convex->face_index[convex->face_first[f]]]);
        p->face_open[f] = true;
        p->face_first[f] = convex->face_first[f];
    }
    p->face_first[convex->face_count] = convex->face_first[convex->face_count];
    for (int k = 0; k < convex->face_first[convex->face_count]; k++)
    {
        p->face_index[k] = convex->face_index[k];
    }
    p->edge_count = convex->edge_count;
    p->group_count = convex->group_count;
    for (int g = 0; g < convex->group_count; g++)
    {
        p->group_rep[g] = -1;
    }
    for (int e = 0; e < convex->edge_count; e++)
    {
        p->edge_v0[e] = convex->edge_v0[e];
        p->edge_v1[e] = convex->edge_v1[e];
        p->edge_dir[e] = VectorNormalize_3d(VectorDiff_3d(p->vertex[p->edge_v1[e]], p->vertex[p->edge_v0[e]]));
        p->edge_group[e] = convex->edge_group[e];
        if (p->group_rep[p->edge_group[e]] < 0)
        {
            p->group_rep[p->edge_group[e]] = e;
        }
    }
}

// The polyhedron of a placed box, hull or convex piece.
void PolyhedronOfPose(const Body3dPiecePose *pose, Polyhedron *out)
{
    Basis3d r = Quaternion_ToBasis(pose->orientation);
    if (pose->shape == BODY3D_SHAPE_CONVEX)
    {
        BuildConvex(out, pose->position, r, pose->convex);
        return;
    }
    if (pose->shape == BODY3D_SHAPE_BOX)
    {
        const Vector3d h = pose->half_extents;
        const Vector2d square[4] = {{-h.x, -h.y}, {h.x, -h.y}, {h.x, h.y}, {-h.x, h.y}};
        BuildPrism(out, pose->position, r, square, 4, h.z);
        return;
    }
    BuildPrism(out, pose->position, r, pose->hull_points, pose->hull_count, pose->half_extents.z);
}

// The smallest and largest of dot(axis, v) over the vertices.
static void ProjectPolyhedron(const Polyhedron *p, Vector3d axis, float *out_min, float *out_max)
{
    float lo = INFINITY, hi = -INFINITY;
    for (int i = 0; i < p->vertex_count; i++)
    {
        float d = VectorDot_3d(axis, p->vertex[i]);
        lo = fminf(lo, d);
        hi = fmaxf(hi, d);
    }
    *out_min = lo;
    *out_max = hi;
}

// A point of a clipped face with an id that names it the same way every step (for warm starting): below 32 an
// incident vertex, else 32 + 32 * (clip plane) + (the id of the edge's first point, low 5 bits).
typedef struct ClipPoint
{
    Vector3d p;
    int id;
} ClipPoint;

// Clip the polygon `in` to the half-space dot(p - origin, n) <= 0 (clip plane number `plane`); returns the points kept.
// A point on the plane is kept once, and an edge only makes a new point when it truly crosses (one end each side), so a
// face lying exactly along a side keeps the same points from step to step.
static int ClipPolygon(const ClipPoint *in, int count, Vector3d origin, Vector3d n, int plane, ClipPoint *out)
{
    int kept = 0;
    for (int i = 0; i < count && kept < CLIP_MAX_POINTS - 1; i++)
    {
        const ClipPoint *p = &in[i];
        const ClipPoint *q = &in[(i + 1) % count];
        float dp = VectorDot_3d(VectorDiff_3d(p->p, origin), n);
        float dq = VectorDot_3d(VectorDiff_3d(q->p, origin), n);
        if (dp <= 0.0f)
        {
            out[kept++] = *p;
        }
        if ((dp < 0.0f && dq > 0.0f) || (dp > 0.0f && dq < 0.0f))
        {
            out[kept++] = (ClipPoint){VectorSum_3d(p->p, VectorScale_3d(VectorDiff_3d(q->p, p->p), dp / (dp - dq))),
                                      32 + (32 * plane) + (p->id & 31)};
        }
    }
    return kept;
}

// Reduce `count` contact candidates (points with their depths) to at most four that hold the manifold: the deepest,
// the furthest from it, the one furthest from the line through those two, and the one furthest on the other side
// (areas measured about the normal `n`). Writes the kept indices; returns how many.
static int ReduceManifold(const ClipPoint *points, const float *depth, int count, Vector3d n, int *out)
{
    if (count <= 4)
    {
        for (int i = 0; i < count; i++)
        {
            out[i] = i;
        }
        return count;
    }
    int a = 0;
    for (int i = 1; i < count; i++)
    {
        a = (depth[i] > depth[a]) ? i : a;
    }
    int b = (a == 0) ? 1 : 0;
    for (int i = 0; i < count; i++)
    {
        Vector3d d = VectorDiff_3d(points[i].p, points[a].p);
        Vector3d db = VectorDiff_3d(points[b].p, points[a].p);
        b = (VectorDot_3d(d, d) > VectorDot_3d(db, db)) ? i : b;
    }
    // Signed area of (a, b, i) about n: one side positive, the other negative.
    int c = -1, e = -1;
    float best_c = 0.0f, best_e = 0.0f;
    Vector3d ab = VectorDiff_3d(points[b].p, points[a].p);
    for (int i = 0; i < count; i++)
    {
        float area = VectorDot_3d(VectorCross_3d(ab, VectorDiff_3d(points[i].p, points[a].p)), n);
        if (area > best_c)
        {
            best_c = area;
            c = i;
        }
        if (area < best_e)
        {
            best_e = area;
            e = i;
        }
    }
    int kept = 0;
    out[kept++] = a;
    out[kept++] = b;
    if (c >= 0)
    {
        out[kept++] = c;
    }
    if (e >= 0)
    {
        out[kept++] = e;
    }
    return kept;
}

// The closest points of segments p0-p1 and q0-q1 (each kept on its segment).
static void ClosestPointsOfSegments(Vector3d p0, Vector3d p1, Vector3d q0, Vector3d q1, Vector3d *out_p, Vector3d *out_q)
{
    Vector3d d1 = VectorDiff_3d(p1, p0);
    Vector3d d2 = VectorDiff_3d(q1, q0);
    Vector3d r = VectorDiff_3d(p0, q0);
    float a = VectorDot_3d(d1, d1);
    float e = VectorDot_3d(d2, d2);
    float f = VectorDot_3d(d2, r);
    float s = 0.0f, t = 0.0f;
    if (a > 1e-12f && e > 1e-12f)
    {
        float b = VectorDot_3d(d1, d2);
        float c = VectorDot_3d(d1, r);
        float denominator = (a * e) - (b * b);
        s = (denominator > 1e-12f) ? ClampFloat(((b * f) - (c * e)) / denominator, 0.0f, 1.0f) : 0.0f;
        t = ((b * s) + f) / e;
        if (t < 0.0f)
        {
            t = 0.0f;
            s = ClampFloat(-c / a, 0.0f, 1.0f);
        }
        else if (t > 1.0f)
        {
            t = 1.0f;
            s = ClampFloat((b - c) / a, 0.0f, 1.0f);
        }
    }
    *out_p = VectorSum_3d(p0, VectorScale_3d(d1, s));
    *out_q = VectorSum_3d(q0, VectorScale_3d(d2, t));
}

// Of the edges in direction group `group`, the one furthest along `l` (`toward_max`) or against it (the first such in
// edge order on a tie).
static int SupportEdge(const Polyhedron *p, int group, Vector3d l, bool toward_max)
{
    int best = -1;
    float best_d = 0.0f;
    for (int e = 0; e < p->edge_count; e++)
    {
        if (p->edge_group[e] != group)
        {
            continue;
        }
        float d = VectorDot_3d(l, p->vertex[p->edge_v0[e]]);
        if (best < 0 || (toward_max ? (d > best_d) : (d < best_d)))
        {
            best_d = d;
            best = e;
        }
    }
    return best;
}

// Whether pushing A along `push` (from B toward A) comes out of an open face of B: it must not follow (within about
// 45 degrees) the outward normal of a closed face (a block's face against another block).
static bool PushLeavesOpenFace(const Polyhedron *b, Vector3d push)
{
    for (int f = 0; f < b->face_count; f++)
    {
        if (!b->face_open[f] && VectorDot_3d(push, b->face_normal[f]) > 0.7f)
        {
            return false;
        }
    }
    return true;
}

// Whether any face of `p` is closed.
static bool HasClosedFace(const Polyhedron *p)
{
    for (int f = 0; f < p->face_count; f++)
    {
        if (!p->face_open[f])
        {
            return true;
        }
    }
    return false;
}

// Whether a contact that pushes A along `push` (from B toward A) keeps to both solids' open faces: B is left by an open
// face (PushLeavesOpenFace), and A is not pushed so that B comes out through one of A's closed faces (B moves along
// -push relative to A). Either side may have closed faces: a block, a matter cell box, or a static piece against its
// neighbours (SEAMS, world3d_seams.c). `a_closed` / `b_closed` say whether each has any, to skip the scan when not.
static bool PushKeepsToOpenFaces(const Polyhedron *a, const Polyhedron *b, bool a_closed, bool b_closed, Vector3d push)
{
    return (!b_closed || PushLeavesOpenFace(b, push)) && (!a_closed || PushLeavesOpenFace(a, VectorScale_3d(push, -1.0f)));
}

// Solid A (body_a) against solid B (body_b, or the static world when < 0), with contacts keyed from `key_base`. Edge
// contacts are used only when `edges` is set (a block's edges meet other blocks or the floor). No contact may push
// either solid out through a closed face (PushKeepsToOpenFaces), and only open faces may be the contact face.
static void CollidePolyhedra(World3d *w, int body_a, int body_b, const Polyhedron *a, const Polyhedron *b, bool edges,
                             uint64_t key_base)
{
    const Vector3d between = VectorDiff_3d(b->centre, a->centre); // From A toward B
    const bool a_closed = HasClosedFace(a);
    const bool b_closed = HasClosedFace(b);
    float best_face_a = INFINITY, best_face_b = INFINITY, best_edge = INFINITY;
    int face_a = -1, face_b = -1, edge_a = -1, edge_b = -1;
    Vector3d edge_axis = {0};

    // A's faces: how far B reaches below each (its least projection against the face plane).
    for (int f = 0; f < a->face_count; f++)
    {
        float lo, hi;
        ProjectPolyhedron(b, a->face_normal[f], &lo, &hi);
        float overlap = a->face_offset[f] - lo;
        if (overlap < 0.0f)
        {
            return;
        }
        if (overlap < best_face_a &&
            PushKeepsToOpenFaces(a, b, a_closed, b_closed, VectorScale_3d(a->face_normal[f], -1.0f)))
        {
            best_face_a = overlap;
            face_a = f;
        }
    }
    // B's faces, likewise (only open ones may be the contact face, but every one can separate).
    for (int f = 0; f < b->face_count; f++)
    {
        float lo, hi;
        ProjectPolyhedron(a, b->face_normal[f], &lo, &hi);
        float overlap = b->face_offset[f] - lo;
        if (overlap < 0.0f)
        {
            return;
        }
        if (b->face_open[f] && overlap < best_face_b && PushKeepsToOpenFaces(a, b, a_closed, b_closed, b->face_normal[f]))
        {
            best_face_b = overlap;
            face_b = f;
        }
    }
    // Edge pairs: each edge direction group of A with each of B (a prism's: its bottom outline's directions, the top
    // repeating them, and one upright); the edge used for a contact is then the one of that direction furthest toward
    // the other solid (SupportEdge).
    for (int ia = 0; ia < a->group_count; ia++)
    {
        for (int jb = 0; jb < b->group_count; jb++)
        {
            const int i_rep = a->group_rep[ia];
            const int j_rep = b->group_rep[jb];
            Vector3d l = VectorCross_3d(a->edge_dir[i_rep], b->edge_dir[j_rep]);
            float length = VectorMagnitude_3d(l);
            if (length < 0.05f)
            {
                // (Nearly) parallel edges, within about 3 degrees: the cross product's direction is mostly rounding
                // error, so it is left to the face normals, which cover it.
                continue;
            }
            l = VectorScale_3d(l, SignOf(VectorDot_3d(l, between)) / length); // From A toward B
            float a_lo, a_hi, b_lo, b_hi;
            ProjectPolyhedron(a, l, &a_lo, &a_hi);
            ProjectPolyhedron(b, l, &b_lo, &b_hi);
            float overlap = a_hi - b_lo;
            if (overlap < 0.0f)
            {
                return;
            }
            if (!edges || overlap >= best_edge ||
                !PushKeepsToOpenFaces(a, b, a_closed, b_closed, VectorScale_3d(l, -1.0f)))
            {
                continue;
            }
            // The pair only matters if these are the edges that meet: A's edge at its far side along l, B's at its
            // near side (each edge's ends at its solid's extreme, within a hair; l is at right angles to both edges,
            // so each edge's two ends project alike).
            const int i = SupportEdge(a, ia, l, true);
            const int j = SupportEdge(b, jb, l, false);
            float a_reach = VectorDot_3d(l, a->vertex[a->edge_v0[i]]);
            float b_reach = VectorDot_3d(l, b->vertex[b->edge_v0[j]]);
            if (a_reach >= a_hi - 1e-3f && b_reach <= b_lo + 1e-3f)
            {
                best_edge = overlap;
                edge_a = i;
                edge_b = j;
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
    if (edge_a >= 0 && best_edge < (edge_tolerance * best_face) - absolute_tolerance)
    {
        Vector3d on_a, on_b;
        ClosestPointsOfSegments(a->vertex[a->edge_v0[edge_a]], a->vertex[a->edge_v1[edge_a]], b->vertex[b->edge_v0[edge_b]],
                                b->vertex[b->edge_v1[edge_b]], &on_a, &on_b);
        EmitContact(w, body_a, body_b, VectorScale_3d(edge_axis, -1.0f), VectorScale_3d(VectorSum_3d(on_a, on_b), 0.5f),
                    best_edge, key_base | (uint64_t)((1 << 19) | (edge_a << 7) | edge_b));
        return;
    }
    if ((use_b ? face_b : face_a) < 0)
    {
        return; // Every face that could push is closed (the solid is inside the blocks)
    }

    // Face contact: the reference face, and the incident solid's face most against it.
    const Polyhedron *ref = use_b ? b : a;
    const Polyhedron *inc = use_b ? a : b;
    const int ref_face = use_b ? face_b : face_a;
    const Vector3d n_ref = ref->face_normal[ref_face]; // Out of the reference face, toward the incident solid
    int inc_face = 0;
    for (int f = 1; f < inc->face_count; f++)
    {
        if (VectorDot_3d(inc->face_normal[f], n_ref) < VectorDot_3d(inc->face_normal[inc_face], n_ref))
        {
            inc_face = f;
        }
    }
    int inc_vertices[POLY_MAX_FACE_VERTS];
    int inc_count = FaceVertices(inc, inc_face, inc_vertices);
    ClipPoint polygon[CLIP_MAX_POINTS], clipped[CLIP_MAX_POINTS];
    for (int i = 0; i < inc_count; i++)
    {
        polygon[i] = (ClipPoint){inc->vertex[inc_vertices[i]], inc_vertices[i]};
    }
    // Clip it to each side of the reference face: the plane through each edge, facing outward (edge x normal for a
    // counter-clockwise face).
    int ref_vertices[POLY_MAX_FACE_VERTS];
    int ref_count = FaceVertices(ref, ref_face, ref_vertices);
    int count = inc_count;
    for (int e = 0; e < ref_count && count > 0; e++)
    {
        Vector3d r0 = ref->vertex[ref_vertices[e]];
        Vector3d r1 = ref->vertex[ref_vertices[(e + 1) % ref_count]];
        Vector3d side = VectorNormalize_3d(VectorCross_3d(VectorDiff_3d(r1, r0), n_ref));
        count = ClipPolygon(polygon, count, r0, side, e, clipped);
        for (int i = 0; i < count; i++)
        {
            polygon[i] = clipped[i];
        }
    }

    // The points below the reference face, at most four of them, each half way between the two surfaces. The normal
    // from B toward A is the reference normal when B is the reference solid, else its reverse.
    ClipPoint below[CLIP_MAX_POINTS];
    float depth[CLIP_MAX_POINTS];
    int below_count = 0;
    for (int i = 0; i < count; i++)
    {
        float separation = VectorDot_3d(n_ref, polygon[i].p) - ref->face_offset[ref_face];
        if (separation < 0.0f)
        {
            below[below_count] = (ClipPoint){VectorDiff_3d(polygon[i].p, VectorScale_3d(n_ref, 0.5f * separation)),
                                             polygon[i].id};
            depth[below_count++] = -separation;
        }
    }
    int kept[4];
    int kept_count = ReduceManifold(below, depth, below_count, n_ref, kept);
    Vector3d normal = use_b ? n_ref : VectorScale_3d(n_ref, -1.0f);
    for (int i = 0; i < kept_count; i++)
    {
        const ClipPoint *p = &below[kept[i]];
        EmitContact(w, body_a, body_b, normal, p->p, depth[kept[i]],
                    key_base | (uint64_t)(((use_b ? 1 : 0) << 18) | (ref_face << 10) | (p->id & 0x3FF)));
    }
}

// Body `index` against the footprint wall of absent cell (col, row): a wall column of unlimited height (absent cells are
// outside the world, as the grid's edge is). It is tested as a column one cell across from the floor to above the body's
// top, so the body is always beside it and is pushed out sideways, never up onto it. A sphere touches its nearest point
// (or, when its centre is inside, leaves by the nearest open side); a box or hull is collided as a solid against the
// column (CollidePolyhedra), whose top, bottom and sides against other footprint walls (or the border) are closed.
static void CollideFootprintWall(World3d *w, const StaticWorld *world, int index, int col, int row)
{
    const Body3d *body = &BODIES(w)[index];
    const Space2d *space = world->space;
    const int cell = (row * space->columns) + col;
    const float top = fmaxf(body->position.z + BodyReach(body) + 1.0f, 1.0f);
    Vector3d min = {world->origin_x + (float)col, world->origin_y + (float)row, 0.0f};
    Vector3d max = {min.x + 1.0f, min.y + 1.0f, top};
    // Open sides: where the neighbour is inside the world (its own wall covers the side otherwise).
    bool open_west = !World3d_IsFootprintWall(space, col - 1, row);
    bool open_east = !World3d_IsFootprintWall(space, col + 1, row);
    bool open_south = !World3d_IsFootprintWall(space, col, row - 1);
    bool open_north = !World3d_IsFootprintWall(space, col, row + 1);

    // The column as a four-sided prism: its footprint's edges run -y, +x, +y, -x sides in turn (BuildPrism's side
    // faces 2 .. 5); its bottom stands on the floor and its top is above the body, both closed. Built once for every piece.
    const Vector2d square[4] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}};
    Polyhedron column;
    bool column_built = false;

    for (int p = 0; p < body->piece_count; p++)
    {
        const Body3dPiecePose pose = Body3d_PiecePose(body, p);
        const uint64_t key = ContactKey3d(KEY_KIND_BLOCK, index, cell, 0) | PieceBits(p, 0);
        // The piece's nearest point of the column's box: none of it can touch when that is beyond its reach.
        const Vector3d c = pose.position;
        Vector3d nearest = {ClampFloat(c.x, min.x, max.x), ClampFloat(c.y, min.y, max.y), ClampFloat(c.z, min.z, max.z)};
        Vector3d gap = VectorDiff_3d(c, nearest);
        float distance = VectorMagnitude_3d(gap);
        if (distance >= Body3d_PieceRadius(&body->pieces[p]))
        {
            continue;
        }
        if (pose.shape == BODY3D_SHAPE_SPHERE)
        {
            unsigned open = (open_west ? 1u : 0u) | (open_east ? 2u : 0u) | (open_south ? 4u : 0u) | (open_north ? 8u : 0u);
            const float radius = pose.half_extents.x;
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
                continue;
            }
            EmitContact(w, index, -1, normal, nearest, depth, key | FEATURE_SPHERE);
            continue;
        }
        if (!column_built)
        {
            BuildPrism(&column, (Vector3d){(min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f, top * 0.5f},
                       (Basis3d){{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}, square, 4, top * 0.5f);
            column.face_open[0] = false;
            column.face_open[1] = false;
            column.face_open[2] = open_south;
            column.face_open[3] = open_east;
            column.face_open[4] = open_north;
            column.face_open[5] = open_west;
            column_built = true;
        }
        Polyhedron solid;
        PolyhedronOfPose(&pose, &solid);
        CollidePolyhedra(w, index, -1, &solid, &column, false, key);
    }
}
//----------------------------------------------------------------------------------
// Matter bodies: collision by their cells
//----------------------------------------------------------------------------------
// A 3D matter body (world/matter_body3d.h) collides by its CELLS, not by its pieces: by the collision boxes of its grid's
// chunks (MatterGrid_ChunkBoxes), so its holes and dents collide as they are drawn. Only the boxes near the other side
// are tested. A box's faces inside the matter are closed (as a block's against its neighbours), so nothing is pushed out
// through them. Its pieces (the hull) still serve everything else a shape is used for (the static blocks, shadows,
// picking). The pair's body order is kept (body A the lower index), as the touch events read it.

// The cells `body` collides by, or NULL for a body that collides by its pieces.
MatterGrid *CellsOf(const Body3d *body)
{
    if (body->id == INVALID_ENTITY_ID)
    {
        return NULL;
    }
    return Matter_GridOf(body->id);
}

// How far the grid's box reaches from the body's centre of mass (the grid is placed in the body's axes from it): its
// furthest corner.
static float CellsReach(const MatterGrid *grid)
{
    const float s = grid->cell_size;
    const Vector3d lo = grid->origin;
    const Vector3d hi = {lo.x + (s * (float)grid->dim_x), lo.y + (s * (float)grid->dim_y), lo.z + (s * (float)grid->dim_z)};
    const float x = fmaxf(fabsf(lo.x), fabsf(hi.x));
    const float y = fmaxf(fabsf(lo.y), fabsf(hi.y));
    const float z = fmaxf(fabsf(lo.z), fabsf(hi.z));
    return sqrtf((x * x) + (y * y) + (z * z));
}

// The body's reach for the broad phase and the pair and plane tests: its bounding radius, widened for a matter body to
// its cells' box (the hull, taken in 14 directions, can sit a little inside the outermost cells).
float BodyReach(const Body3d *body)
{
    const float radius = Body3d_BoundingRadius(body);
    const MatterGrid *cells = CellsOf(body);
    return cells ? fmaxf(radius, CellsReach(cells)) : radius;
}

// The name of chunk `chunk`'s box `box` (a chunk's boxes are fewer than its 4096 cells, so 12 bits hold the box).
static uint32_t CellBoxId(int chunk, int box)
{
    return ((uint32_t)chunk << 12) | (uint32_t)box;
}

// The piece bits of a contact between a piece named `piece_id` and the cell box `box_id`: both hashed into the 10 bits
// of PieceBits. A pair of contacts may rarely share a key; that only gives them one warm start between them.
static uint64_t CellPairBits(uint32_t piece_id, uint32_t box_id)
{
    uint32_t h = (piece_id * 0x9E3779B1u) ^ (box_id * 0x85EBCA77u);
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    return (uint64_t)(h & 0x3FFu) << 20;
}

// A collision box of `grid` (the cells of `body`, whose axes are `axes`) placed in the world as a box pose: chunk
// `chunk`'s box `box`.
static Body3dPiecePose CellBoxPoseAt(Vector3d position, Quaternion3d orientation, Basis3d axes, const MatterGrid *grid,
                                     int chunk, const MatterCellBox *box);
static Body3dPiecePose CellBoxPose(const Body3d *body, Basis3d axes, const MatterGrid *grid, int chunk,
                                   const MatterCellBox *box)
{
    return CellBoxPoseAt(body->position, body->orientation, axes, grid, chunk, box);
}
// As CellBoxPose, for a grid placed at `position` turned to `orientation` (whose axes are `axes`): a matter body's pose,
// or the world's own frame for its volume (no turn, at the world-local origin).
static Body3dPiecePose CellBoxPoseAt(Vector3d position, Quaternion3d orientation, Basis3d axes, const MatterGrid *grid,
                                     int chunk, const MatterCellBox *box)
{
    int first[3];
    MatterGrid_ChunkFirstCell(grid, chunk, first);
    const float s = grid->cell_size;
    // Its centre in the body's axes: the middle of cells first + lo .. first + hi.
    const Vector3d local = {grid->origin.x + (s * 0.5f * (float)((2 * first[0]) + box->lo[0] + box->hi[0] + 1)),
                            grid->origin.y + (s * 0.5f * (float)((2 * first[1]) + box->lo[1] + box->hi[1] + 1)),
                            grid->origin.z + (s * 0.5f * (float)((2 * first[2]) + box->lo[2] + box->hi[2] + 1))};
    const Vector3d offset = Basis3d_MultiplyVector(axes, local);
    Body3dPiecePose pose = {0};
    pose.shape = BODY3D_SHAPE_BOX;
    pose.position = VectorSum_3d(position, offset);
    pose.orientation = orientation;
    pose.half_extents = (Vector3d){s * 0.5f * (float)(box->hi[0] - box->lo[0] + 1), s * 0.5f * (float)(box->hi[1] - box->lo[1] + 1),
                                   s * 0.5f * (float)(box->hi[2] - box->lo[2] + 1)};
    return pose;
}

// The solid of a placed cell box, its faces inside the matter (`closed`, MatterCellBox) closed.
static void CellBoxPolyhedron(const Body3dPiecePose *pose, uint8_t closed, Polyhedron *out)
{
    const Vector3d h = pose->half_extents;
    const Vector2d square[4] = {{-h.x, -h.y}, {h.x, -h.y}, {h.x, h.y}, {-h.x, h.y}};
    BuildPrism(out, pose->position, Quaternion_ToBasis(pose->orientation), square, 4, h.z);
    // The prism's faces are -z, +z, then the sides of the footprint's edges in turn (-y, +x, +y, -x); the closed bits
    // are in MatterFace order (+x, -x, +y, -y, +z, -z).
    static const int kPrismFace[MATTER_FACE_DIRECTIONS] = {3, 5, 4, 2, 1, 0};
    for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
    {
        if (closed & (1u << d))
        {
            out->face_open[kPrismFace[d]] = false;
        }
    }
}

static bool KeepSphereOffClosedFaces(const Polyhedron *solid, uint64_t closed, Vector3d centre, float radius,
                                     Vector3d point, Vector3d *normal, float *depth);
// The closed faces of `p` as bits (bit f: face f), the form KeepSphereOffClosedFaces takes.
static uint64_t ClosedFaceBits(const Polyhedron *p)
{
    uint64_t bits = 0;
    for (int f = 0; f < p->face_count && f < 64; f++)
    {
        bits |= p->face_open[f] ? 0ull : (1ull << f);
    }
    return bits;
}

// The faces of world volume box `box` (chunk `chunk`'s, MatterCellBox order +x, -x, +y, -y, +z, -z) that are closed beyond
// the cells: its bottom on the floor, and a side against the border or against footprint walls all along it (the walls
// stand there, so nothing may be pushed out through that side). The cells' own closed bits come with the box.
static uint8_t VolumeBoxWalls(const MatterGrid *grid, const Space2d *footprint, int chunk, const MatterCellBox *box)
{
    int first[3];
    MatterGrid_ChunkFirstCell(grid, chunk, first);
    const int lo[3] = {first[0] + box->lo[0], first[1] + box->lo[1], first[2] + box->lo[2]};
    const int hi[3] = {first[0] + box->hi[0], first[1] + box->hi[1], first[2] + box->hi[2]};
    uint8_t closed = (lo[2] == 0) ? (uint8_t)(1u << 5) : 0u; // -z: the floor
    // Each side (+x, -x, +y, -y): the column or row of footprint cells just beyond it.
    for (int d = 0; d < 4; d++)
    {
        const int axis = d / 2;
        const int layer = (d % 2 == 0) ? hi[axis] + 1 : lo[axis] - 1;
        const int other = 1 - axis;
        bool walled = true;
        for (int i = lo[other]; i <= hi[other] && walled; i++)
        {
            walled = (axis == 0) ? World3d_IsFootprintWall(footprint, layer, i) : World3d_IsFootprintWall(footprint, i, layer);
        }
        closed |= walled ? (uint8_t)(1u << d) : 0u;
    }
    return closed;
}

// Piece `pose` of body `other` (bounding radius `reach`; `piece_id` names it in the contact keys) against the cells
// `grid` placed at `position` turned to `orientation` (axes `axes`): each collision box whose cells the piece's bounding
// box (in the grid's cells) overlaps, tested as a solid with its closed faces closed (a sphere by its nearest point, kept
// off the closed faces it touches). The contacts come out with `other` as body A and `body_b` as B (-1: the static
// world), keyed from `pair`. With `footprint` set the grid is the world's volume: each box's faces against the floor,
// the border and footprint walls are closed too (VolumeBoxWalls), and each contact is keyed by the column the box
// stands in (a BLOCK touch).
static void CollidePieceWithGrid(World3d *w, int other, const Body3dPiecePose *pose, float reach, uint32_t piece_id,
                                 MatterGrid *grid, Vector3d position, Quaternion3d orientation, Basis3d axes, int body_b,
                                 uint64_t pair, const Space2d *footprint)
{
    // The piece's centre in the grid's axes, then the cells its bounding box covers.
    const Vector3d from_frame = VectorDiff_3d(pose->position, position);
    const Vector3d in_frame = Basis3d_TransposeMultiplyVector(axes, from_frame);
    const float local[3] = {in_frame.x, in_frame.y, in_frame.z};
    const float origin[3] = {grid->origin.x, grid->origin.y, grid->origin.z};
    const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
    const float s = grid->cell_size;
    int lo[3], hi[3];
    for (int a = 0; a < 3; a++)
    {
        lo[a] = (int)floorf((local[a] - reach - origin[a]) / s);
        hi[a] = (int)floorf((local[a] + reach - origin[a]) / s);
        lo[a] = (lo[a] < 0) ? 0 : lo[a];
        hi[a] = (hi[a] >= dims[a]) ? dims[a] - 1 : hi[a];
        if (lo[a] > hi[a])
        {
            return; // Beyond the grid's box
        }
    }
    const bool is_sphere = pose->shape == BODY3D_SHAPE_SPHERE;
    Polyhedron solid;
    if (!is_sphere)
    {
        PolyhedronOfPose(pose, &solid);
    }
    for (int cz = lo[2] >> MATTER_CHUNK_SHIFT; cz <= hi[2] >> MATTER_CHUNK_SHIFT; cz++)
    {
        for (int cy = lo[1] >> MATTER_CHUNK_SHIFT; cy <= hi[1] >> MATTER_CHUNK_SHIFT; cy++)
        {
            for (int cx = lo[0] >> MATTER_CHUNK_SHIFT; cx <= hi[0] >> MATTER_CHUNK_SHIFT; cx++)
            {
                const int chunk = ((cz * grid->chunks_y) + cy) * grid->chunks_x + cx;
                int count = 0;
                const MatterCellBox *boxes = MatterGrid_ChunkBoxes(grid, chunk, &count);
                int first[3];
                MatterGrid_ChunkFirstCell(grid, chunk, first);
                for (int i = 0; i < count; i++)
                {
                    const MatterCellBox *box = &boxes[i];
                    // Only boxes whose cells meet the piece's.
                    bool meets = true;
                    for (int a = 0; a < 3 && meets; a++)
                    {
                        meets = (first[a] + box->hi[a] >= lo[a]) && (first[a] + box->lo[a] <= hi[a]);
                    }
                    if (!meets)
                    {
                        continue;
                    }
                    const Body3dPiecePose cell = CellBoxPoseAt(position, orientation, axes, grid, chunk, box);
                    uint8_t closed = box->closed;
                    uint64_t key = pair | CellPairBits(piece_id, CellBoxId(chunk, i));
                    if (footprint)
                    {
                        closed |= VolumeBoxWalls(grid, footprint, chunk, box);
                        const int column = ((first[1] + box->lo[1]) * footprint->columns) + first[0] + box->lo[0];
                        key = ContactKey3d(KEY_KIND_BLOCK, other, column, 0) | CellPairBits(piece_id, CellBoxId(chunk, i));
                    }
                    if (is_sphere)
                    {
                        Vector3d normal, point;
                        float depth;
                        bool touching = SphereSolidContact(pose, &cell, &normal, &point, &depth);
                        if (touching && footprint)
                        {
                            // The world's blocks keep a ball off their closed faces, as a static piece's seams do.
                            Polyhedron box_faces;
                            CellBoxPolyhedron(&cell, closed, &box_faces);
                            touching = KeepSphereOffClosedFaces(&box_faces, ClosedFaceBits(&box_faces), pose->position,
                                                                pose->half_extents.x, point, &normal, &depth);
                        }
                        if (touching)
                        {
                            EmitContact(w, other, body_b, normal, point, depth, key | FEATURE_SPHERE);
                        }
                        continue;
                    }
                    Polyhedron cell_solid;
                    CellBoxPolyhedron(&cell, closed, &cell_solid);
                    CollidePolyhedra(w, other, body_b, &solid, &cell_solid, true, key);
                }
            }
        }
    }
}

// Piece `pose` of body `other` against the cells `grid` of the matter body `matter` (CollidePieceWithGrid at the matter
// body's pose). Contacts are keyed from `pair`, the pair's key, and keep its body order (body A the lower index).
static void CollidePieceWithCells(World3d *w, int other, const Body3dPiecePose *pose, float reach, uint32_t piece_id,
                                  int matter, MatterGrid *grid, uint64_t pair)
{
    const Body3d *body = &BODIES(w)[matter];
    const int first_contact = w->contacts.count;
    CollidePieceWithGrid(w, other, pose, reach, piece_id, grid, body->position, body->orientation,
                         Quaternion_ToBasis(body->orientation), matter, pair, NULL);
    // The contacts came out with the other body as A (the normal from the matter toward it); when the matter body is
    // the lower index it is the pair's A, so they are turned round.
    if (matter < other)
    {
        for (int i = first_contact; i < w->contacts.count; i++)
        {
            Contact3d *k = &CONTACTS(w)[i];
            k->body_a = matter;
            k->body_b = other;
            k->normal = VectorScale_3d(k->normal, -1.0f);
        }
    }
}
// SAMPLED SURFACE CELLS (two matter bodies). The body with fewer cells, the SAMPLER, is tested cell by cell against the
// other's grid (the TARGET) with direct lookups instead of box-against-box tests: each cell on its surface (a cell of one
// of its collision boxes on a face the box leaves open) is a ball of half a cell at the cell's centre. Its centre is put
// in the target's cells: when that cell holds matter, the ball is in by the distance out through the cell's nearest
// open face plus its radius, along that face's direction; otherwise it is a ball against each cube of matter it can
// reach (across a face, an edge or a corner), in by its radius less the distance to the cube's nearest point, along the
// line from that point to its centre. The deepest such overlap is the sample's contact, keyed
// by the sampler's cell (so it keeps its warm start). A ragged pile so costs a few lookups per surface cell rather than
// thousands of solid tests; the pair's contacts are then cut to the contact limit like any matter pair's.

// The direction of face d (MatterFace order: +x, -x, +y, -y, +z, -z) as a unit vector of the grid's axes.
static Vector3d FaceDirection(int d)
{
    static const Vector3d directions[MATTER_FACE_DIRECTIONS] = {{1.0f, 0.0f, 0.0f},  {-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f},
                                                                {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},  {0.0f, 0.0f, -1.0f}};
    return directions[d];
}

// One sample of the sampler (a ball of `radius` at world-local `centre`) against the target's cells `grid` (body
// `target`, axes `axes`): its overlap depth (0: none) and the target's outward normal there (world-local, unit), into
// *out_normal. A ball whose centre is in an empty cell is tested against every cube of matter its bounding box
// reaches, by the cube's nearest point, so the cubes across an edge or a corner hold it as well as those across a face.
static float SampleAgainstCells(const Body3d *target, Basis3d axes, const MatterGrid *grid, Vector3d centre, float radius,
                                Vector3d *out_normal)
{
    // The centre in the target's cells, in cell units from cell (0, 0, 0)'s minimum corner.
    const Vector3d from = VectorDiff_3d(centre, target->position);
    const float s = grid->cell_size;
    const Vector3d in_body = Basis3d_TransposeMultiplyVector(axes, from);
    const float q[3] = {(in_body.x - grid->origin.x) / s, (in_body.y - grid->origin.y) / s,
                        (in_body.z - grid->origin.z) / s};
    const int c[3] = {(int)floorf(q[0]), (int)floorf(q[1]), (int)floorf(q[2])};
    const float r = radius / s; // The radius in the target's cells
    float best = 0.0f;
    Vector3d best_normal = {0.0f, 0.0f, 0.0f}; // In the target's axes, out of the matter toward the sample
    if (MatterGrid_IsSolid(grid, c[0], c[1], c[2]))
    {
        // Inside matter: out through the nearest face that leads to no matter.
        float nearest = INFINITY;
        for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
        {
            const int a = d / 2, sign = (d % 2 == 0) ? 1 : -1;
            int n[3] = {c[0], c[1], c[2]};
            n[a] += sign;
            if (MatterGrid_IsSolid(grid, n[0], n[1], n[2]))
            {
                continue;
            }
            const float distance = (sign > 0) ? ((float)(c[a] + 1) - q[a]) : (q[a] - (float)c[a]);
            if (distance < nearest)
            {
                nearest = distance;
                best_normal = FaceDirection(d);
            }
        }
        best = isfinite(nearest) ? nearest + r : 0.0f; // A cell buried on every side: other samples meet the surface
    }
    else
    {
        // In an empty cell (or outside the grid): the ball against every cube of matter its box reaches, by the
        // cube's nearest point to the centre. That takes in the cubes across an edge or a corner as well as those
        // across a face, so a ball over the very edge of a ledge still rests on it (its normal then turns round the
        // edge); over a flat surface the cube straight under it is the nearest, so the normal stays the face's.
        int lo[3], hi[3];
        for (int a = 0; a < 3; a++)
        {
            lo[a] = (int)floorf(q[a] - r);
            hi[a] = (int)floorf(q[a] + r);
        }
        for (int z = lo[2]; z <= hi[2]; z++)
        {
            for (int y = lo[1]; y <= hi[1]; y++)
            {
                for (int x = lo[0]; x <= hi[0]; x++)
                {
                    if (!MatterGrid_IsSolid(grid, x, y, z))
                    {
                        continue;
                    }
                    // The cube's nearest point: the centre clamped to it, axis by axis.
                    const int cell[3] = {x, y, z};
                    Vector3d away = {0.0f, 0.0f, 0.0f};
                    float *components[3] = {&away.x, &away.y, &away.z};
                    for (int a = 0; a < 3; a++)
                    {
                        const float nearest = ClampFloat(q[a], (float)cell[a], (float)(cell[a] + 1));
                        *components[a] = q[a] - nearest;
                    }
                    const float distance = sqrtf(VectorDot_3d(away, away));
                    const float depth = r - distance;
                    if (depth <= best)
                    {
                        continue;
                    }
                    best = depth;
                    // Out of the cube toward the centre (on the cube's surface exactly: from its middle).
                    best_normal = (distance > 1e-6f)
                                      ? VectorScale_3d(away, 1.0f / distance)
                                      : VectorNormalize_3d((Vector3d){q[0] - ((float)x + 0.5f), q[1] - ((float)y + 0.5f),
                                                                      q[2] - ((float)z + 0.5f)});
                }
            }
        }
    }
    if (best <= 0.0f)
    {
        return 0.0f;
    }
    *out_normal = Basis3d_MultiplyVector(axes, best_normal);
    return best * s;
}

// Whether a ball of `radius` at world-local `centre` reaches the box of `grid`'s cells (the target `body`'s, whose axes are
// `axes`): the distance from the centre to that box, measured in the body's own axes, is at most the radius. A ball that does
// not reach it cannot touch a cell of the grid, so the samples and boxes of the other body far from it are skipped.
static bool ReachesCellsBox(const Body3d *body, Basis3d axes, const MatterGrid *grid, Vector3d centre, float radius)
{
    const Vector3d in_body = Basis3d_TransposeMultiplyVector(axes, VectorDiff_3d(centre, body->position));
    const float local[3] = {in_body.x, in_body.y, in_body.z};
    const float lo[3] = {grid->origin.x, grid->origin.y, grid->origin.z};
    const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
    float outside = 0.0f; // Squared distance from the box, axis by axis
    for (int a = 0; a < 3; a++)
    {
        const float hi = lo[a] + (grid->cell_size * (float)dims[a]);
        const float gap = (local[a] < lo[a]) ? lo[a] - local[a] : (local[a] > hi ? local[a] - hi : 0.0f);
        outside += gap * gap;
    }
    return outside <= radius * radius;
}
// The pair a < b of matter bodies by sampled surface cells (see above): `sampler` (a or b, cells `samples`) against
// `target` (the other, cells `cells`). Contacts keep the pair's order (A the lower index, the normal from B toward A).
static void CollideSampledCells(World3d *w, int a, int sampler, MatterGrid *samples, int target, MatterGrid *cells,
                                uint64_t pair)
{
    const Body3d *body_s = &BODIES(w)[sampler];
    const Body3d *body_t = &BODIES(w)[target];
    const Basis3d axes_s = Quaternion_ToBasis(body_s->orientation);
    const Basis3d axes_t = Quaternion_ToBasis(body_t->orientation);
    const float reach_t = BodyReach(body_t);
    const float s = samples->cell_size;
    const float radius = s * 0.5f;
    const float chunk_reach = s * (float)MATTER_CHUNK_EDGE * 0.8661f; // Half the diagonal of 16 cells, a hair over
    const int chunk_count = MatterGrid_ChunkCount(samples);
    for (int c = 0; c < chunk_count; c++)
    {
        if (samples->chunks[c].count == 0)
        {
            continue;
        }
        // The whole chunk first, then each of its boxes, against the target's reach.
        const MatterCellBox whole = {.lo = {0, 0, 0}, .hi = {MATTER_CHUNK_MASK, MATTER_CHUNK_MASK, MATTER_CHUNK_MASK}};
        const Body3dPiecePose chunk_pose = CellBoxPose(body_s, axes_s, samples, c, &whole);
        const Vector3d chunk_gap = VectorDiff_3d(chunk_pose.position, body_t->position);
        if (VectorDot_3d(chunk_gap, chunk_gap) >= (chunk_reach + reach_t) * (chunk_reach + reach_t) ||
            !ReachesCellsBox(body_t, axes_t, cells, chunk_pose.position, chunk_reach))
        {
            continue;
        }
        int count = 0;
        const MatterCellBox *boxes = MatterGrid_ChunkBoxes(samples, c, &count);
        int first[3];
        MatterGrid_ChunkFirstCell(samples, c, first);
        for (int i = 0; i < count; i++)
        {
            const MatterCellBox *box = &boxes[i];
            const Body3dPiecePose pose = CellBoxPose(body_s, axes_s, samples, c, box);
            const float box_reach = VectorMagnitude_3d(pose.half_extents) + radius;
            const Vector3d gap = VectorDiff_3d(pose.position, body_t->position);
            if (VectorDot_3d(gap, gap) >= (box_reach + reach_t) * (box_reach + reach_t) ||
                !ReachesCellsBox(body_t, axes_t, cells, pose.position, box_reach))
            {
                continue;
            }
            // The box's cells on each open face (a cell on two open faces is taken by the first of them only).
            for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
            {
                if (box->closed & (1u << d))
                {
                    continue;
                }
                const int axis = d / 2;
                const int u = (axis + 1) % 3, v = (axis + 2) % 3;
                int cell[3];
                cell[axis] = (d % 2 == 0) ? box->hi[axis] : box->lo[axis];
                for (cell[v] = box->lo[v]; cell[v] <= box->hi[v]; cell[v]++)
                {
                    for (cell[u] = box->lo[u]; cell[u] <= box->hi[u]; cell[u]++)
                    {
                        bool earlier = false;
                        for (int e = 0; e < d && !earlier; e++)
                        {
                            const int ea = e / 2;
                            earlier = !(box->closed & (1u << e)) && ea != axis &&
                                      cell[ea] == ((e % 2 == 0) ? box->hi[ea] : box->lo[ea]);
                        }
                        if (earlier)
                        {
                            continue;
                        }
                        // The sample: the cell's centre in the world.
                        const int x = first[0] + cell[0], y = first[1] + cell[1], z = first[2] + cell[2];
                        const Vector3d local = {samples->origin.x + (s * ((float)x + 0.5f)),
                                                samples->origin.y + (s * ((float)y + 0.5f)),
                                                samples->origin.z + (s * ((float)z + 0.5f))};
                        const Vector3d centre = VectorSum_3d(body_s->position, Basis3d_MultiplyVector(axes_s, local));
                        if (!ReachesCellsBox(body_t, axes_t, cells, centre, radius))
                        {
                            continue; // Clear of the target's cells altogether: it cannot touch one
                        }
                        Vector3d normal; // The target's outward normal: from the target toward the sampler
                        const float depth = SampleAgainstCells(body_t, axes_t, cells, centre, radius, &normal);
                        if (depth <= 0.0f)
                        {
                            continue;
                        }
                        // Halfway between the ball's deepest point and the target's surface.
                        const Vector3d point = VectorDiff_3d(centre, VectorScale_3d(normal, radius - (depth * 0.5f)));
                        const uint64_t key = pair | CellPairBits((uint32_t)MatterGrid_Index(samples, x, y, z), 0x5A3u);
                        // The pair's normal runs from B toward A: the target's outward normal when the sampler is A.
                        const Vector3d pair_normal = (sampler == a) ? normal : VectorScale_3d(normal, -1.0f);
                        EmitContact(w, a, (sampler == a) ? target : sampler, pair_normal, point, depth, key);
                    }
                }
            }
        }
    }
}

// CONTACT LIMIT. A matter body touches by its cell boxes, so a pair (or a body against the floor) can find a contact at
// every touching box corner: hundreds for a pile of ragged debris, which the solver then pays for each. As a contact
// manifold in other engines, at most MATTER_CONTACT_LIMIT of them are kept: the deepest, then each time the one farthest
// from all those kept (so the kept points spread over the whole touching area, and the overlap is still pushed out
// where it is worst). They keep their keys, so they keep their warm starts.

// Cut the contacts from `first` to the end of this step's list down to `limit` (see CONTACT LIMIT).
void ReduceContacts(World3d *w, int first, int limit)
{
    const int n = w->contacts.count - first;
    if (n <= limit)
    {
        return;
    }
    Contact3d *found = &CONTACTS(w)[first];
    int chosen[MATTER_CONTACT_LIMIT];
    int kept = 0;
    // The deepest first.
    int deepest = 0;
    for (int i = 1; i < n; i++)
    {
        deepest = (found[i].depth0 > found[deepest].depth0) ? i : deepest;
    }
    chosen[kept++] = deepest;
    // Then, each time, the contact whose nearest kept one is farthest away (farthest-point sampling).
    while (kept < limit)
    {
        int pick = -1;
        float pick_distance = 0.0f;
        for (int i = 0; i < n; i++)
        {
            float nearest = INFINITY;
            for (int c = 0; c < kept; c++)
            {
                const Vector3d gap = VectorDiff_3d(found[i].point, found[chosen[c]].point);
                nearest = fminf(nearest, VectorDot_3d(gap, gap));
            }
            if (nearest > pick_distance)
            {
                pick_distance = nearest;
                pick = i;
            }
        }
        if (pick < 0)
        {
            break; // Every other contact sits on a kept one: nothing more to spread
        }
        chosen[kept++] = pick;
    }
    Contact3d keep[MATTER_CONTACT_LIMIT];
    for (int c = 0; c < kept; c++)
    {
        keep[c] = found[chosen[c]];
    }
    for (int c = 0; c < kept; c++)
    {
        found[c] = keep[c];
    }
    w->contacts.count = first + kept;
}
// Matter body `matter` (its cells `grid`) against each real piece of body `other` near it (the derived hull of `other`,
// when `other_has_cells`, is not one).
static void CollideCellsWithPieces(World3d *w, int matter, int other, MatterGrid *grid, bool other_has_cells, uint64_t pair)
{
    const Body3d *body_m = &BODIES(w)[matter];
    const Body3d *body_o = &BODIES(w)[other];
    const float matter_reach = BodyReach(body_m);
    for (int p = 0; p < body_o->piece_count; p++)
    {
        if (IsDerivedHull(body_o, p, other_has_cells))
        {
            continue;
        }
        const Body3dPiecePose pose = Body3d_PiecePose(body_o, p);
        const float reach = Body3d_PieceRadius(&body_o->pieces[p]);
        const Vector3d gap = VectorDiff_3d(pose.position, body_m->position);
        if (VectorDot_3d(gap, gap) < (reach + matter_reach) * (reach + matter_reach))
        {
            CollidePieceWithCells(w, other, &pose, reach, (uint32_t)p, matter, grid, pair);
        }
    }
}
// Bodies a and b (a < b), at least one a matter body (`cells_a`, `cells_b`: their cells, or NULL), against each other, by
// what each collides by: two matter bodies, the one with fewer cells samples its surface cells against the other's grid
// (CollideSampledCells); each matter body's cells against the other body's real pieces. The real pieces of both
// against each other are CollidePair's.
static void CollideMatterPair(World3d *w, int a, int b, MatterGrid *cells_a, MatterGrid *cells_b)
{
    const uint64_t pair = ContactKey3d(KEY_KIND_PAIR, a, b, 0);
    if (cells_a && cells_b)
    {
        if (cells_a->solid_count <= cells_b->solid_count)
        {
            CollideSampledCells(w, a, a, cells_a, b, cells_b, pair);
        }
        else
        {
            CollideSampledCells(w, a, b, cells_b, a, cells_a, pair);
        }
    }
    if (cells_a)
    {
        CollideCellsWithPieces(w, a, b, cells_a, cells_b != NULL, pair);
    }
    if (cells_b)
    {
        CollideCellsWithPieces(w, b, a, cells_b, cells_a != NULL, pair);
    }
}

// Matter body `index` (cells `grid`) against the plane dot(n, p) = d, as CollidePlane does for pieces: each corner of a
// collision box below the plane is a contact. Only chunks and boxes that reach the plane are looked at. The box and the
// corner are named in the key's feature (27 bits for the box, 3 for the corner).
static void CollidePlaneCells(World3d *w, int index, MatterGrid *grid, Vector3d n, float d, int key_kind, int key_other)
{
    const Body3d *body = &BODIES(w)[index];
    if (VectorDot_3d(n, body->position) - d > BodyReach(body))
    {
        return;
    }
    const Basis3d axes = Quaternion_ToBasis(body->orientation);
    const uint64_t base = ContactKey3d(key_kind, index, key_other, 0);
    const float chunk_reach = grid->cell_size * (float)MATTER_CHUNK_EDGE * 0.8661f; // Half a chunk's diagonal, a hair over
    const int chunk_count = MatterGrid_ChunkCount(grid);
    for (int c = 0; c < chunk_count; c++)
    {
        if (grid->chunks[c].count == 0)
        {
            continue;
        }
        const MatterCellBox whole = {.lo = {0, 0, 0}, .hi = {MATTER_CHUNK_MASK, MATTER_CHUNK_MASK, MATTER_CHUNK_MASK}};
        const Body3dPiecePose chunk_pose = CellBoxPose(body, axes, grid, c, &whole);
        if (VectorDot_3d(n, chunk_pose.position) - d > chunk_reach)
        {
            continue;
        }
        int count = 0;
        const MatterCellBox *boxes = MatterGrid_ChunkBoxes(grid, c, &count);
        for (int i = 0; i < count; i++)
        {
            const Body3dPiecePose pose = CellBoxPose(body, axes, grid, c, &boxes[i]);
            if (VectorDot_3d(n, pose.position) - d > VectorMagnitude_3d(pose.half_extents))
            {
                continue;
            }
            const uint64_t key = base | ((uint64_t)(CellBoxId(c, i) & 0x7FFFFFFu) << 3);
            Vector3d corners[2 * BODY3D_MAX_HULL_POINTS];
            const int corner_count = Body3d_PoseCorners(&pose, corners);
            for (int k = 0; k < corner_count; k++)
            {
                const float height = VectorDot_3d(n, corners[k]) - d;
                if (height < 0.0f)
                {
                    EmitContact(w, index, -1, n, corners[k], -height, key | (uint64_t)k);
                }
            }
        }
    }
}

// Body `index` against the plane dot(n, p) = d: by its pieces, or when it is a matter body (`cells`) by its cells and, in
// the second pass (`rigid_only`), by the real pieces it has besides.
static void CollidePlaneOf(World3d *w, int index, MatterGrid *cells, Vector3d n, float d, int key_kind, int key_other,
                           bool rigid_only)
{
    if (!cells)
    {
        CollidePlane(w, index, n, d, key_kind, key_other, false);
    }
    else if (rigid_only)
    {
        CollidePlane(w, index, n, d, key_kind, key_other, true);
    }
    else
    {
        CollidePlaneCells(w, index, cells, n, d, key_kind, key_other);
    }
}

// The grid cells (columns col_min .. col_max, rows row_min .. row_max, clipped to the grid) under `body`'s bounding
// sphere: the footprint walls CollideStatic tests and StaticWorldKey hashes. Footprint walls have no top, so the range
// does not depend on the body's height.
static void FootprintRange(const StaticWorld *world, const Body3d *body, int *col_min, int *col_max, int *row_min,
                           int *row_max)
{
    const Space2d *space = world->space;
    const float reach = BodyReach(body);
    *col_min = ClampInt((int)floorf(body->position.x - reach - world->origin_x), 0, space->columns - 1);
    *col_max = ClampInt((int)floorf(body->position.x + reach - world->origin_x), 0, space->columns - 1);
    *row_min = ClampInt((int)floorf(body->position.y - reach - world->origin_y), 0, space->rows - 1);
    *row_max = ClampInt((int)floorf(body->position.y + reach - world->origin_y), 0, space->rows - 1);
}
// A hash (FNV-1a) of everything about the static world that body `body`'s static contacts depend on besides its own
// pose and shape: the grid's corner and size (the walls), which cells of the FootprintRange under it are footprint walls,
// and the volume's cells (its revision and size). While it is unchanged, a resting body's contacts with the static world
// are the same as last step's (see DetectStatic).
uint64_t StaticWorldKey(const StaticWorld *world, const Body3d *body)
{
    uint64_t h = Hash_Fnv1a64(HASH_FNV1A64_SEED, &world->origin_x, sizeof(world->origin_x));
    h = Hash_Fnv1a64(h, &world->origin_y, sizeof(world->origin_y));
    h = Hash_Fnv1a64(h, &world->space->columns, sizeof(world->space->columns));
    h = Hash_Fnv1a64(h, &world->space->rows, sizeof(world->space->rows));
    if (world->volume)
    {
        const unsigned int volume_key[2] = {world->volume->revision, (unsigned int)world->volume->dim_z};
        h = Hash_Fnv1a64(h, volume_key, sizeof volume_key);
    }
    int col_min, col_max, row_min, row_max;
    FootprintRange(world, body, &col_min, &col_max, &row_min, &row_max);
    for (int row = row_min; row <= row_max; row++)
    {
        for (int col = col_min; col <= col_max; col++)
        {
            const unsigned char wall = World3d_IsFootprintWall(world->space, col, row) ? 2u : 1u;
            h = Hash_Fnv1a64(h, &wall, sizeof(wall));
        }
    }
    return h;
}
// One pass of body `index` against the static world: the floor, the four border walls, the footprint walls of absent
// cells its bounds overlap, and the volume's cells. A matter body meets the floor and walls by its cells, and the
// footprint walls and the volume by its pieces (its derived hull, and any real pieces). The `rigid_only` pass is only the
// real pieces of a matter body against the floor and walls.
static void CollideStaticPass(World3d *w, const StaticWorld *world, int index, bool rigid_only)
{
    const Body3d *body = &BODIES(w)[index];
    const Space2d *space = world->space;
    const float x0 = world->origin_x;
    const float y0 = world->origin_y;
    const float x1 = x0 + (float)space->columns;
    const float y1 = y0 + (float)space->rows;
    MatterGrid *cells = CellsOf(body);

    CollidePlaneOf(w, index, cells, (Vector3d){0.0f, 0.0f, 1.0f}, 0.0f, KEY_KIND_FLOOR, 0, rigid_only);
    // The walls and the volume are the world's container, a WALL with the default mask, as in 2D (world2d_contacts.c): a
    // body meets them only when its mask holds WALL and its roles are in the container's mask. The floor is the ground,
    // which every body stands on.
    if (!(body->flags.collision_role_mask & ENTITY_ROLE_WALL) || !(ENTITY_DEFAULT_COLLISION_ROLE_MASK & body->flags.roles))
    {
        return;
    }
    CollidePlaneOf(w, index, cells, (Vector3d){1.0f, 0.0f, 0.0f}, x0, KEY_KIND_WALL, 0, rigid_only);
    CollidePlaneOf(w, index, cells, (Vector3d){-1.0f, 0.0f, 0.0f}, -x1, KEY_KIND_WALL, 1, rigid_only);
    CollidePlaneOf(w, index, cells, (Vector3d){0.0f, 1.0f, 0.0f}, y0, KEY_KIND_WALL, 2, rigid_only);
    CollidePlaneOf(w, index, cells, (Vector3d){0.0f, -1.0f, 0.0f}, -y1, KEY_KIND_WALL, 3, rigid_only);
    if (rigid_only)
    {
        return;
    }

    // Footprint walls: the absent cells under the body's bounding sphere.
    int col_min, col_max, row_min, row_max;
    FootprintRange(world, body, &col_min, &col_max, &row_min, &row_max);
    for (int row = row_min; row <= row_max; row++)
    {
        for (int col = col_min; col <= col_max; col++)
        {
            if (World3d_IsFootprintWall(space, col, row))
            {
                CollideFootprintWall(w, world, index, col, row);
            }
        }
    }

    // The volume: each piece against the collision boxes of the cells under it (the world's own frame: no turn, at the
    // world-local origin, the grid's corner in its origin).
    if (!world->volume || world->volume->solid_count == 0)
    {
        return;
    }
    const Basis3d identity = {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}};
    for (int p = 0; p < body->piece_count; p++)
    {
        const Body3dPiecePose pose = Body3d_PiecePose(body, p);
        CollidePieceWithGrid(w, index, &pose, Body3d_PieceRadius(&body->pieces[p]), (uint32_t)p, world->volume,
                             ZERO_VECTOR_3D, IDENTITY_QUATERNION, identity, -1, 0, space);
    }
}
// Body `index` against the static world (CollideStaticPass). A matter body's contacts with it are cut to the contact limit
// (a matter body on the floor touches by every box), then the real pieces it has besides meet the floor and walls, uncut.
void CollideStatic(World3d *w, const StaticWorld *world, int index)
{
    const int first = w->contacts.count;
    CollideStaticPass(w, world, index, false);
    if (CellsOf(&BODIES(w)[index]))
    {
        ReduceContacts(w, first, MATTER_CONTACT_LIMIT);
        CollideStaticPass(w, world, index, true);
    }
}
// The point of segment a-b nearest to `p`.
static Vector3d NearestOnSegment(Vector3d p, Vector3d a, Vector3d b)
{
    Vector3d ab = VectorDiff_3d(b, a);
    float length_sq = VectorDot_3d(ab, ab);
    float t = (length_sq > 1e-12f) ? ClampFloat(VectorDot_3d(VectorDiff_3d(p, a), ab) / length_sq, 0.0f, 1.0f) : 0.0f;
    return VectorSum_3d(a, VectorScale_3d(ab, t));
}

// A sphere piece `s` against a placed convex piece `x`: the normal from x toward the sphere, the contact point (on x's
// surface) and the depth. With the centre inside x (behind every face), it leaves by the face it is nearest to;
// otherwise the nearest point of x is the centre's drop onto a face it lies in front of and within, or else the nearest
// point of an edge (which covers the corners). False when they do not touch.
static bool SphereConvexContact(const Body3dPiecePose *s, const Body3dPiecePose *x, Vector3d *out_normal,
                                Vector3d *out_point, float *out_depth)
{
    Polyhedron solid;
    PolyhedronOfPose(x, &solid);
    const Vector3d c = s->position;
    const float radius = s->half_extents.x;
    int nearest_face = 0;
    float nearest_height = -INFINITY;
    for (int f = 0; f < solid.face_count; f++)
    {
        float height = VectorDot_3d(solid.face_normal[f], c) - solid.face_offset[f];
        if (height > radius)
        {
            return false; // Beyond a face by more than the radius: apart
        }
        if (height > nearest_height)
        {
            nearest_height = height;
            nearest_face = f;
        }
    }
    if (nearest_height <= 0.0f)
    {
        // Inside: out through the nearest face.
        *out_normal = solid.face_normal[nearest_face];
        *out_point = VectorDiff_3d(c, VectorScale_3d(*out_normal, nearest_height));
        *out_depth = radius - nearest_height;
        return true;
    }
    // Outside: the nearest point of the surface.
    Vector3d best = ZERO_VECTOR_3D;
    float best_sq = INFINITY;
    for (int f = 0; f < solid.face_count; f++)
    {
        const Vector3d n = solid.face_normal[f];
        const float height = VectorDot_3d(n, c) - solid.face_offset[f];
        if (height <= 0.0f)
        {
            continue;
        }
        // The drop onto the face's plane counts when it is inside the face (left of every edge of the loop).
        const Vector3d drop = VectorDiff_3d(c, VectorScale_3d(n, height));
        int ids[POLY_MAX_FACE_VERTS];
        const int count = FaceVertices(&solid, f, ids);
        bool inside = true;
        for (int k = 0; k < count && inside; k++)
        {
            const Vector3d a = solid.vertex[ids[k]];
            const Vector3d b = solid.vertex[ids[(k + 1) % count]];
            inside = VectorDot_3d(VectorCross_3d(VectorDiff_3d(b, a), VectorDiff_3d(drop, a)), n) >= 0.0f;
        }
        if (inside && height * height < best_sq)
        {
            best_sq = height * height;
            best = drop;
        }
    }
    for (int e = 0; e < solid.edge_count; e++)
    {
        const Vector3d q = NearestOnSegment(c, solid.vertex[solid.edge_v0[e]], solid.vertex[solid.edge_v1[e]]);
        const Vector3d gap = VectorDiff_3d(c, q);
        const float gap_sq = VectorDot_3d(gap, gap);
        if (gap_sq < best_sq)
        {
            best_sq = gap_sq;
            best = q;
        }
    }
    const float distance = sqrtf(best_sq);
    if (!(distance < radius) || !(distance > 1e-6f))
    {
        return false;
    }
    *out_normal = VectorScale_3d(VectorDiff_3d(c, best), 1.0f / distance);
    *out_point = best;
    *out_depth = radius - distance;
    return true;
}

// Mark the faces of `p` whose bits are set in `closed` closed (SEAMS: a static piece's faces against its neighbours).
static void CloseFaces(Polyhedron *p, uint64_t closed)
{
    for (int f = 0; f < p->face_count && f < 64; f++)
    {
        if (closed & (1ull << f))
        {
            p->face_open[f] = false;
        }
    }
}

// A sphere's contact with a solid that has closed faces (SEAMS), whose nearest point lies on one: the normal (from the
// solid toward the sphere) loses its part out through each closed face it lies on, so a ball rolling over the join of
// two static tiles is pushed up off the shared surface, not sideways off the tile's edge. The depth is measured again
// along the new normal. False when nothing of the contact is left.
static bool KeepSphereOffClosedFaces(const Polyhedron *solid, uint64_t closed, Vector3d centre, float radius,
                                     Vector3d point, Vector3d *normal, float *depth)
{
    Vector3d n = *normal;
    for (int f = 0; f < solid->face_count && f < 64; f++)
    {
        const float along = VectorDot_3d(n, solid->face_normal[f]);
        if ((closed & (1ull << f)) && along > 0.0f &&
            fabsf(VectorDot_3d(solid->face_normal[f], point) - solid->face_offset[f]) <= 1e-4f)
        {
            n = VectorReject_3d(n, solid->face_normal[f]);
        }
    }
    const float length = VectorMagnitude_3d(n);
    if (length < 1e-6f)
    {
        return false;
    }
    n = VectorScale_3d(n, 1.0f / length);
    const float d = radius - VectorDot_3d(VectorDiff_3d(centre, point), n);
    if (d <= 0.0f)
    {
        return false;
    }
    *normal = n;
    *depth = d;
    return true;
}

// Piece `pa` (placed) of body a against piece `pb` of body b, with `pair` the key of the two bodies and pieces.
// `closed_a` / `closed_b` are each piece's closed faces (SEAMS; 0 for a piece with none).
static void CollidePieces(World3d *w, int a, int b, const Body3dPiecePose *pa, const Body3dPiecePose *pb, uint64_t pair,
                          uint64_t closed_a, uint64_t closed_b)
{
    if (pa->shape == BODY3D_SHAPE_SPHERE && pb->shape == BODY3D_SHAPE_SPHERE)
    {
        Vector3d between = VectorDiff_3d(pa->position, pb->position);
        float distance = VectorMagnitude_3d(between);
        float radii = pa->half_extents.x + pb->half_extents.x;
        if (distance < radii && distance > 1e-6f)
        {
            Vector3d normal = VectorScale_3d(between, 1.0f / distance); // From B toward A
            Vector3d point = VectorSum_3d(pb->position, VectorScale_3d(normal, pb->half_extents.x));
            EmitContact(w, a, b, normal, point, radii - distance, pair | FEATURE_SPHERE);
        }
        return;
    }
    if (pa->shape == BODY3D_SHAPE_SPHERE || pb->shape == BODY3D_SHAPE_SPHERE)
    {
        // Sphere against a box or hull; the normal is found from the solid toward the sphere, so it is flipped when A
        // is the solid.
        bool a_is_sphere = pa->shape == BODY3D_SHAPE_SPHERE;
        const Body3dPiecePose *sphere = a_is_sphere ? pa : pb;
        const Body3dPiecePose *solid = a_is_sphere ? pb : pa;
        Vector3d normal, point;
        float depth;
        bool touching = (solid->shape == BODY3D_SHAPE_CONVEX)
                            ? SphereConvexContact(sphere, solid, &normal, &point, &depth)
                            : SphereSolidContact(sphere, solid, &normal, &point, &depth);
        const uint64_t solid_closed = a_is_sphere ? closed_b : closed_a;
        if (touching && solid_closed != 0)
        {
            Polyhedron solid_faces;
            PolyhedronOfPose(solid, &solid_faces);
            touching = KeepSphereOffClosedFaces(&solid_faces, solid_closed, sphere->position, sphere->half_extents.x,
                                                point, &normal, &depth);
        }
        if (touching)
        {
            EmitContact(w, a, b, a_is_sphere ? normal : VectorScale_3d(normal, -1.0f), point, depth, pair | FEATURE_SPHERE);
        }
        return;
    }

    // Two solids, every face and edge allowed but a static piece's closed faces.
    Polyhedron solid_a, solid_b;
    PolyhedronOfPose(pa, &solid_a);
    PolyhedronOfPose(pb, &solid_b);
    CloseFaces(&solid_a, closed_a);
    CloseFaces(&solid_b, closed_b);
    CollidePolyhedra(w, a, b, &solid_a, &solid_b, true, pair);
}

// Bodies a and b (a < b) against each other, when their bounding spheres meet.
void CollidePair(World3d *w, int a, int b)
{
    const Body3d *body_a = &BODIES(w)[a];
    const Body3d *body_b = &BODIES(w)[b];
    // The 2D rule: a pair takes part only when each one's collision mask holds the other's roles. A sensor is still
    // reported whatever the masks (a portal clears its mask, as in 2D, and must still see what enters it).
    if (!body_a->sensor && !body_b->sensor && !Body3d_FlagsCollide(&body_a->flags, &body_b->flags))
    {
        return;
    }
    Vector3d between = VectorDiff_3d(body_a->position, body_b->position);
    float reach = BodyReach(body_a) + BodyReach(body_b);
    if (VectorDot_3d(between, between) >= reach * reach)
    {
        return;
    }
    // A matter body collides by its cells (cut to the contact limit, whatever else the pair finds below).
    MatterGrid *cells_a = CellsOf(body_a);
    MatterGrid *cells_b = CellsOf(body_b);
    if (cells_a || cells_b)
    {
        const int first = w->contacts.count;
        CollideMatterPair(w, a, b, cells_a, cells_b);
        ReduceContacts(w, first, MATTER_CONTACT_LIMIT);
    }
    // Every real piece of A against every real piece of B whose bounding spheres meet, each pair by its own test (the
    // derived hull of a matter body is not one: it collides by its cells).
    for (int pa = 0; pa < body_a->piece_count; pa++)
    {
        if (IsDerivedHull(body_a, pa, cells_a != NULL))
        {
            continue;
        }
        const Body3dPiecePose pose_a = Body3d_PiecePose(body_a, pa);
        const float reach_a = Body3d_PieceRadius(&body_a->pieces[pa]);
        for (int pb = 0; pb < body_b->piece_count; pb++)
        {
            if (IsDerivedHull(body_b, pb, cells_b != NULL))
            {
                continue;
            }
            const Body3dPiecePose pose_b = Body3d_PiecePose(body_b, pb);
            const Vector3d gap = VectorDiff_3d(pose_a.position, pose_b.position);
            const float piece_reach = reach_a + Body3d_PieceRadius(&body_b->pieces[pb]);
            if (VectorDot_3d(gap, gap) >= piece_reach * piece_reach)
            {
                continue;
            }
            CollidePieces(w, a, b, &pose_a, &pose_b, ContactKey3d(KEY_KIND_PAIR, a, b, 0) | PieceBits(pa, pb),
                          World3dSeams_ClosedFaces(w, a, pa), World3dSeams_ClosedFaces(w, b, pb));
        }
    }
}
