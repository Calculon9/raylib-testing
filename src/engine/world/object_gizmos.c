/**********************************************************************************************
*
*   OBJECT GIZMOS MODULE - implementation
*
*   Owns the enabled-state of the per-object inspection overlays (axes / hull / AABB). Moved out
*   of the debug-overlay system so these entity annotations live with the world layer that draws
*   them. Defaults preserve the previous behaviour: all gizmos start disabled.
*
**********************************************************************************************/
#include "world/object_gizmos.h"

#include "world/world.h"   // World2d::world3d
#include "world/world3d.h" // World3d_Events
#include "world/collider_view.h" // GIZMO_HULL is the collider view's state

// Per-gizmo enabled flags. Axes/hull/AABB default false, matching the previous debug-overlay
// defaults. Collision markers now also default FALSE (switched on from the toolbar when wanted).
static bool axes_gizmo_enabled = false;
static bool aabb_gizmo_enabled = false;
static bool collisions_gizmo_enabled = false;
static bool cells_gizmo_enabled = false;

// Flip a gizmo's enabled state. Unknown ids are ignored.
void ToggleGizmo(GizmoId gizmo_id)
{
    switch (gizmo_id)
    {
    case GIZMO_AXES:
        axes_gizmo_enabled = !axes_gizmo_enabled;
        break;
    case GIZMO_HULL:
        ColliderView_Cycle(); // The hull gizmo is the collider view: LOOK -> BOTH -> COLLIDER -> LOOK
        break;
    case GIZMO_AABB:
        aabb_gizmo_enabled = !aabb_gizmo_enabled;
        break;
    case GIZMO_COLLISIONS:
        collisions_gizmo_enabled = !collisions_gizmo_enabled;
        break;
    case GIZMO_CELLS:
        cells_gizmo_enabled = !cells_gizmo_enabled;
        break;
    default:
        break;
    }
}

// Return non-zero when the gizmo is enabled, 0 otherwise (including unknown ids).
ColourRgba Gizmo_MatterCellColour(int material)
{
    // Material 1 is the gizmo's warm amber; the others step round the colour wheel in clear, light hues that stay apart
    // from the selection's cyan and the collider's green.
    static const ColourRgba colours[15] = {
        {255, 210, 110, 255}, {255, 110, 110, 255}, {120, 160, 255, 255}, {230, 120, 255, 255}, {255, 255, 255, 255},
        {255, 150, 60, 255},  {170, 120, 90, 255},  {255, 120, 190, 255}, {150, 150, 150, 255}, {200, 255, 90, 255},
        {110, 110, 200, 255}, {255, 235, 0, 255},   {180, 60, 60, 255},   {90, 200, 200, 255},  {200, 170, 255, 255},
    };
    return colours[(material >= 1 && material <= 15) ? material - 1 : 0];
}

int IsGizmoEnabled(GizmoId gizmo_id)
{
    switch (gizmo_id)
    {
    case GIZMO_AXES:
        return axes_gizmo_enabled;
    case GIZMO_HULL:
        return ColliderView_ShowsAll(); // On in BOTH and COLLIDER (every collider outlined)
    case GIZMO_AABB:
        return aabb_gizmo_enabled;
    case GIZMO_COLLISIONS:
        return collisions_gizmo_enabled;
    case GIZMO_CELLS:
        return cells_gizmo_enabled;
    default:
        return 0;
    }
}

// The 3D worlds' collision markers: a fixed list, oldest first, compacted as markers expire.
static CollisionMarker3d collision_markers[GIZMO_COLLISION_MARKER_MAX];
static int collision_marker_count = 0;

void Gizmo_UpdateCollisionMarkers3d(struct World2d *world)
{
    if (!world || !world->world3d)
    {
        return;
    }
    // Age this world's markers and drop the expired ones, keeping the rest in order (an in-place compaction: `kept` is
    // the write position, the loop the read position).
    int kept = 0;
    for (int i = 0; i < collision_marker_count; i++)
    {
        CollisionMarker3d marker = collision_markers[i];
        if (marker.world3d == world->world3d && --marker.ticks_left <= 0)
        {
            continue;
        }
        collision_markers[kept++] = marker;
    }
    collision_marker_count = kept;
    if (!collisions_gizmo_enabled)
    {
        return; // Off: nothing is recorded (the markers left simply expire)
    }
    int event_count = 0;
    const World3dEvent *events = World3d_Events(world->world3d, &event_count);
    for (int i = 0; i < event_count; i++)
    {
        if (!events[i].begin)
        {
            continue;
        }
        if (collision_marker_count == GIZMO_COLLISION_MARKER_MAX)
        {
            // Full: the oldest goes (shift everything down one).
            for (int k = 1; k < collision_marker_count; k++)
            {
                collision_markers[k - 1] = collision_markers[k];
            }
            collision_marker_count--;
        }
        collision_markers[collision_marker_count++] = (CollisionMarker3d){
            .world3d = world->world3d,
            .point = events[i].point,
            .normal = events[i].normal,
            .ticks_left = GIZMO_COLLISION_MARKER_TICKS,
        };
    }
}

const CollisionMarker3d *Gizmo_CollisionMarkers3d(int *out_count)
{
    *out_count = collision_marker_count;
    return collision_markers;
}
