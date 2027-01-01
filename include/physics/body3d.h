/**********************************************************************************************
*
BODY 3D MODULE
*
A rigid body of the 3D engine (the 3D counterpart of Body2d) with a position, an orientation (unit quaternion),
linear and angular velocity, and its mass properties. Z is up, as everywhere in 3D (cvectors3d.h). Bodies live in
their world's World3d (world/world3d.h), which integrates, collides and sleeps them.
*
Its collision shape is a group of 1 .. BODY3D_MAX_PIECES PIECES (a compound collider), each a sphere, a box, a convex
prism (a hull: a convex footprint extruded along the piece's own z, the 3D form of a 2D body's footprint and
extrusion height) or any convex solid (CONVEX: the 3D convex hull of up to BODY3D_MAX_CONVEX_POINTS corners), placed in the body's axes by its own offset and orientation. The pieces are the body's collision
shape only: a body drawn as a render mesh (entities/mesh.h) still collides as its pieces. A body of one piece at its
centre is the single sphere, box or hull of before. Concave shapes are made of several convex pieces (an L of two
boxes, a house of a box and a roof prism laid on its side).
*
Mass properties: a body stores its inverse mass and the inverse of its inertia tensor about its own axes, worked out
from its pieces as one solid of uniform density: each piece's share of the mass is its share of the volume, the centre
of mass is the volume-weighted centre of the pieces, and the inertia is each piece's own (turned into the body's axes)
plus its mass times its offset's parallel-axis term. The world-space inverse inertia is R * I^-1 * R^T for the body's
rotation R (Body3d_WorldInverseInertia). A static body has zero inverse mass and inertia. A body's position is its
centre of mass: the pieces' offsets are measured from it (a hull's footprint is moved so its area centroid is at 0, 0
and the move goes into the piece's offset).
*
**********************************************************************************************/
#ifndef BODY3D_H
#define BODY3D_H

#include <stdbool.h>
#include <stdint.h>             // uint32_t (Body3dConvexId)
#include "common/common.h"     // ColourRgba
#include "entities/entity_id.h" // EntityId
#include "entities/entity_flags.h" // The flag sets a body carries, as a 2D body does
#include "math/cvectors3d.h"
#include "physics/collider_limits.h" // MAX_COLLIDER_PIECES

// Most corners of a hull's footprint (a 16-sided prism is a good cylinder).
#define BODY3D_MAX_HULL_POINTS 16

// The flags a body carries: the same five sets as a 2D body (entity_flags.h), with the same meaning, so the FLAGS
// tab, the conversions and the save file treat both kinds alike. A pair of bodies collides only when each one's
// collision_role_mask holds the other's roles (sensors are still reported); the static world's walls and blocks count
// as ENTITY_ROLE_WALL. Some bits have native state on a body, which Body3d_ApplyFlags derives from them: SENSOR or
// NO_CONTACT_RESPONSE make it a sensor; STATIC or PINNED hold it still (no inverse mass or inertia, its mass kept).
// SLEEPING is not stored here: it is the body's own `asleep` (the solver's sleep).
typedef struct Body3dFlags
{
    EntityRoleFlags roles;
    EntityRoleFlags collision_role_mask;
    EntityCapabilityFlags capabilities;
    EntityConstraintFlags constraints;
    EntityStatusFlags status_flags;
} Body3dFlags;

// The flags of a new body when none are given: those of a new 2D body (a BODY colliding with the default
// roles, ALIVE, VISIBLE and SELECTABLE).
Body3dFlags Body3d_DefaultFlags(void);

// Most pieces a body's collision shape may have (the limit shared with 2D colliders). The contact keys of world3d_collide.c
// hold a piece index in 5 bits, so this may not pass 32.
#define BODY3D_MAX_PIECES MAX_COLLIDER_PIECES

