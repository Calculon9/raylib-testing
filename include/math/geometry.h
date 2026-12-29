/**********************************************************************************************
*
GEOMETRY MODULE
*
**********************************************************************************************/
#ifndef GEOMETRY_H
#define GEOMETRY_H
#include "common/common.h"
#include "math/cvectors2d.h"

//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------
#define MAX_SHAPE_VERTICES 64  // Vertex budget cap. Bounds every per-shape stack array and the
                               // O(v²) SAT narrow phase, so keep it modest; raised from 32 to
                               // allow higher gear tooth counts (teeth * GEAR_POINTS_PER_TOOTH).

// Gear geometry contract (shared by CreateVertices_Gear and gear entity validation).
// A gear outline emits GEAR_POINTS_PER_TOOTH vertices per tooth (root, tip, tip, root: a
// trapezoid tooth with a flat root land between neighbours), so the maximum tooth count is
// MAX_SHAPE_VERTICES / GEAR_POINTS_PER_TOOTH (16).
#define GEAR_POINTS_PER_TOOTH 4
#define GEAR_MIN_TEETH 3
// Tooth proportions in MODULES, the standard gear unit: module m = 2 * pitch radius / teeth, so
// the circular pitch (tooth + gap along the pitch circle) is pi * m. The proportions are the 20
// degree STUB tooth (addendum 0.8 m, dedendum 1.0 m): full-depth teeth (1.0 m / 1.25 m) leave no
// room for a root land under a mating tip below 6 teeth (stub teeth: below 5). The body's size stays the TIP radius
// (width / 2, height / 2, as before), which fixes the drawn module for a tooth count:
//   tip radius   = m * (teeth / 2 + GEAR_ADDENDUM_MODULES)   ->  m = tip / (teeth / 2 + 0.8)
//   pitch radius = m * teeth / 2                             ->  tip * teeth / (teeth + 1.6)
//   root radius  = pitch - m * GEAR_DEDENDUM_MODULES         ->  tip * (teeth - 2) / (teeth + 1.6)
// e.g. 12 teeth: module 0.147, pitch 0.882, root 0.735 tip radii; 16 teeth: 0.114, 0.909, 0.795.
// Gears drawn with the same module (sizes in the ratio teeth + 1.6) have identical teeth, and a
// mating tip (0.8 m out) stops GEAR_CLEARANCE_MODULES short of the root land (1.0 m in).
// Flanks are straight, crossing the pitch circle at the pressure angle from the radial line there,
// and tooth and gap are equal arcs on the pitch circle. With few teeth the two flanks of a gap
// close in before the root circle, so the land is raised to stay GEAR_MIN_ROOT_LAND_MODULES wide
// (5 teeth), but never above GEAR_MIN_CLEARANCE_MODULES below a mating tip; where 20 degree flanks
// would need it higher (3 and 4 teeth) the flanks are steepened instead (11.3 and 17.8 degrees).
// GearComponent.module / pitch_radius (module * teeth / 2) are the authored meshing values; the
// outline is sized by the body, not by them.
#define GEAR_ADDENDUM_MODULES 0.8f        // Tip circle above the pitch circle
#define GEAR_CLEARANCE_MODULES 0.2f       // Mating tip to root land, on the root circle
#define GEAR_DEDENDUM_MODULES (GEAR_ADDENDUM_MODULES + GEAR_CLEARANCE_MODULES) // Root circle below the pitch circle
#define GEAR_PRESSURE_ANGLE_DEGREES 20.0f // Flank lean from the radial line at the pitch circle (standard 20)
#define GEAR_MIN_ROOT_LAND_MODULES 0.25f  // Narrowest flat gap bottom, where the clearance allows
#define GEAR_MIN_CLEARANCE_MODULES 0.1f   // Least clearance kept when the land is raised//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------
// typedef struct {
//     float x, y, width, height;
// } Rectangle;

typedef struct {
    LArray vertices;
} Polygon;

