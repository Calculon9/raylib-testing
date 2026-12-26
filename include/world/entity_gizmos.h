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
    GIZMO_COLLISIONS, // Collision markers: when enabled, each physical collision spawns a short-lived
                      // effect entity at the contact point. Unlike the gizmos above this gates
                      // CREATION (read by world2d_physics.c), not just drawing. Defaults to OFF.
    GIZMO_CELLS,      // The exposed matter-cell faces of each SELECTED matter body, outlined (the 3D view)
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

// ---- Collision markers in 3D worlds -------------------------------------------------------------------------------
// A 3D world's touches are not 2D entities, so its markers are kept here instead: a short list of recent touches
// (a point, the contact normal and an age) that the 3D view draws while GIZMO_COLLISIONS is on.
#define GIZMO_COLLISION_MARKER_TICKS 120 // How long a marker lasts, in world updates (as a 2D marker entity does)
#define GIZMO_COLLISION_MARKER_MAX 64    // Most markers alive at once (the oldest is replaced)
struct World3d;
typedef struct CollisionMarker3d
{
    EntityId world_id;             // The world the touch was in, by id (a world's address moves when another is deleted)
    Vector3d point;                // World-local
    Vector3d normal;               // Unit, from the other side toward the body
    int ticks_left;                // GIZMO_COLLISION_MARKER_TICKS down to 1
} CollisionMarker3d;

// Call once after each World3d_Update of `world`: ages that world's markers by one tick (dropping the expired ones) and,
// while GIZMO_COLLISIONS is on, adds one for each touch that began in that update. Nothing is recorded while it is off.
void Gizmo_UpdateCollisionMarkers3d(struct World3d *world);

// The live markers of every 3D world (valid until the next update), and how many.
const CollisionMarker3d *Gizmo_CollisionMarkers3d(int *out_count);

#endif // !ENTITY_GIZMOS_H