// Most corners of a convex piece (BODY3D_SHAPE_CONVEX), and so the most faces and edges a convex solid of that many
// corners can have (Euler's formula: at most 2V - 4 faces and 3V - 6 edges).
#define BODY3D_MAX_CONVEX_POINTS 24
#define BODY3D_MAX_CONVEX_FACES (2 * BODY3D_MAX_CONVEX_POINTS - 4)
#define BODY3D_MAX_CONVEX_EDGES (3 * BODY3D_MAX_CONVEX_POINTS - 6)

// The shape of a piece.
typedef enum Body3dShape
{
    BODY3D_SHAPE_SPHERE = 0,
    BODY3D_SHAPE_BOX,
    BODY3D_SHAPE_HULL,   // A convex prism: hull_points (its footprint) from -half_extents.z to +half_extents.z
    BODY3D_SHAPE_CONVEX, // Any convex solid: the convex hull of its corners (a shared solid, Body3dPiece.convex)
    BODY3D_SHAPE_COUNT
} Body3dShape;

// A convex piece's solid: its corners in the piece's own axes and, worked out from the corners (their 3D convex hull,
// flat-lying triangles merged into one face, corners that are not true corners dropped), its faces as counter-clockwise
// corner loops seen from outside and its edges. Edges are grouped by direction (parallel edges share a group), so the
// solver tests each direction once.
//
// SHARED CONVEX SOLIDS. A solid is about 700 bytes, so pieces do not hold one: they hold a Body3dConvexId into a shared
// store (Body3dConvex_FromPoints makes or finds one; Body3dConvex_Get reads it). The store keeps each distinct solid
// once, so bodies with the same convex shape (copies of one rock) share it. A solid never changes once made: an edit
// makes another from the edited corners. Solids no longer used by any body are freed by a collection at a safe point
// of the frame (World3d_CollectConvexSolids, after the command drain): it marks every live body's pieces and frees the
// rest. So between collections an id read from a body (or from params made of one) stays valid.
typedef uint32_t Body3dConvexId;
#define BODY3D_NO_CONVEX ((Body3dConvexId)0)

typedef struct Body3dConvex
{
    int point_count;
    Vector3d points[BODY3D_MAX_CONVEX_POINTS];
    int face_count;
    unsigned char face_first[BODY3D_MAX_CONVEX_FACES + 1]; // Face f's corners are face_index[face_first[f] .. f + 1)
    unsigned char face_index[2 * BODY3D_MAX_CONVEX_EDGES];
    int edge_count;
    unsigned char edge_v0[BODY3D_MAX_CONVEX_EDGES];
    unsigned char edge_v1[BODY3D_MAX_CONVEX_EDGES];
    unsigned char edge_group[BODY3D_MAX_CONVEX_EDGES]; // Direction group of each edge (0 .. group_count - 1)
    int group_count;
} Body3dConvex;

// The solid of corners points[0 .. count) (piece axes; any order, at most BODY3D_MAX_CONVEX_POINTS): an existing one
// when the store already has the same solid, else a new one. BODY3D_NO_CONVEX when the corners span no volume, are too
// many, or memory runs out. The solid's own corners may differ from the given ones (duplicates merged, points that are
// not true corners dropped); the order of those kept is kept.
Body3dConvexId Body3dConvex_FromPoints(const Vector3d *points, int count);

// The solid `id` names, or NULL for BODY3D_NO_CONVEX or an id that is not in use. Valid until the next collection.
const Body3dConvex *Body3dConvex_Get(Body3dConvexId id);

// Collection (see SHARED CONVEX SOLIDS): whether enough solids have been made since the last one for it to be worth
// running; then Begin, Mark every id still held, and End, which frees the solids left unmarked.
bool Body3dConvex_WantsCollect(void);
void Body3dConvex_BeginCollect(void);
void Body3dConvex_Mark(Body3dConvexId id);
void Body3dConvex_EndCollect(void);

// How many solids the store holds (for the stats and tests).
int Body3dConvex_Count(void);

// Free every solid (shutdown). Idempotent.
void Body3dConvex_Shutdown(void);

