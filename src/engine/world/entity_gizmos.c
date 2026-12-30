/**********************************************************************************************
*
*   OBJECT GIZMOS MODULE - implementation
*
*   Owns the enabled-state of the per-object inspection overlays (axes / hull / AABB). Moved out
*   of the debug-overlay system so these entity annotations live with the world layer that draws
*   them. Defaults preserve the previous behaviour: all gizmos start disabled.
*
**********************************************************************************************/
#include "world/entity_gizmos.h"

#include "world/world.h"
#include "world/world3d.h" // World3d_Events
#include "world/collider_view.h" // GIZMO_HULL is the collider view's state

// Per-gizmo enabled flags. Axes/hull/AABB default false, matching the previous debug-overlay
// defaults. Collision markers now also default FALSE (switched on from the toolbar when wanted).
static bool axes_gizmo_enabled = false;
static bool aabb_gizmo_enabled = false;
static bool collisions_gizmo_enabled = false;
static bool cells_gizmo_enabled = false;
static bool names_gizmo_enabled = false;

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
    case GIZMO_NAMES:
        names_gizmo_enabled = !names_gizmo_enabled;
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
    case GIZMO_NAMES:
        return names_gizmo_enabled;
    default:
        return 0;
    }
}

// The collision markers of every world: a fixed list, oldest first, compacted as markers expire.
static CollisionMarker collision_markers[GIZMO_COLLISION_MARKER_MAX];
static int collision_marker_count = 0;
void Gizmo_AddCollisionMarker(EntityId world_id, Vector3d point, Vector3d normal)
{
    if (!collisions_gizmo_enabled)
    {
        return; // Off: nothing is recorded (the markers left simply expire)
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
    collision_markers[collision_marker_count++] =
        (CollisionMarker){.world_id = world_id, .point = point, .normal = normal, .ticks_left = GIZMO_COLLISION_MARKER_TICKS};
}
void Gizmo_AgeCollisionMarkers(EntityId world_id, int ticks)
{
    // An in-place compaction: `kept` is the write position, the loop the read position. Order is kept.
    int kept = 0;
    for (int i = 0; i < collision_marker_count; i++)
    {
        CollisionMarker marker = collision_markers[i];
        if (marker.world_id == world_id)
        {
            marker.ticks_left -= ticks;
            if (marker.ticks_left <= 0)
            {
                continue;
            }
        }
        collision_markers[kept++] = marker;
    }
    collision_marker_count = kept;
}
void Gizmo_UpdateCollisionMarkers3d(struct World3d *world)
{
    if (!world)
    {
        return;
    }
    const EntityId world_id = world->base.grid_space.object.id;
    // Age by the fixed steps the update ran (not by frames), so a marker lasts the same simulated time at any frame rate.
    Gizmo_AgeCollisionMarkers(world_id, world->steps_last_update);
    int event_count = 0;
    const World3dEvent *events = World3d_Events(world, &event_count);
    for (int i = 0; i < event_count; i++)
    {
        if (events[i].begin)
        {
            Gizmo_AddCollisionMarker(world_id, events[i].point, events[i].normal);
        }
    }
}
const CollisionMarker *Gizmo_CollisionMarkers(int *out_count)
{
    *out_count = collision_marker_count;
    return collision_markers;
}
ColourRgba Gizmo_CollisionMarkerColour(const CollisionMarker *marker)
{
    ColourRgba colour = {255, 170, 60, 255};
    colour.a = (unsigned char)((255 * marker->ticks_left) / GIZMO_COLLISION_MARKER_TICKS);
    return colour;
}