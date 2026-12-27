/**********************************************************************************************
*
TARGET RESOLVER MODULE
*
A small, reusable engine-level facility that answers "what is at this point?" and "describe
this thing" for the three pickable kinds in the simulation: an entity, a world, or a cell.
It unifies the existing entity picker (World_PickBody) and world picker
(Universe_FindWorldAt) behind one tagged value (TargetRef) so both UI and non-UI callers can
share a single notion of a resolved target. Payloads are id/index based (not raw pointers)
so a stored TargetRef stays stale-safe across frames.
*
**********************************************************************************************/
#ifndef TARGET_RESOLVER_H
#define TARGET_RESOLVER_H

#include <stddef.h>
#include <stdbool.h>
#include "entities/entity_id.h"
#include "math/cvectors2d.h"

// Forward declaration only: the resolver API takes `const Universe *` by pointer, so the full
// universe definition is not required here. Including world/universe.h directly would create a
// header cycle (universe.h <-> world.h) for the lightweight consumers that now pull TargetRef
// (e.g. the UI-state selection set); callers that dereference a Universe include universe.h
// (or world.h) themselves.
struct Universe;
typedef struct Universe Universe;
// Likewise the world and 3D body types the projection and piece-pick calls take by pointer.
struct World;
typedef struct World World;
struct Body3d;
typedef struct Body3d Body3d;

//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------

// The kind of thing a TargetRef points at. TARGET_KIND_NONE means "nothing resolved".
typedef enum TargetKind
{
    TARGET_KIND_NONE = 0,
    TARGET_KIND_ENTITY,
    TARGET_KIND_WORLD,
    TARGET_KIND_CELL,
} TargetKind;

// A resolved, stale-safe reference to whatever was picked at a point. The active union member
// is selected by `kind`; id/index payloads are resolved to live pointers only on read.
// CELL references carry their owning world's id plus the cell's ABSOLUTE lattice coordinate
// (stable when the world grows or its grid_origin shifts) so the cell can be located again
// without holding a Cell pointer; the dense index is derived on read.
typedef struct TargetRef
{
    TargetKind kind;
    union
    {
        EntityId entity;    // TARGET_KIND_ENTITY: resolve via Universe_GetBody2d.
        EntityId world_id;  // TARGET_KIND_WORLD: the world's stable id (root or nested); resolve via Universe_GetWorldById.
        struct
        {
            EntityId world_id; // Owning world's stable id (root or nested).
            int lattice_x;   // Absolute local-space cell column (cell spans local [lx, lx+1]).
            int lattice_y;   // Absolute local-space cell row.
        } cell;             // TARGET_KIND_CELL: minimal cell identification.
    } as;
} TargetRef;

// What is under the pointer, decided once for every consumer (hover, click, drag arming, cell paint, readouts).
// In the tilted 3D view a 3D world is hit by the camera's screen ray (so a raised world is picked where it is drawn);
// everywhere else, and wherever the ray hits no 3D world, the pointer's z = 0 ground point decides, as it always did.
typedef struct PointerPick
{
    EntityId world_id;    // The world the pointer selects (the root world's id when none is nested there)
    Vector2d root_point;  // The pointer on world_id's FLOOR plane (root z = its origin z), root xy; the ground point otherwise
    Vector2d local_point; // The same floor-plane point in world_id's own space (never a block hit's xy)
    Vector3d hit_point;   // The actual root-space hit (a block top or wall included); (root_point, 0) on the ground path
    Vector2d cell_point;  // A world-local point inside the picked cell: its centre for a ray hit, else local_point
    int cell_index;       // Dense cell index under the pick, presence ignored; -1 outside the grid
    bool cell_present;    // The cell at cell_index is present (not carved out)
    bool from_ray;        // A 3D world's ray hit decided (false: the ground path did)
    float t;              // The ray's t at that hit; INFINITY on the ground path
    EntityId body_id;     // The nearest pickable 3D body under the pointer, or INVALID_ENTITY_ID
    float body_t;         // The ray's t at that body; INFINITY with none
} PointerPick;
//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------
// Fill *out with what is under `pixel`. `universe_point` must be the root ground point of the pixel
// (ResolvePixelToWorldFrame of the root). Never fails: a missing ray or a miss falls back to the ground path, and a NULL
// `u` yields an empty pick. A flat or 2D view runs the old ground path only. See PointerPick.
void Target_PickWorldAtPixel(const Universe *u, Vector2d universe_point, Vector2d pixel, PointerPick *out);
// Resolve a ready pick to whatever is under it (body > standing sprite > entity > cell > world), the decision
// Target_ResolveAtPoint makes after its own pick. Hover calls the two halves itself so it can keep the pick.
TargetRef Target_ResolveAtPick(const Universe *u, Vector2d pixel_coords, const PointerPick *pick);