// One piece of a body's collision shape, in the body's axes.
typedef struct Body3dPiece
{
    Body3dShape shape;
    // BOX: half its size along its own x, y, z axes. SPHERE: all three are the radius. HULL: x and y the footprint's
    // largest distance from its centre along each axis (a bound), z half its height.
    Vector3d half_extents;
    int hull_count;                                // HULL: corners of the footprint
    Vector2d hull_points[BODY3D_MAX_HULL_POINTS];  // HULL: the footprint, convex, counter-clockwise, centroid at 0, 0
    Body3dConvexId convex;                         // CONVEX: its solid in the shared store (half_extents: its reach
                                                   // along each own axis); centred on its centre of mass once made
    Vector3d offset;                               // Its centre in the body's axes, from the body's centre of mass
    Quaternion3d orientation;                      // Its own axes in the body's (identity: the body's axes)
    // It moves with segment `segment` of the body's animated render mesh (entities/mesh.h; FIT PIECES TO MESH links each
    // piece to the segment it was fitted round). The offset and orientation above stay its place at rest; the mesh
    // animation system places it each frame through Body3d.placements. The body module only carries the link.
    bool follows_segment;
    int segment;
    PieceRole role; // What the piece is for (collider_limits.h); ORDINARY unless matter derived it
    // A matter body's own piece: the palette material (1 ..) whose density it has (0 reads as 1). Nothing else reads it.
    int material;
} Body3dPiece;
// The mass properties of a body, or of a part of one, in the body's axes.
typedef struct Body3dMass
{
    float mass;
    Vector3d centre; // The centre of mass
    Basis3d inertia; // The inertia tensor about the centre of mass (symmetric; columns u, v, w are x, y, z)
} Body3dMass;
// A piece of material of `density` (mass per unit volume): its mass, its centre (its offset) and its inertia about the
// centre. False for an unusable piece or density.
bool Body3d_PieceMass(const Body3dPiece *piece, float density, Body3dMass *out);
// Two parts of a body taken together: the mass, the centre of mass between them, and the inertia about it (each part's own
// plus the parallel-axis term of its distance from the new centre).
Body3dMass Body3dMass_Add(const Body3dMass *a, const Body3dMass *b);

// Where a piece is in its body's axes for this frame when that differs from its rest place (an animated piece).
typedef struct Body3dPiecePlacement
{
    Vector3d offset;
    Quaternion3d orientation;
} Body3dPiecePlacement;

// A piece placed in the world: its shape with its world-local centre and orientation (the body's pose after the
// piece's own). The hull points are borrowed from the piece.
typedef struct Body3dPiecePose
{
    Body3dShape shape;
    Vector3d position;
    Quaternion3d orientation;
    Vector3d half_extents;
    int hull_count;
    const Vector2d *hull_points;
    const Body3dConvex *convex; // CONVEX: the piece's solid (its corners in the piece's own axes)
} Body3dPiecePose;

