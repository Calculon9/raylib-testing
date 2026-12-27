#include "physics/collider2d.h"
#include <math.h>
#include <string.h>
#include "physics/body2d.h"
//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------
#define COLLIDER2D_MIN_AREA 1e-6f // A polygon piece with less area than this is degenerate
//----------------------------------------------------------------------------------
// Small helpers
//----------------------------------------------------------------------------------
// Turn a point about the origin by an angle given as its cosine and sine.
static Vector2d TurnPoint(Vector2d point, float cos_angle, float sin_angle)
{
    return (Vector2d){(point.x * cos_angle) - (point.y * sin_angle), (point.x * sin_angle) + (point.y * cos_angle)};
}
// A box's four corners, counter-clockwise, about its centre.
static void BoxCorners(Vector2d half_extents, Vector2d out_points[4])
{
    out_points[0] = (Vector2d){-half_extents.x, -half_extents.y};
    out_points[1] = (Vector2d){half_extents.x, -half_extents.y};
    out_points[2] = (Vector2d){half_extents.x, half_extents.y};
    out_points[3] = (Vector2d){-half_extents.x, half_extents.y};
}
// A circle's COLLIDER2D_CIRCLE_SIDES corners, counter-clockwise, about its centre.
static void CircleCorners(float radius, Vector2d out_points[COLLIDER2D_CIRCLE_SIDES])
{
    for (int side = 0; side < COLLIDER2D_CIRCLE_SIDES; side++)
    {
        float angle = (2.0f * PI) * ((float)side / (float)COLLIDER2D_CIRCLE_SIDES);
        out_points[side] = (Vector2d){radius * cosf(angle), radius * sinf(angle)};
    }
}
// Whether every value is finite (not NaN or infinity).
static bool IsFiniteVector(Vector2d value)
{
    return isfinite(value.x) && isfinite(value.y);
}
// A convex polygon piece must wind counter-clockwise, have some area and stay convex.
static bool IsValidPolygon(const Vector2d *points, int count)
{
    return count >= 3 && count <= COLLIDER2D_MAX_PIECE_POINTS && Polygon_IsConvex(points, count) &&
           Polygon_SignedArea(points, count) > COLLIDER2D_MIN_AREA;
}
// The largest absolute x and y of a point set (a polygon piece's reach).
static Vector2d PointReach(const Vector2d *points, int count)
{
    Vector2d reach = {0.0f, 0.0f};
    for (int i = 0; i < count; i++)
    {
        reach.x = fmaxf(reach.x, fabsf(points[i].x));
        reach.y = fmaxf(reach.y, fabsf(points[i].y));
    }
    return reach;
}
// Reach of any piece in its own axes (a polygon's from its points, a box or circle's from half_extents).
static Vector2d PieceReach(const Collider2d *collider, const Piece2d *piece)
{
    if (piece->shape == PIECE2D_POLYGON && piece->first >= 0 && piece->count >= 0 &&
        piece->first + piece->count <= collider->point_count)
    {
        return PointReach(&collider->points[piece->first], piece->count);
    }
    return piece->half_extents;
}
//----------------------------------------------------------------------------------
// Piece polygons and world placement
//----------------------------------------------------------------------------------
// Piece `index`'s corners in the entity's own unturned axes: its own shape, turned by its angle, moved by its offset.
int Collider2d_PiecePolygon(const Collider2d *collider, int index, Vector2d *out_points, int capacity)
{
    if (!collider || !out_points || index < 0 || index >= collider->piece_count)
    {
        return 0;
    }
    const Piece2d *piece = &collider->pieces[index];
    int count = 0;
    switch (piece->shape)
    {
    case PIECE2D_BOX:
        count = 4;
        if (capacity >= count)
        {
            BoxCorners(piece->half_extents, out_points);
        }
        break;
    case PIECE2D_CIRCLE:
        count = COLLIDER2D_CIRCLE_SIDES;
        if (capacity >= count)
        {
            CircleCorners(piece->half_extents.x, out_points);
        }
        break;
    case PIECE2D_POLYGON:
        count = piece->count;
        if (count >= 0 && capacity >= count && piece->first >= 0 && piece->first + count <= collider->point_count)
        {
            memcpy(out_points, &collider->points[piece->first], (size_t)count * sizeof(Vector2d));
        }
        else
        {
            count = capacity + 1; // Forces the "does not fit" result below
        }
        break;
    default:
        return 0;
    }
    if (count > capacity)
    {
        return 0;
    }
    // Apply the piece's own turn, then move it to its offset.
    float cos_angle = cosf(piece->angle);
    float sin_angle = sinf(piece->angle);
    for (int i = 0; i < count; i++)
    {
        out_points[i] = VectorSum_2d(TurnPoint(out_points[i], cos_angle, sin_angle), piece->offset);
    }
    return count;
}
// The same corners in the entity's frame: the entity's local axes applied (as Body2d_TransformVertices does for
// the outline), from its anchor.
int Collider2d_WorldPiece(const Body2d *entity, int index, Vector2d *out_points, int capacity)
{
    if (!entity)
    {
        return 0;
    }
    int count = Collider2d_PiecePolygon(&entity->collider, index, out_points, capacity);
    for (int i = 0; i < count; i++)
    {
        Vector2d along_x = VectorScale_2d(entity->local_axis_x, out_points[i].x);
        Vector2d along_y = VectorScale_2d(entity->local_axis_y, out_points[i].y);
        out_points[i] = VectorSum_2d(entity->anchor_position, VectorSum_2d(along_x, along_y));
    }
    return count;
}
// All pieces' world corners one after another (the support of the whole body, e.g. for a container wall).
int Collider2d_WorldPoints(const Body2d *entity, Vector2d *out_points, int capacity)
{
    if (!entity || !out_points)
    {
        return 0;
    }
    int total = 0;
    for (int index = 0; index < entity->collider.piece_count; index++)
    {
        int written = Collider2d_WorldPiece(entity, index, &out_points[total], capacity - total);
        if (written == 0)
        {
            break; // No room left for the next piece
        }
        total += written;
    }
    return total;
}
//----------------------------------------------------------------------------------
// Cached properties
//----------------------------------------------------------------------------------
// Recompute the cached bounds, inertia per unit mass and every polygon piece's reach.
void Collider2d_Rebuild(Collider2d *collider)
{
    if (!collider)
    {
        return;
    }
    collider->bounds_min = ZERO_VECTOR_2D;
    collider->bounds_max = ZERO_VECTOR_2D;
    collider->unit_inertia = 0.0f;
    if (collider->piece_count <= 0)
    {
        return;
    }
    // The moment of inertia about the anchor is summed straight from each piece's corners (relative to the anchor), with
    // the signed shoelace formula, so no parallel-axis step is needed even when the piece does not hold the anchor.
    // For one polygon, per unit area: I = sum(cross(p1, p2) * (p1.p1 + p1.p2 + p2.p2)) / 12. Dividing by the total area
    // gives the moment per unit mass (mass is shared out by area). For a convex outline holding the anchor this equals
    // the old fan formula Body2d_MomentOfInertia.
    double moment_sum = 0.0;
    double area_sum = 0.0;
    bool first_point = true;
    for (int index = 0; index < collider->piece_count; index++)
    {
        Piece2d *piece = &collider->pieces[index];
        if (piece->shape == PIECE2D_POLYGON)
        {
            piece->half_extents = PieceReach(collider, piece);
        }
        Vector2d corners[COLLIDER2D_MAX_PIECE_POINTS];
        int count = Collider2d_PiecePolygon(collider, index, corners, COLLIDER2D_MAX_PIECE_POINTS);
        double piece_moment = 0.0;
        double piece_area = 0.0;
        for (int i = 0; i < count; i++)
        {
            Vector2d p1 = corners[i];
            Vector2d p2 = corners[(i + 1) % count];
            if (first_point)
            {
                collider->bounds_min = p1;
                collider->bounds_max = p1;
                first_point = false;
            }
            collider->bounds_min.x = fminf(collider->bounds_min.x, p1.x);
            collider->bounds_min.y = fminf(collider->bounds_min.y, p1.y);
            collider->bounds_max.x = fmaxf(collider->bounds_max.x, p1.x);
            collider->bounds_max.y = fmaxf(collider->bounds_max.y, p1.y);
            double cross = ((double)p1.x * p2.y) - ((double)p2.x * p1.y);
            piece_area += cross * 0.5;
            piece_moment += cross * (VectorDot_2d(p1, p1) + VectorDot_2d(p1, p2) + VectorDot_2d(p2, p2)) / 12.0;
        }
        // A clockwise piece (not made by this module) still adds positive area and moment.
        double winding = piece_area < 0.0 ? -1.0 : 1.0;
        area_sum += piece_area * winding;
        moment_sum += piece_moment * winding;
    }
    collider->unit_inertia = area_sum > 1e-12 ? (float)(moment_sum / area_sum) : 0.0f;
}
//----------------------------------------------------------------------------------
// Fitting to the outline
//----------------------------------------------------------------------------------
// Append a convex polygon piece: wound counter-clockwise, re-centred on its area centroid (which becomes the piece's
// offset). Returns false when the piece or point limits are full.
static bool AppendPolygonPiece(Collider2d *collider, const Vector2d *points, int count)
{
    if (collider->piece_count >= COLLIDER2D_MAX_PIECES || count < 3 || count > COLLIDER2D_MAX_PIECE_POINTS ||
        collider->point_count + count > COLLIDER2D_MAX_POINTS)
    {
        return false;
    }
    bool clockwise = Polygon_SignedArea(points, count) < 0.0f;
    Vector2d centroid = Polygon_AreaCentroid(points, count);
    Piece2d *piece = &collider->pieces[collider->piece_count++];
    *piece = (Piece2d){.shape = PIECE2D_POLYGON, .offset = centroid, .first = collider->point_count, .count = count};
    for (int i = 0; i < count; i++)
    {
        // A clockwise polygon is copied backwards to wind counter-clockwise.
        Vector2d source = points[clockwise ? count - 1 - i : i];
        collider->points[collider->point_count++] = VectorDiff_2d(source, centroid);
    }
    return true;
}
// Append the pieces of a decomposition: piece k's corners are the outline points named by the next piece_sizes[k]
// entries of `indices` (POLYGON_CENTRE_INDEX names the outline's origin, the centre-wedge fit's hub). Returns false
// when the piece or point limits are full.
static bool AppendDecomposedPieces(Collider2d *collider, const Vector2d *outline, int piece_count, const int *piece_sizes,
                                   const int *indices)
{
    int read_index = 0;
    for (int piece = 0; piece < piece_count; piece++)
    {
        Vector2d corners[COLLIDER2D_MAX_PIECE_POINTS];
        for (int corner = 0; corner < piece_sizes[piece]; corner++)
        {
            const int index = indices[read_index++];
            corners[corner] = index == POLYGON_CENTRE_INDEX ? ZERO_VECTOR_2D : outline[index];
        }
        if (!AppendPolygonPiece(collider, corners, piece_sizes[piece]))
        {
            return false;
        }
    }
    return true;
}
// A concave (or too complex) outline's fit: convex pieces by decomposition, else the convex hull. In order:
//   - The exact decomposition (Polygon_ConvexDecompose: the better of Hertel-Mehlhorn and the chain cut, which gives a
//     toothed or bladed outline one hub piece plus one piece per tooth or blade). The pieces cover the outline and
//     nothing else, so a gear's tooth gaps stay open for a mating tooth. Used whenever it fits the piece cap.
//   - Centre wedges: for an outline star-shaped from its origin (the anchor), one wedge per edge merged into runs.
//     Fewer pieces (no hub piece, the hub shared out between the teeth or blades) at the price of overfill
//     (POLYGON_WEDGE_OVERFILL, more for a sliver), which can partly fill a tooth gap, so only when the exact fit
//     needs more pieces than the cap.
// Returns false only for an outline with no area.
static bool FitConvexPieces(Collider2d *collider, const Vector2d *outline, int outline_count)
{
    if (fabsf(Polygon_SignedArea(outline, outline_count)) <= COLLIDER2D_MIN_AREA)
    {
        return false;
    }
    if (Polygon_IsConvex(outline, outline_count))
    {
        return AppendPolygonPiece(collider, outline, outline_count);
    }
    int exact_sizes[COLLIDER2D_MAX_PIECES];
    int exact_indices[COLLIDER2D_MAX_POINTS];
    int exact_count = Polygon_ConvexDecompose(outline, outline_count, COLLIDER2D_MAX_PIECES, exact_sizes, exact_indices);
    int wedge_sizes[COLLIDER2D_MAX_PIECES];
    int wedge_indices[COLLIDER2D_MAX_POINTS];
    // 0 means "no fit within the cap", so the wedge fit is only tried (and used) when the exact one does not fit.
    int wedge_count = exact_count > 0 ? 0
                                      : Polygon_ConvexDecomposeFromCentre(outline, outline_count, ZERO_VECTOR_2D,
                                                                          COLLIDER2D_MAX_PIECES, wedge_sizes,
                                                                          wedge_indices);
    const bool use_wedges = wedge_count > 0;
    const int pieces = use_wedges ? wedge_count : exact_count;
    if (pieces > 0 && AppendDecomposedPieces(collider, outline, pieces, use_wedges ? wedge_sizes : exact_sizes,
                                             use_wedges ? wedge_indices : exact_indices))
    {
        return true;
    }
    // Too many pieces (or points): the convex hull is one piece and covers the whole outline.
    collider->piece_count = 0;
    collider->point_count = 0;
    Vector2d hull[COLLIDER2D_MAX_PIECE_POINTS];
    int hull_count = ConvexHull_2d(outline, outline_count, hull);
    return AppendPolygonPiece(collider, hull, hull_count);
}
// Replace the pieces with a fit to the outline (see the header).
void Collider2d_FitToOutline(Collider2d *collider, const Vector2d *outline, int outline_count)
{
    if (!collider)
    {
        return;
    }
    *collider = (Collider2d){0}; // Not custom: follows the outline
    if (!outline || outline_count < 3 || outline_count > MAX_SHAPE_VERTICES)
    {
        return;
    }
    if (!FitConvexPieces(collider, outline, outline_count))
    {
        // No area (every corner on one line): a thin box over the outline's bounds keeps one piece.
        collider->piece_count = 0;
        collider->point_count = 0;
        Vector2d minimum = outline[0];
        Vector2d maximum = outline[0];
        for (int i = 1; i < outline_count; i++)
        {
            minimum = (Vector2d){fminf(minimum.x, outline[i].x), fminf(minimum.y, outline[i].y)};
            maximum = (Vector2d){fmaxf(maximum.x, outline[i].x), fmaxf(maximum.y, outline[i].y)};
        }
        Piece2d *piece = &collider->pieces[collider->piece_count++];
        *piece = (Piece2d){.shape = PIECE2D_BOX,
                           .half_extents = {fmaxf((maximum.x - minimum.x) * 0.5f, COLLIDER2D_MIN_SIZE),
                                            fmaxf((maximum.y - minimum.y) * 0.5f, COLLIDER2D_MIN_SIZE)},
                           .offset = {(minimum.x + maximum.x) * 0.5f, (minimum.y + maximum.y) * 0.5f}};
    }
    Collider2d_Rebuild(collider);
}
// Refit only while following the outline.
bool Collider2d_Refit(Collider2d *collider, const Vector2d *outline, int outline_count)
{
    if (!collider || collider->custom)
    {
        return false;
    }
    Collider2d_FitToOutline(collider, outline, outline_count);
    return true;
}
// Drop the user's edits and follow the outline again.
void Collider2d_FollowOutline(Collider2d *collider, const Vector2d *outline, int outline_count)
{
    Collider2d_FitToOutline(collider, outline, outline_count); // Also clears `custom`
}
//----------------------------------------------------------------------------------
// Piece editing
//----------------------------------------------------------------------------------
// Give polygon piece `index` the corners `points` (count 0 makes it a non-polygon piece) and repack the shared point
// pool without holes. `points` must not point into collider->points. Pass index -1 to only repack. Returns false (the
// collider untouched) when the pool would overflow.
static bool SetPolygonPoints(Collider2d *collider, int index, const Vector2d *points, int count)
{
    Vector2d packed[COLLIDER2D_MAX_POINTS];
    int new_first[COLLIDER2D_MAX_PIECES] = {0};
    int total = 0;
    for (int k = 0; k < collider->piece_count; k++)
    {
        const Piece2d *piece = &collider->pieces[k];
        if (k == index || piece->shape != PIECE2D_POLYGON)
        {
            continue;
        }
        new_first[k] = total;
        memcpy(&packed[total], &collider->points[piece->first], (size_t)piece->count * sizeof(Vector2d));
        total += piece->count;
    }
    if (total + count > COLLIDER2D_MAX_POINTS)
    {
        return false;
    }
    // Point every other polygon piece at its repacked slice, then append this piece's corners.
    for (int k = 0; k < collider->piece_count; k++)
    {
        Piece2d *piece = &collider->pieces[k];
        if (k != index && piece->shape == PIECE2D_POLYGON)
        {
            piece->first = new_first[k];
        }
    }
    memcpy(collider->points, packed, (size_t)total * sizeof(Vector2d));
    if (index >= 0)
    {
        collider->pieces[index].first = total;
        collider->pieces[index].count = count;
        if (count > 0)
        {
            memcpy(&collider->points[total], points, (size_t)count * sizeof(Vector2d));
        }
        total += count;
    }
    collider->point_count = total;
    return true;
}
// Re-centre a polygon piece on its area centroid (so rotating and placing it pivots about its middle) without moving
// it: the points shift by -centroid and the offset by the same amount turned into entity axes.
static void RecentrePolygonPiece(Collider2d *collider, int index)
{
    Piece2d *piece = &collider->pieces[index];
    Vector2d *points = &collider->points[piece->first];
    Vector2d centroid = Polygon_AreaCentroid(points, piece->count);
    if (fabsf(centroid.x) + fabsf(centroid.y) < 1e-7f)
    {
        return;
    }
    for (int i = 0; i < piece->count; i++)
    {
        points[i] = VectorDiff_2d(points[i], centroid);
    }
    piece->offset = VectorSum_2d(piece->offset, TurnPoint(centroid, cosf(piece->angle), sinf(piece->angle)));
}
// Make an edited copy the real collider: custom, caches rebuilt.
static bool CommitEdit(Collider2d *collider, const Collider2d *edited)
{
    *collider = *edited;
    collider->custom = true;
    Collider2d_Rebuild(collider);
    return true;
}
// Clamp a BOX or CIRCLE size up to the minimum.
static float ClampSize(float size)
{
    return fmaxf(size, COLLIDER2D_MIN_SIZE);
}
// Change a piece's shape, keeping its place and about its size.
bool Collider2d_SetShape(Collider2d *collider, int index, Piece2dShape shape)
{
    if (!collider || index < 0 || index >= collider->piece_count || shape < 0 || shape >= PIECE2D_SHAPE_COUNT)
    {
        return false;
    }
    Collider2d edited = *collider;
    Piece2d *piece = &edited.pieces[index];
    Vector2d reach = PieceReach(&edited, piece);
    if (piece->shape != shape)
    {
        if (shape == PIECE2D_POLYGON)
        {
            // A box or circle becomes the polygon of its own (unplaced) corners; the piece keeps its offset and turn.
            Vector2d corners[COLLIDER2D_CIRCLE_SIDES];
            int corner_count = COLLIDER2D_CIRCLE_SIDES;
            if (piece->shape == PIECE2D_BOX)
            {
                BoxCorners(piece->half_extents, corners);
                corner_count = 4;
            }
            else
            {
                CircleCorners(piece->half_extents.x, corners);
            }
            if (!SetPolygonPoints(&edited, index, corners, corner_count))
            {
                return false;
            }
        }
        else
        {
            // Leaving a polygon frees its pool corners (the pool is repacked without them).
            if (piece->shape == PIECE2D_POLYGON)
            {
                SetPolygonPoints(&edited, index, NULL, 0);
            }
            if (shape == PIECE2D_CIRCLE)
            {
                float radius = ClampSize(fmaxf(reach.x, reach.y));
                piece->half_extents = (Vector2d){radius, radius};
            }
            else
            {
                piece->half_extents = (Vector2d){ClampSize(reach.x), ClampSize(reach.y)};
            }
        }
        piece->shape = shape;
    }
    return CommitEdit(collider, &edited);
}
// Place a piece; size is BOX half-extents, CIRCLE radius (x), POLYGON reach (scales its corners).
bool Collider2d_Place(Collider2d *collider, int index, Vector2d offset, float angle, Vector2d size)
{
    if (!collider || index < 0 || index >= collider->piece_count || !IsFiniteVector(offset) || !isfinite(angle) ||
        !IsFiniteVector(size))
    {
        return false;
    }
    Collider2d edited = *collider;
    Piece2d *piece = &edited.pieces[index];
    switch (piece->shape)
    {
    case PIECE2D_BOX:
        piece->half_extents = (Vector2d){ClampSize(size.x), ClampSize(size.y)};
        break;
    case PIECE2D_CIRCLE:
        piece->half_extents = (Vector2d){ClampSize(size.x), ClampSize(size.x)};
        break;
    case PIECE2D_POLYGON:
    {
        // Scale the corners per axis so their reach becomes the requested size (the centroid stays at 0,0).
        Vector2d reach = PieceReach(&edited, piece);
        Vector2d factor = {reach.x > 1e-6f ? ClampSize(size.x) / reach.x : 1.0f,
                           reach.y > 1e-6f ? ClampSize(size.y) / reach.y : 1.0f};
        for (int i = 0; i < piece->count; i++)
        {
            edited.points[piece->first + i].x *= factor.x;
            edited.points[piece->first + i].y *= factor.y;
        }
        break;
    }
    default:
        return false;
    }
    piece->offset = offset;
    piece->angle = angle;
    return CommitEdit(collider, &edited);
}
// Add a piece at the end.
bool Collider2d_Add(Collider2d *collider, Piece2dShape shape, Vector2d offset, float angle, Vector2d size)
{
    if (!collider || collider->piece_count >= COLLIDER2D_MAX_PIECES || shape < 0 || shape >= PIECE2D_SHAPE_COUNT ||
        !IsFiniteVector(offset) || !isfinite(angle) || !IsFiniteVector(size))
    {
        return false;
    }
    Collider2d edited = *collider;
    int index = edited.piece_count++;
    edited.pieces[index] = (Piece2d){.shape = shape, .offset = offset, .angle = angle};
    if (shape == PIECE2D_POLYGON)
    {
        // A new polygon starts as a box of the given size.
        Vector2d corners[4];
        BoxCorners((Vector2d){ClampSize(size.x), ClampSize(size.y)}, corners);
        if (!SetPolygonPoints(&edited, index, corners, 4))
        {
            return false;
        }
    }
    else
    {
        edited.pieces[index].half_extents = shape == PIECE2D_CIRCLE ? (Vector2d){ClampSize(size.x), ClampSize(size.x)}
                                                                      : (Vector2d){ClampSize(size.x), ClampSize(size.y)};
    }
    return CommitEdit(collider, &edited);
}
// Remove a piece (the last one stays).
bool Collider2d_Remove(Collider2d *collider, int index)
{
    if (!collider || collider->piece_count <= 1 || index < 0 || index >= collider->piece_count)
    {
        return false;
    }
    Collider2d edited = *collider;
    // Free its pool corners first (while it still has its slot), then close the gap in the piece list.
    if (edited.pieces[index].shape == PIECE2D_POLYGON)
    {
        SetPolygonPoints(&edited, index, NULL, 0);
    }
    for (int k = index; k + 1 < edited.piece_count; k++)
    {
        edited.pieces[k] = edited.pieces[k + 1];
    }
    edited.piece_count--;
    edited.pieces[edited.piece_count] = (Piece2d){0};
    return CommitEdit(collider, &edited);
}
// Validate an edited polygon piece's corners (convex, counter-clockwise, finite), store them and re-centre the piece.
static bool StorePolygonEdit(Collider2d *collider, int index, const Vector2d *points, int count)
{
    if (count > COLLIDER2D_MAX_PIECE_POINTS || !IsValidPolygon(points, count))
    {
        return false;
    }
    for (int i = 0; i < count; i++)
    {
        if (!IsFiniteVector(points[i]))
        {
            return false;
        }
    }
    Collider2d edited = *collider;
    if (!SetPolygonPoints(&edited, index, points, count))
    {
        return false;
    }
    RecentrePolygonPiece(&edited, index);
    return CommitEdit(collider, &edited);
}
// Move one corner of a polygon piece.
bool Collider2d_SetPolygonPoint(Collider2d *collider, int index, int point, Vector2d position)
{
    if (!collider || index < 0 || index >= collider->piece_count ||
        collider->pieces[index].shape != PIECE2D_POLYGON || point < 0 || point >= collider->pieces[index].count)
    {
        return false;
    }
    const Piece2d *piece = &collider->pieces[index];
    Vector2d points[COLLIDER2D_MAX_PIECE_POINTS];
    memcpy(points, &collider->points[piece->first], (size_t)piece->count * sizeof(Vector2d));
    points[point] = position;
    return StorePolygonEdit(collider, index, points, piece->count);
}
// Insert a corner after another.
bool Collider2d_InsertPolygonPoint(Collider2d *collider, int index, int after_point, Vector2d position)
{
    if (!collider || index < 0 || index >= collider->piece_count ||
        collider->pieces[index].shape != PIECE2D_POLYGON || after_point < 0 ||
        after_point >= collider->pieces[index].count || collider->pieces[index].count >= COLLIDER2D_MAX_PIECE_POINTS)
    {
        return false;
    }
    const Piece2d *piece = &collider->pieces[index];
    Vector2d points[COLLIDER2D_MAX_PIECE_POINTS];
    int write_index = 0;
    for (int i = 0; i < piece->count; i++)
    {
        points[write_index++] = collider->points[piece->first + i];
        if (i == after_point)
        {
            points[write_index++] = position;
        }
    }
    return StorePolygonEdit(collider, index, points, piece->count + 1);
}
// Remove a corner (3 stay).
bool Collider2d_RemovePolygonPoint(Collider2d *collider, int index, int point)
{
    if (!collider || index < 0 || index >= collider->piece_count ||
        collider->pieces[index].shape != PIECE2D_POLYGON || point < 0 || point >= collider->pieces[index].count ||
        collider->pieces[index].count <= 3)
    {
        return false;
    }
    const Piece2d *piece = &collider->pieces[index];
    Vector2d points[COLLIDER2D_MAX_PIECE_POINTS];
    int write_index = 0;
    for (int i = 0; i < piece->count; i++)
    {
        if (i != point)
        {
            points[write_index++] = collider->points[piece->first + i];
        }
    }
    return StorePolygonEdit(collider, index, points, piece->count - 1);
}
// Replace every piece wholesale after validating them.
bool Collider2d_SetPieces(Collider2d *collider, const Piece2d *pieces, int piece_count, const Vector2d *points,
                          int point_count)
{
    if (!collider || !pieces || piece_count < 1 || piece_count > COLLIDER2D_MAX_PIECES || point_count < 0 ||
        point_count > COLLIDER2D_MAX_POINTS || (point_count > 0 && !points))
    {
        return false;
    }
    for (int i = 0; i < point_count; i++)
    {
        if (!IsFiniteVector(points[i]))
        {
            return false;
        }
    }
    for (int k = 0; k < piece_count; k++)
    {
        const Piece2d *piece = &pieces[k];
        if (piece->shape < 0 || piece->shape >= PIECE2D_SHAPE_COUNT || !IsFiniteVector(piece->offset) ||
            !isfinite(piece->angle) || !IsFiniteVector(piece->half_extents))
        {
            return false;
        }
        if (piece->shape == PIECE2D_POLYGON)
        {
            if (piece->first < 0 || piece->count < 3 || piece->first + piece->count > point_count ||
                !IsValidPolygon(&points[piece->first], piece->count))
            {
                return false;
            }
        }
        else if (piece->half_extents.x < COLLIDER2D_MIN_SIZE || piece->half_extents.y < COLLIDER2D_MIN_SIZE)
        {
            return false;
        }
    }
    Collider2d edited = {0};
    edited.piece_count = piece_count;
    memcpy(edited.pieces, pieces, (size_t)piece_count * sizeof(Piece2d));
    edited.point_count = point_count;
    if (point_count > 0)
    {
        memcpy(edited.points, points, (size_t)point_count * sizeof(Vector2d));
    }
    return CommitEdit(collider, &edited);
}
// Shift every piece (the anchor moved under them).
void Collider2d_Translate(Collider2d *collider, Vector2d delta)
{
    if (!collider)
    {
        return;
    }
    for (int k = 0; k < collider->piece_count; k++)
    {
        collider->pieces[k].offset = VectorSum_2d(collider->pieces[k].offset, delta);
    }
    Collider2d_Rebuild(collider);
}
// A scaled copy about the anchor.
Collider2d Collider2d_Scaled(const Collider2d *collider, Vector2d scale)
{
    if (!collider || !IsFiniteVector(scale) || fabsf(scale.x) < 1e-6f || fabsf(scale.y) < 1e-6f)
    {
        return collider ? *collider : (Collider2d){0};
    }
    float abs_x = fabsf(scale.x);
    float abs_y = fabsf(scale.y);
    // Uniform and not mirrored: shapes and turns are kept, only sizes and places scale.
    bool uniform = fabsf(abs_x - abs_y) <= 1e-4f * fmaxf(abs_x, abs_y) && scale.x * scale.y > 0.0f;
    bool mirrored = scale.x * scale.y < 0.0f;
    Collider2d scaled = {0};
    scaled.custom = collider->custom;
    // Reserve the pool corners polygon pieces keep, so a converted box or circle only takes what is left over.
    int reserved_points = 0;
    for (int k = 0; k < collider->piece_count; k++)
    {
        if (collider->pieces[k].shape == PIECE2D_POLYGON)
        {
            reserved_points += collider->pieces[k].count;
        }
    }
    int converted_points = 0;
    for (int k = 0; k < collider->piece_count; k++)
    {
        Piece2d piece = collider->pieces[k];
        piece.offset = (Vector2d){piece.offset.x * scale.x, piece.offset.y * scale.y};
        if (uniform && piece.shape != PIECE2D_POLYGON)
        {
            piece.half_extents = (Vector2d){piece.half_extents.x * abs_x, piece.half_extents.y * abs_x};
            scaled.pieces[scaled.piece_count++] = piece;
            continue;
        }
        if (!uniform && piece.shape == PIECE2D_BOX && fabsf(sinf(piece.angle)) < 1e-4f &&
            fabsf(cosf(piece.angle)) > 0.9999f)
        {
            // An unturned (or half-turned) box stays a box.
            piece.half_extents = (Vector2d){piece.half_extents.x * abs_x, piece.half_extents.y * abs_y};
            piece.angle = 0.0f;
            scaled.pieces[scaled.piece_count++] = piece;
            continue;
        }
        // Polygon route: the corners in the entity's axes (turn applied), scaled per axis, so the piece's own turn
        // folds into them and it is left unturned.
        Collider2d single = *collider;
        single.pieces[k].offset = ZERO_VECTOR_2D; // Offset is scaled separately above
        Vector2d corners[COLLIDER2D_MAX_PIECE_POINTS];
        int corner_count = Collider2d_PiecePolygon(&single, k, corners, COLLIDER2D_MAX_PIECE_POINTS);
        for (int i = 0; i < corner_count; i++)
        {
            corners[i] = (Vector2d){corners[i].x * scale.x, corners[i].y * scale.y};
        }
        if (mirrored)
        {
            // A mirror reverses the winding: restore counter-clockwise.
            for (int i = 0; i < corner_count / 2; i++)
            {
                Vector2d swap = corners[i];
                corners[i] = corners[corner_count - 1 - i];
                corners[corner_count - 1 - i] = swap;
            }
        }
        bool is_polygon = piece.shape == PIECE2D_POLYGON;
        int extra = is_polygon ? 0 : corner_count;
        if (!is_polygon && reserved_points + converted_points + extra > COLLIDER2D_MAX_POINTS)
        {
            // No room for a converted shape: approximate it with the box over its scaled corners.
            Vector2d reach = PointReach(corners, corner_count);
            piece.shape = PIECE2D_BOX;
            piece.half_extents = (Vector2d){ClampSize(reach.x), ClampSize(reach.y)};
            piece.angle = 0.0f;
            scaled.pieces[scaled.piece_count++] = piece;
            continue;
        }
        converted_points += extra;
        piece.shape = PIECE2D_POLYGON;
        piece.angle = 0.0f;
        piece.first = scaled.point_count;
        piece.count = corner_count;
        memcpy(&scaled.points[scaled.point_count], corners, (size_t)corner_count * sizeof(Vector2d));
        scaled.point_count += corner_count;
        scaled.pieces[scaled.piece_count++] = piece;
    }
    Collider2d_Rebuild(&scaled);
    return scaled;
}