// 2D Surface Properties
typedef struct Surface2d {
    LArray surface_vectors; // Sorted vectors (vector[i] connects to vector[i+1]) defining the points & shape of the object's surface
} Surface2d;

// An authored hit-box polygon held inline (no heap), so it can be copied by value through
// EntityCreateParams and the projectile template table without ownership concerns. Vertices are LOCAL
// (relative to the anchor), counter-clockwise, convex and centred on the area centroid once built by
// Polygon_BuildHitbox. count == 0 means "no authored polygon".
typedef struct PolygonShape {
    int count;
    Vector2d vertices[MAX_SHAPE_VERTICES];
    Vector2d centroid_shift; // Authored origin -> centroid (what was subtracted); sprite offsets shift by -this
} PolygonShape;
typedef enum {
    SHAPE_LAYOUT_REGULAR,   // Mathematically perfect, balanced shapes (even vertex distributions)
    SHAPE_LAYOUT_COMPLEX,   // Hand-crafted, asymmetric, or irregular vertex layouts
} ShapeLayoutType;

typedef enum {
    SHAPE_AUTO,
    SHAPE_TRIANGLE,
    SHAPE_SQUARE,
    SHAPE_CIRCLE,
    SHAPE_ELLIPSE,
    SHAPE_POLYGON,
    SHAPE_RECTANGLE,
    SHAPE_TRIANGLE_EQUILATERAL,
    SHAPE_TRIANGLE_ISOSCELES,
    SHAPE_ARROW,
    SHAPE_ROTOR,
    SHAPE_GEAR
} ShapeType;

typedef enum {
    SHAPE_BUILD_REGULAR,
    SHAPE_BUILD_IRREGULAR
} ShapeBuildType;

//----------------------------------------------------------------------------------
// Global Variables Declaration (shared by several modules)
//----------------------------------------------------------------------------------

//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------
Surface2d CreateSurface_Rectangular(Vector2d dimensions);
// Copy an authored hit-box polygon into a newly allocated surface (caller owns it). Empty surface when invalid.
Surface2d CreateSurface_FromPolygon(const PolygonShape *polygon);
Matrix2x2 AABB2d_FromPoints(const Vector2d *points, int point_count);
Matrix2x2 AABB2d_FromOriginDimensions(Vector2d origin, Vector2d dimensions);
bool AABB2d_Overlaps(Matrix2x2 box1, Matrix2x2 box2);
bool AABB2d_Contains(Matrix2x2 container, Matrix2x2 box);
// Clips segment [*a,*b] to the axis-aligned rectangle [rect_min, rect_max] using the
// Liang-Barsky algorithm. Mutates *a and *b to the clipped endpoints. Returns true if
// any part of the segment lies inside the rectangle, false if it is entirely outside
// (in which case *a and *b are left unmodified). Pure math; no raylib dependency.
bool ClipSegmentToRect(Vector2d *a, Vector2d *b, Vector2d rect_min, Vector2d rect_max);
Matrix2x2 CalcAABBCoords_Tight(Vector2d *vertices, int vertice_count, Vector2d vertice_offset);
Vector2d CalcGeometricCentre_FromBox(Matrix2x2 box_coords);
void CenterVerticesToExtents(LArray *points);
void NormaliseVerticesToLocal(LArray *points);
bool IsPointInPolygon(Vector2d point, Vector2d *polygon_vertices, Vector2d vertice_offset, int vertice_count);
// Signed area of a polygon (shoelace formula): positive for counter-clockwise winding, negative for clockwise.
float Polygon_SignedArea(const Vector2d *vertices, int vertex_count);
// Clip a convex polygon to the half-plane dot(normal, p) + offset >= 0 (Sutherland-Hodgman, one plane): the corners
// inside, and a new corner where each edge crosses the line. Writes at most `capacity` corners to `out` (count + 1 is
// always enough) and returns how many; 0 when none of it is inside.
int Polygon_ClipHalfPlane(const Vector2d *vertices, int vertex_count, Vector2d normal, float offset, Vector2d *out,
                          int capacity);