typedef struct Body3d
{
    EntityId id;           // Its entity id (components attach to it), or INVALID_ENTITY_ID for a body with no identity
    int piece_count;                         // 1 .. BODY3D_MAX_PIECES
    Body3dPiece pieces[BODY3D_MAX_PIECES];   // Its collision shape (see the module comment)
    Vector3d position;     // Centre of mass, world-local
    Quaternion3d orientation;
    Vector3d linear_velocity;  // World-local units per second
    Vector3d angular_velocity; // Radians per second about the world-local axes
    float mass;                // As given (0 = static); kept so a save writes it back exactly
    float contents_mass;       // Mass carried inside that moves with the body but does not turn with it (a container's
                               // liquid, FluidSystem): it adds to the mass behind inv_mass, not to the inertia. Not saved:
                               // its owner sets it again (Body3d_SetContentsMass)
    Vector3d axes_shift;       // How far the body's axes have moved through its own matter since it was made: the sum
                               // of the centre-of-mass shifts of its matter remakes (MatterBody3d), so a point kept in
                               // its axes can follow (p - the change in axes_shift). Not saved
    float inv_mass;            // 0 = static; 1 / (mass + contents_mass) for a dynamic body that is not held
    Basis3d inv_inertia_local; // Inverse inertia tensor about the body's own axes; all zero = static
    // The inverse inertia it was made with, kept while it is held (STATIC or PINNED zero inv_inertia_local), so letting
    // it go restores it exactly, given mass properties included (Body3dParams.has_mass_properties). All zero = none kept.
    Basis3d free_inv_inertia;
    float restitution;          // 0 .. 1
    float friction;             // Coulomb coefficient, >= 0
    Body3dFlags flags;          // Roles, collision mask, capabilities, constraints and status (see Body3dFlags)
    bool sensor;                // Derived from `flags` (Body3d_ApplyFlags): touches are reported but never pushed apart
    bool asleep;                // Resting with its island: not moved and not solved until something wakes it
    float sleep_timer;          // Seconds it has been slow enough to sleep
    ColourRgba fill_colour;
    ColourRgba line_colour;
    float emissive;             // Glow (0 .. BODY2D_MAX_EMISSIVE): above 0 it is drawn unlit, in its own colours
    float gravity_scale;        // How strongly its world's gravity pulls it (1 normal, 0 none, negative reversed), as a 2D body's
    float line_width;           // Its outline width in window pixels (0 .. OUTLINE_MAX_LINE_WIDTH), as a 2D body's
    // While `placed`, its pieces collide and draw at `placements` (set each frame by the mesh animation system for a body
    // whose pieces follow its mesh's segments) instead of their rest offsets and orientations. Its mass properties stay
    // those of the rest pose. A new or remade body is not placed until the next frame places it.
    bool placed;
    Body3dPiecePlacement placements[BODY3D_MAX_PIECES];
} Body3d;

// Settings of a new body. Its shape is either the single shape below (piece_count 0: one piece at the centre, in the
// body's axes) or the `piece_count` pieces in `pieces` (offsets from any point of the body's frame: they are measured
// again from the centre of mass when it is made).
typedef struct Body3dParams
{
    Body3dShape shape;
    Vector3d half_extents; // BOX: as in Body3d. SPHERE: x is the radius. HULL: z is half the height (x, y unused)
    int hull_count;        // HULL: points in hull_points (3 .. BODY3D_MAX_HULL_POINTS)
    Vector2d hull_points[BODY3D_MAX_HULL_POINTS]; // HULL: the footprint (any order; its convex hull is used)
    int piece_count;       // 0: the single shape above; 1 .. BODY3D_MAX_PIECES: `pieces` (the fields above unused)
    Body3dPiece pieces[BODY3D_MAX_PIECES]; // As in Body3d (a hull's footprint in any order; a box's x, y unused)
    Vector3d position;
    Quaternion3d orientation;
    Vector3d linear_velocity;
    Vector3d angular_velocity;
    float mass;            // > 0, or 0 for a static body
    float restitution;
    float friction;
    bool sensor;           // Adds the SENSOR capability to the flags
    bool has_flags;        // `flags` is set; false gives Body3d_DefaultFlags (so params that never mention flags work)
    Body3dFlags flags;
    ColourRgba fill_colour;
    ColourRgba line_colour;
    float emissive;        // As in Body3d (0 = lit as usual)
    // As in Body3d, each applied only when its has_ flag is set (as Body2dParams does), so params that never
    // mention them give the defaults: a gravity scale of 1 and the default outline width.
    bool has_gravity_scale;
    float gravity_scale;
    bool has_line_width;
    float line_width;
    // Given mass properties (a matter body's, from its cells' densities), used instead of the pieces' uniform-density
    // ones when `has_mass_properties` is set: `mass_centre` in the same frame as the pieces' offsets (they are measured
    // again from it), and `mass_inertia` the inertia tensor about it for the whole `mass`, in the body's axes.
    bool has_mass_properties;
    Vector3d mass_centre;
    Basis3d mass_inertia;
} Body3dParams;