// Resolve a universe-space point to whatever is under it. Entity-at-point outranks
// world-at-point; a cell is surfaced only when the pick yields one and no entity won.
// Reuses World_PickBody (entity/cell pick) and Universe_FindWorldAt (world pick).
// Returns a TARGET_KIND_NONE ref when nothing is found or `u` is NULL.
// `universe_point` drives the universe-level "which world" pick (Universe_FindWorldAt);
// `pixel_coords` is the raw screen pixel used to compute the per-world local point via the
// true affine inverse (ResolvePixelToWorldFrame), so picking is correct for any basis — not
// just orthonormal ones. (The universe point alone cannot be inverted correctly for a
// sheared/scaled/rotated world basis.)
TargetRef Target_ResolveAtPoint(const Universe *u, Vector2d universe_point, Vector2d pixel_coords);

// Resolve a universe-space point to the owning world and the dense cell index under it, IGNORING
// presence (so an absent/carved cell still resolves — needed by the cell-paint ADD tool to fill an
// empty slot). Returns true and fills *out_world_id (the root or a nested world's id)
// and *out_cell_index (>= 0) when the point lands on a cell slot; returns false otherwise. Reuses
// the same world-pick + true-inverse local point as Target_ResolveAtPoint so the logic lives in
// one place. `pixel_coords` is the raw screen pixel used for the basis-correct per-world local
// point (see Target_ResolveAtPoint).
bool Target_ResolveCellIndexAtPoint(const Universe *u, Vector2d universe_point, Vector2d pixel_coords,
                                    EntityId *out_world_id, int *out_cell_index);
// The window pixel of the point `point` (world-local, z up) of `world`, a world of either kind, as the universe camera
// draws it. False when the point is on or behind the camera. The one projection the transform tool's handles and the
// marquee share.
bool Target_ProjectWorldPoint(const Universe *u, const World *world, Vector3d point, Vector2d *out_pixel);
// The window-pixel box (min = top-left, max = bottom-right) round the 3D body `body` of `world` as drawn: the 8 corners of
// its bounds (Body3d_BoundsCorners) projected, the ones behind the camera left out. False when none is in front.
bool Target_Body3dPixelBounds(const Universe *u, const World *world, const Body3d *body, Vector2d *out_min,
                              Vector2d *out_max);
// The collider piece of the body `body_id` (a 3D body or a 2D body) under `pixel`, or -1 when the pixel is on none. The
// pointer's ray is cast against every piece where it is DRAWN and the nearest hit wins: a 3D body through
// World3d_RayCastPieces, a 2D body through PiecePick_Body2d (its piece prisms raised by z and extruded as drawn). The one
// "piece under the pointer" for both kinds.
int Target_PickPieceAtPixel(const Universe *u, EntityId body_id, Vector2d pixel);

// Result of resolving a cell-paint click (see Target_ResolveCellPaintTarget).
typedef struct CellPaintTarget
{
    EntityId world_id;   // Always a nested world's id (never the root).
    int  lattice_x;      // Absolute lattice coordinate of the cell to paint.
    int  lattice_y;
    bool needs_growth;   // True when the cell lies outside the world's current grid.
} CellPaintTarget;

// Resolve a click to the cell to paint. Inside-bounds paints behave as before (presence ignored, so holes
// can be re-filled). Outside every grid, the click resolves to the highest-indexed nested world that has a
// PRESENT cell edge-adjacent to the clicked lattice cell (that world would grow). Returns false when
// nothing qualifies. The root world is never a candidate. Read-only: growth itself happens at command drain.
bool Target_ResolveCellPaintTarget(const Universe *u, Vector2d universe_point, Vector2d pixel_coords,
                                   CellPaintTarget *out_target);

// Synthesise human-readable display text for a ref into the caller buffer (always NUL
// terminated when out_bytes > 0). Body labels are composed as
// "2D body #<id> (<roles>, <components>)" from the body's role flags and attached components, or
// "3D body #<id> (<components>)"; world labels show the root world as "Root" and a nested world by its registry slot number; cell labels
// carry the owning world and cell index. A TARGET_KIND_NONE ref yields a neutral dash.
void Target_Describe(TargetRef ref, char *out, size_t out_bytes);

#endif // TARGET_RESOLVER_H