// Split a simple polygon (either winding, convex or concave, up to MAX_SHAPE_VERTICES) into triangles by ear clipping,
// so a concave outline is covered exactly instead of by a crossing fan. Writes vertex index triples to out_indices
// (capacity 3 * (vertex_count - 2)); each triple keeps the polygon's own winding. Returns the triangle count: 0 for
// invalid input or zero area, and only the triangles found so far for a malformed (self-crossing) outline.
int Polygon_Triangulate(const Vector2d *vertices, int vertex_count, int *out_indices);
// Whether a simple polygon is convex: every corner turns the same way (either winding; collinear corners are allowed).
// Needs at least 3 vertices. Assumes the polygon does not cross itself.
bool Polygon_IsConvex(const Vector2d *vertices, int vertex_count);
// Split a simple polygon (up to MAX_SHAPE_VERTICES) into at most max_pieces convex pieces, exactly (cut along interior
// diagonals). Two methods run and the one with fewer pieces is kept (a tie keeps Hertel-Mehlhorn): Hertel-Mehlhorn
// (ear clipping, then merging neighbouring triangles while their union stays convex) and the chain cut (repeatedly cut
// off the run of corners between two neighbouring reflex corners when it is a convex piece holding no other corner,
// then Hertel-Mehlhorn on what is left), which gives a toothed or bladed outline one hub piece plus one piece per tooth
// or blade where the greedy triangle merge leaves about two pieces per tooth. Piece k's corners are the vertex
// indices out_indices[start_k .. start_k + out_piece_sizes[k] - 1] (start_k = sum of the earlier sizes), wound like the
// polygon. Capacities: out_piece_sizes >= max_pieces, out_indices >= vertex_count + 2 * (max_pieces - 1) (each cut
// diagonal adds two corners). Returns the piece count, or 0 when the polygon is invalid or needs more than max_pieces.
int Polygon_ConvexDecompose(const Vector2d *vertices, int vertex_count, int max_pieces, int *out_piece_sizes,
                            int *out_indices);
// The corner index Polygon_ConvexDecomposeFromCentre writes for the centre point (which is not one of the polygon's corners).
#define POLYGON_CENTRE_INDEX (-1)
// Overfill tolerance of the centre-wedge decomposition: neighbouring wedges merge into one convex piece (their hull) when
// the hull adds at most this fraction of the merged region's own area. 2% keeps two neighbouring teeth of a toothed
// outline apart (their hull would fill the gap between them).
#define POLYGON_WEDGE_OVERFILL 0.02f
// A SLIVER is an end wedge of a run no larger than this fraction of the rest of the run (a rotor's hub wedge between two
// blades is about 5% of a blade). A sliver may be taken in at the larger overfill POLYGON_WEDGE_SLIVER_OVERFILL, so a
// blade stays one piece instead of leaving its hub sliver as a piece of its own. No 2% rule can do this: a blade piece
// that covers any share of the hub notch (all of it, or half from each side) overfills 3.0% (2 blades) to 7.3%
// (10 blades), while the blade alone is exact but leaves the notch uncovered. The 2D collider fit only uses the wedges
// when the exact decomposition needs more pieces than its cap (a 16-tooth gear: hub + 16 teeth = 17).
#define POLYGON_WEDGE_SLIVER_AREA 0.10f
#define POLYGON_WEDGE_SLIVER_OVERFILL 0.10f
// Split a polygon that is star-shaped from `centre` (every edge seen counter-clockwise from it, so the wedges
// centre + edge tile the polygon) into at most max_pieces convex pieces: neighbouring wedges merge while their convex
// hull stays within POLYGON_WEDGE_OVERFILL of their area. The merged piece is its hull, so it may cover that sliver
// outside the polygon. Same output contract as Polygon_ConvexDecompose except that pieces are always counter-clockwise
// and a corner index may be POLYGON_CENTRE_INDEX (the centre). Capacities: out_piece_sizes >= max_pieces, out_indices
// >= vertex_count + 2 * max_pieces. Returns the piece count, or 0 when the polygon is invalid, is not star-shaped from
// the centre or needs more than max_pieces.
int Polygon_ConvexDecomposeFromCentre(const Vector2d *vertices, int vertex_count, Vector2d centre, int max_pieces,
                                      int *out_piece_sizes, int *out_indices);