// A body from its params, with its mass properties worked out from its pieces as a solid of uniform density (each
// piece: sphere I = 2/5 m r^2; box m/3 (b^2 + c^2) about each axis for half extents a, b, c; hull integrated over the
// footprint; then combined about the centre of mass, see the module comment). A hull's footprint is replaced by its
// convex hull and moved so its centroid is at 0, 0, and the pieces' offsets are measured again from the centre of mass:
// `position` is where that centre goes. False (and *out untouched) when there is no piece or too many, a shape, a size,
// a hull footprint (fewer than three corners, no area), an offset, the mass or a material value is invalid or not
// finite.
bool Body3d_Make(const Body3dParams *params, Body3d *out);

// Body3d_Make with `position` taken as the origin of the params' piece offsets, so every piece lands where the params
// place it in the world: the body's position becomes that origin plus the centre of mass (turned by the orientation).
// For edits that reshape a body in place (a dragged footprint corner, an added piece, a fitted mesh).
bool Body3d_MakeInPlace(const Body3dParams *params, Body3d *out);

// Whether piece `piece` of `body` is the hull matter derived from its cells: matter owns it, so nothing edits it by hand.
bool Body3d_PieceIsDerived(const Body3d *body, int piece);
// How many of the body's pieces have `role` (a matter body's own pieces are the ORDINARY ones).
int Body3d_PieceCountWithRole(const Body3d *body, PieceRole role);
// Piece `index` of the body placed in the world (Body3dPiecePose): at its placement while the body is `placed`, else
// at rest. The index must be below piece_count.
Body3dPiecePose Body3d_PiecePose(const Body3d *body, int index);

// Piece `index` of the body placed in the world at REST (its own offset and orientation, ignoring any placement): what
// the editor's handles edit, since an edit changes the rest shape.
Body3dPiecePose Body3d_RestPiecePose(const Body3d *body, int index);

// The bounding radius of a piece about its own centre (a sphere's radius, a box's half diagonal, a hull's furthest
// corner).
float Body3d_PieceRadius(const Body3dPiece *piece);

// The corners of a placed box, hull or convex piece (world-local), returning how many (0 for a sphere). A box gives 8 in
// the order of the bits of the index: bit 0 picks +x, bit 1 +y and bit 2 +z of its own axes (0 is the -x -y -z corner).
// A hull gives 2n: out_corners[i] is footprint corner i at the bottom, out_corners[n + i] at the top. A convex piece
// gives its corners in order (at most BODY3D_MAX_CONVEX_POINTS, within the buffer).
int Body3d_PoseCorners(const Body3dPiecePose *pose, Vector3d out_corners[2 * BODY3D_MAX_HULL_POINTS]);

// A box or hull piece's footprint in its own x, y (counter-clockwise, centroid at 0, 0): a hull's hull_points, or a box's
// four corners (-x -y, +x -y, +x +y, -x +y). Returns the corner count (0 for a sphere or a convex piece, which have
// none: a convex piece is not a prism). Its corners
// stand from -half_extents.z to +half_extents.z along the piece's own z, so a box reads as a four-cornered hull.
int Body3d_PieceFootprint(const Body3dPiece *piece, Vector2d out_points[BODY3D_MAX_HULL_POINTS]);

// The outward unit normal of face `face` of a made convex solid, in the piece's own axes (Newell's method over the
// face's corner loop, so a face whose corners are a hair off one plane still gets a fair normal).
Vector3d Body3d_ConvexFaceNormal(const Body3dConvex *convex, int face);

// The box round every piece of the body, in its own axes (from its centre of mass).
void Body3d_LocalBounds(const Body3d *body, Vector3d *out_min, Vector3d *out_max);
// The 8 corners of Body3d_LocalBounds as the body stands: turned by its orientation and moved to its position (the
// world-local corners of the box round every piece). Selection by marquee projects these to the screen.
void Body3d_BoundsCorners(const Body3d *body, Vector3d out_corners[8]);

// Whether `point` (in the body's axes, from its centre of mass) is inside the piece at rest: within a sphere's radius,
// a box's half extents, a hull's footprint and height, or all the face planes of a convex solid. The edge counts as
// inside. False for a convex piece whose solid is gone.
bool Body3d_PieceContains(const Body3dPiece *piece, Vector3d point);

