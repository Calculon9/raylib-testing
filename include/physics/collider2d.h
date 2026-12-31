/**********************************************************************************************
*
COLLIDER2D MODULE
*
A 2D body's collision shape is a group of 1 .. COLLIDER2D_MAX_PIECES PIECES (a compound collider), mirroring the
3D body's pieces (Body3dPiece). Each piece is a box, a circle or a convex polygon. The entity's outline
(Body2d.surface) stays what you SEE; the pieces are what COLLIDES.
*
Following the outline: until the user edits a piece (Collider2d.custom), the pieces are fitted from the outline
(Collider2d_FitToOutline): a convex outline is one polygon piece, a concave one is split into convex pieces (the fewer of
Hertel-Mehlhorn and, for an outline star-shaped from its origin such as a gear or rotor, centre wedges), or replaced by
its convex hull when it needs too many. Body2d_RebuildGeometry refits while `custom` is false, so
every outline edit, scale and load follows automatically.
*
The whole collider is inline (no heap), so entities that copy it by value need no allocation or free.
*
Pieces are placed in the entity's own unturned axes, from the anchor (which stays the pivot; it is not moved to the
centre of mass). Collider2d_WorldPiece applies the entity's pose.
*
**********************************************************************************************/
#ifndef COLLIDER2D_H
#define COLLIDER2D_H
#include <stdbool.h>
#include "math/cvectors2d.h"
#include "math/geometry.h"
#include "physics/collider_limits.h"
//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------
// Most corners every polygon piece of a collider shares (any decomposition of a MAX_SHAPE_VERTICES outline fits: n corners
// plus two for each of the at most COLLIDER2D_MAX_PIECES pieces, the centre-wedge fit's centre and its closing corner).
#define COLLIDER2D_MAX_POINTS (MAX_SHAPE_VERTICES + (2 * COLLIDER2D_MAX_PIECES))
// Most corners one piece may have, and so the capacity of the buffer a piece polygon is written to.
#define COLLIDER2D_MAX_PIECE_POINTS MAX_SHAPE_VERTICES
// A CIRCLE piece is collided as a regular polygon with this many sides (no analytic circle code).
#define COLLIDER2D_CIRCLE_SIDES 24
// Smallest half-extent or radius a BOX or CIRCLE piece may have.
#define COLLIDER2D_MIN_SIZE 0.01f
//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------
// Same struct as body2d.h defines (a repeated typedef is allowed in C11), so this header need not include it.
typedef struct Body2d Body2d;
typedef enum Piece2dShape
{
    PIECE2D_BOX,
    PIECE2D_CIRCLE,
    PIECE2D_POLYGON,
    PIECE2D_SHAPE_COUNT
} Piece2dShape;
// One piece of a 2D collider (mirrors Body3dPiece).
typedef struct Piece2d
{
    Piece2dShape shape;
    Vector2d half_extents; // BOX: half width and height. CIRCLE: both = the radius. POLYGON: the reach of its points
    Vector2d offset;       // The piece's centre in the entity's own unturned axes, from the anchor
    float angle;           // The piece's own turn (radians) relative to the entity's axes
    int first, count;      // POLYGON only: its slice of Collider2d.points (convex, counter-clockwise, area centroid at 0,0)
    PieceRole role;        // What the piece is for (collider_limits.h); ORDINARY unless matter derived it
} Piece2d;
// A 2D body's collision shape. Inline and memcpy-safe. A zeroed collider (piece_count 0, custom false) means "not
// fitted yet: follow the outline".
typedef struct Collider2d
{
    int piece_count; // 0 = not fitted yet, else 1 .. COLLIDER2D_MAX_PIECES
    bool custom;     // True once the user edited the pieces: they stop following the outline (3D: follows_segment)
    Piece2d pieces[COLLIDER2D_MAX_PIECES];
    int point_count; // Corners used in points
    Vector2d points[COLLIDER2D_MAX_POINTS];
    // CACHED by Collider2d_Rebuild (Body2d_Integrate needs the inertia every step):
    float unit_inertia;              // Moment of inertia about the anchor per unit mass
    Vector2d bounds_min, bounds_max; // Local (unturned) AABB of every piece, from the anchor
} Collider2d;
//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------
// Replace the pieces with a fit to an outline (corners in the entity's own axes, about its anchor) and clear `custom`.
// The fit is shape-agnostic: one piece for a convex outline, else the fewer of two decompositions (see the module comment).
void Collider2d_FitToOutline(Collider2d *collider, const Vector2d *outline, int outline_count);
// Fit only while the collider still follows the outline (custom is false). Returns whether it refitted.
bool Collider2d_Refit(Collider2d *collider, const Vector2d *outline, int outline_count);
// Stop being custom: refit to the outline and follow it again.
void Collider2d_FollowOutline(Collider2d *collider, const Vector2d *outline, int outline_count);
// Recompute the cached unit_inertia, bounds and every polygon piece's half_extents after the pieces change.
void Collider2d_Rebuild(Collider2d *collider);
// Piece `index`'s corners in the entity's own unturned axes (own turn and offset applied, counter-clockwise): a BOX
// gives 4, a CIRCLE COLLIDER2D_CIRCLE_SIDES, a POLYGON its points. Returns the count, or 0 when out of range or cap is short.
int Collider2d_PiecePolygon(const Collider2d *collider, int index, Vector2d *out_points, int capacity);
// Piece `index`'s corners in the entity's frame (turned by its rotation, from its anchor). Returns the count.
int Collider2d_WorldPiece(const Body2d *entity, int index, Vector2d *out_points, int capacity);
// Every piece's world corners, one piece after another. Returns the count (capacity is a hard limit).
int Collider2d_WorldPoints(const Body2d *entity, Vector2d *out_points, int capacity);
// ---- Piece editing. Each sets `custom` (so the pieces stop following the outline), rebuilds the caches and returns
// false, changing nothing, when the edit is invalid or does not fit the limits.
// Change a piece's shape, keeping its place and about its size (a polygon becomes a box or circle of its reach).
bool Collider2d_SetShape(Collider2d *collider, int index, Piece2dShape shape);
// Place a piece: offset (entity axes), own turn and size (BOX half-extents, CIRCLE radius in x, POLYGON reach, which
// scales its points).
bool Collider2d_Place(Collider2d *collider, int index, Vector2d offset, float angle, Vector2d size);
// Add a piece (shape, place and size as Collider2d_Place; a POLYGON starts as a box-shaped polygon).
bool Collider2d_Add(Collider2d *collider, Piece2dShape shape, Vector2d offset, float angle, Vector2d size);
// Remove a piece. The last piece cannot be removed.
bool Collider2d_Remove(Collider2d *collider, int index);
// Move corner `point` of a POLYGON piece to a position in the piece's own axes. Refuses a non-convex result.
bool Collider2d_SetPolygonPoint(Collider2d *collider, int index, int point, Vector2d position);
// Insert a corner after corner `after_point` of a POLYGON piece. Refuses a non-convex result or a full pool.
bool Collider2d_InsertPolygonPoint(Collider2d *collider, int index, int after_point, Vector2d position);
// Remove corner `point` of a POLYGON piece (at least 3 stay).
bool Collider2d_RemovePolygonPoint(Collider2d *collider, int index, int point);
// Replace every piece wholesale (for matter, loading and prefabs). pieces[k].first/count index into `points`.
// Validates counts and that every polygon is convex, counter-clockwise and within the pool.
bool Collider2d_SetPieces(Collider2d *collider, const Piece2d *pieces, int piece_count, const Vector2d *points,
                          int point_count);
// Shift every piece by `delta` (the outline's anchor moved under it). Keeps `custom` as it was.
void Collider2d_Translate(Collider2d *collider, Vector2d delta);
// A copy scaled about the anchor by `scale` per axis. A uniform scale keeps the shapes; a non-uniform one turns
// turned or circular pieces into polygons.
Collider2d Collider2d_Scaled(const Collider2d *collider, Vector2d scale);
#endif