// Area centroid (centre of mass of a uniform-density polygon). Returns the zero vector for a degenerate polygon.
Vector2d Polygon_AreaCentroid(const Vector2d *vertices, int vertex_count);
// Convex hull of a point set (Andrew's monotone chain). Writes counter-clockwise vertices with duplicate and
// collinear points removed to out_hull (capacity >= point_count) and returns the count. Returns 0 on invalid input.
int ConvexHull_2d(const Vector2d *points, int point_count, Vector2d *out_hull);
// Most points ConvexHull_2dWith takes (the 3D body's outlines seen from above exceed MAX_SHAPE_VERTICES).
#define CONVEX_HULL_MAX_POINTS 256
// The same hull with caller-chosen tolerances: a turn whose cross product is <= cross_epsilon is dropped as
// collinear, and points within duplicate_epsilon of the previous sorted point on both axes are merged. Takes 3 to
// CONVEX_HULL_MAX_POINTS points; returns 0 (not 1 or 2) when the input is invalid or the hull has fewer than 3 corners.
int ConvexHull_2dWith(const Vector2d *points, int point_count, float cross_epsilon, float duplicate_epsilon,
                      Vector2d *out_hull);
// The area integrals of a counter-clockwise polygon about the origin (not its centroid): the area, the first moments
// (centroid = first / area) and the second moments sum_x2 = integral of x^2, sum_y2 = of y^2, sum_xy = of x y.
typedef struct PolygonMoments
{
    float area, first_x, first_y, sum_x2, sum_y2, sum_xy;
} PolygonMoments;
PolygonMoments Polygon_Moments(const Vector2d *vertices, int vertex_count);
// Clean an authored polygon into a hit-box: validates it, replaces a concave outline with its convex hull
// (*out_was_concave reports this), winds it counter-clockwise, removes duplicate and collinear points and
// re-centres it on its area centroid. Returns false (out untouched) for non-finite values, fewer than 3 distinct
// points, more than MAX_SHAPE_VERTICES points or zero area.
bool Polygon_BuildHitbox(const Vector2d *points, int point_count, PolygonShape *out_shape, bool *out_was_concave);
// ShapeType names, forward and reverse. ToName returns a static string or NULL when out of range; FromName takes a
// lower-case name and returns false (leaving *out_type untouched) when unknown.
const char *ShapeType_ToName(ShapeType type);
bool ShapeType_FromName(const char *lower_name, ShapeType *out_type);
// Local-space size (max - min on each axis) of a hit-box polygon, or zero when it is empty.
Vector2d PolygonShape_Size(const PolygonShape *shape);
void CalcBoxVertices(Vector2d dimensions, Vector2d anchor_position, Vector2d out_vertices[4]);
LArray ShapeAVerticesInShapeB(LArray *shape1_vertices, LArray *shape2_vertices, Vector2d shape1_vertice_offset, Vector2d shape2_vertice_offset);
LArray CreateVertices_Symmetric (int vertice_count, float radius_x, float radius_y);
LArray CreateVertices_Irregular (int vertice_count, float min_radius, float max_radius);
LArray CreateVertices_Rotor(int blade_count, float radius_x, float radius_y);
LArray CreateVertices_Gear(int tooth_count, float radius_x, float radius_y);
LArray CreateVertices_Portal(Vector2d dimensions);
#endif