// How far the centre of mass moved, in the body's axes, when `made` was produced from `params` by Body3d_MakeInPlace
// (the pieces were measured again from the new centre of mass, so the params' frame shifts by this much). What a
// frame fixed to the body's old origin (a render mesh, a matter grid's origin) subtracts to stay where it was.
Vector3d Body3d_CentreShift(const Body3dParams *params, const Body3d *made);

// Scale the shape of `params` by `scale` along the body's axes (each > 0): every piece's offset, and its size along
// the body axes it lies on (a piece turned off the body's axes is scaled by the body scale seen along its own axes, so
// a piece turned by a quarter turn is scaled exactly and one turned in between closely; a sphere takes the mean of
// its three). Turns single-shape params into one piece. False for a scale that is not positive and finite.
bool Body3d_ScaleParams(Body3dParams *params, Vector3d scale);

// Bring the body's native state in line with its flags: `sensor` is the SENSOR capability or the NO_CONTACT_RESPONSE
// constraint; STATIC or PINNED hold it still (no inverse mass or inertia, no motion; its mass kept), and without them a
// held body (zero inverse mass, mass above 0) has its mass properties worked out again. Call after changing `flags`.
void Body3d_ApplyFlags(Body3d *body);
// Set the mass the body carries inside (Body3d.contents_mass), and its inverse mass to match when it moves (a static or
// held body keeps 0). A negative or non-finite value counts as 0.
void Body3d_SetContentsMass(Body3d *body, float contents_mass);

// Whether a pair of bodies takes part in each other's contacts by their roles and masks (each one's
// collision_role_mask holds the other's roles), the 2D rule.
bool Body3d_FlagsCollide(const Body3dFlags *a, const Body3dFlags *b);

// The body's world-space inverse inertia tensor: R * I^-1 * R^T.
Basis3d Body3d_WorldInverseInertia(const Body3d *body);

// The bounding radius of the body about its centre of mass: the furthest reach of any piece (at its placement while the
// body is placed).
float Body3d_BoundingRadius(const Body3d *body);

// Velocity of the body's material at the world-local point `point` (linear plus angular x arm).
Vector3d Body3d_PointVelocity(const Body3d *body, Vector3d point);

// The params that make `body` again (Body3d_Make(Body3d_ParamsOf(b)) gives the same body, id and sleep state aside),
// in the pieces form: for changing a size, mass, material or piece and having the mass properties worked out again.
Body3dParams Body3d_ParamsOf(const Body3d *body);

// Most corners of an outline seen from above (Body3d_OutlineFromAbove, Body3d_PoseOutlineFromAbove).
#define BODY3D_MAX_OUTLINE_POINTS (2 * BODY3D_MAX_HULL_POINTS)

// A placed piece's outline seen from straight above (world-local x, y; convex, counter-clockwise) and the heights of
// its lowest and highest points: a box's or hull's corners projected and wrapped in their convex hull, a sphere as a
// 16-sided circle. Returns the corner count (0 when it has no area from above). For its shadow from a light.
int Body3d_PoseOutlineFromAbove(const Body3dPiecePose *pose, Vector2d out_points[BODY3D_MAX_OUTLINE_POINTS],
                                float *out_base, float *out_top);

// The whole body's outline seen from straight above: the convex hull of every piece's (Body3d_PoseOutlineFromAbove),
// thinned evenly to BODY3D_MAX_OUTLINE_POINTS corners when it has more, with the lowest and highest point of all. A
// concave group of pieces comes out as its convex wrap. For the body's floor shadow and its 2D footprint.
int Body3d_OutlineFromAbove(const Body3d *body, Vector2d out_points[BODY3D_MAX_OUTLINE_POINTS], float *out_base,
                            float *out_top);

// Wake a sleeping body (its sleep timer restarts). Safe on an awake body.
void Body3d_Wake(Body3d *body);
// Push a dynamic body by `impulse` (mass times velocity) at the world-local `point`: its velocity and spin change as
// a contact's would, and it wakes. Static bodies (no inverse mass) are left alone.
void Body3d_ApplyImpulse(Body3d *body, Vector3d point, Vector3d impulse);

#endif // BODY3D_H
