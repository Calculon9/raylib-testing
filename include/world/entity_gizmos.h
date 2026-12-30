/**********************************************************************************************
*
*   OBJECT GIZMOS MODULE
*
*   Toggleable inspection overlays drawn onto world objects: orientation axes, collision hull,
*   axis-aligned bounding box, and the collision-marker toggle. These are first-class, editor-grade entity annotations owned
*   by the world layer (consumed by world_renderer.c), NOT developer diagnostics. State lives
*   here; the debug-overlay facade delegates its DEBUG_ENTITY_* cases to this module so existing
*   command/UI/hotkey entry points keep working unchanged.
*
**********************************************************************************************/
#ifndef ENTITY_GIZMOS_H
#define ENTITY_GIZMOS_H

#include "entities/entity_id.h" // EntityId
#include <stdbool.h>
#include "common/common.h"  // ColourRgba (the cells gizmo's material colours)
#include "math/cvectors2d.h" // Vector3d (the collision markers)

// Identifies a single object-inspection gizmo.
typedef enum GizmoId
{
    GIZMO_AXES = 0, // Per-object orientation axes.
    GIZMO_HULL,     // The collider view (world/collider_view.h): toggling steps LOOK -> BOTH -> COLLIDER; enabled in
                    // BOTH and COLLIDER, when every object's collider pieces are outlined in the collider colour.
    GIZMO_AABB,     // Per-object axis-aligned bounding box.
    GIZMO_COLLISIONS, // Collision markers: when enabled, each touch that begins (2D or 3D) records a short-lived
                      // marker at the contact point (see CollisionMarker). Unlike the gizmos above this gates
                      // RECORDING, not just drawing. Defaults to OFF.
    GIZMO_CELLS,      // The exposed matter-cell faces of each SELECTED matter body, outlined (the 3D view)
    GIZMO_NAMES,      // Each named body's LABEL drawn above it (the 2D and 3D views)
    GIZMO_COUNT
} GizmoId;

// Flip a gizmo's enabled state. Unknown ids are ignored.
void ToggleGizmo(GizmoId gizmo_id);

// Return non-zero when the gizmo is enabled, 0 otherwise (including unknown ids).
int IsGizmoEnabled(GizmoId gizmo_id);

// The Cells gizmo's line colour for a cell of `material` (1 .. MATTER_MAX_MATERIALS), so painted materials can be told
// apart before they have looks: material 1 is the gizmo's usual warm colour, the rest distinct hues. Shared by the 2D and
// 3D views.
ColourRgba Gizmo_MatterCellColour(int material);

// ---- Collision markers (2D and 3D worlds) -------------------------------------------------------------------------
// A marker is not an entity: it is a short list of recent touches (a point, the contact normal and an age) kept here
// and drawn by the 2D and 3D views while GIZMO_COLLISIONS is on. Only a touch that BEGINS records one, so a resting
// pile does not flood the list.
#define GIZMO_COLLISION_MARKER_TICKS 120 // How long a marker lasts, in simulation steps
#define GIZMO_COLLISION_MARKER_MAX 64    // Most markers alive at once (the oldest is replaced)
#define GIZMO_MARKER_ARM 0.25f           // Half-length of each arm of a marker's cross, in world units
#define GIZMO_MARKER_NORMAL 0.6f         // Length of a marker's normal line, in world units
struct World3d;
typedef struct CollisionMarker
{
    EntityId world_id;             // The world the touch was in, by id (a world's address moves when another is deleted)
    Vector3d point;                // World-local (a 2D touch is at its upper body's height z)
    Vector3d normal;               // Unit, from one body toward the other (z is 0 in a 2D world)
    int ticks_left;                // GIZMO_COLLISION_MARKER_TICKS down to 1
} CollisionMarker;
// Record a marker for a touch that began in world `world_id`. Does nothing while GIZMO_COLLISIONS is off. The oldest
// marker is replaced when the list is full.
void Gizmo_AddCollisionMarker(EntityId world_id, Vector3d point, Vector3d normal);
// Age the markers of world `world_id` by `ticks` simulation steps, dropping the expired ones (call it once per update of
// the world, before that update records new markers).
void Gizmo_AgeCollisionMarkers(EntityId world_id, int ticks);
// The 3D counterpart of the two calls above, for after each World3d_Update of `world`: ages that world's markers by the
// steps the update ran, and adds one for each touch that began in it.
void Gizmo_UpdateCollisionMarkers3d(struct World3d *world);
// The live markers of every world (valid until the next change), and how many.
const CollisionMarker *Gizmo_CollisionMarkers(int *out_count);
// A marker's drawing colour: the marker colour, fading out over its life.
ColourRgba Gizmo_CollisionMarkerColour(const CollisionMarker *marker);
#endif // !ENTITY_GIZMOS_H
