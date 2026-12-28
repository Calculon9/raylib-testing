/**********************************************************************************************
*
TRANSFORM GIZMO MODULE (implementation)
*
**********************************************************************************************/
#include "editor/transform_gizmo.h"

#include <math.h>

#include "camera/camera.h"            // Camera_ProjectPoint3d, Camera_ScreenRay
#include "input/drag_interaction.h"   // The game drag context (capture of a handle)
#include "math/cvectors3d.h"
#include "raylib.h"                   // IsKeyPressed / SetExitKey (Esc cancels a drag instead of closing the game), DEG2RAD
#include "physics/body2d.h"        // Body2d_SyncRotation
#include "system/graphics_settings.h" // The tool's snap and pivot options
#include "system/command_system.h"    // EnqueueMoveBody3d
#include "system/gfx2d.h"             // Gfx2d_DrawLine / Gfx2d_DrawCircle
#include "editor/undo.h"              // Undo_NoteEdit (a handle drag is an undo step)
#include "editor/geometry_editor.h"   // GeometryEditor_ReshapeEntity (a 2D body's scaled outline)
#include "entities/entity_registry.h" // EntityRegistry_GetExtrusion (a 2D body's height to scale)
#include "entities/extrusion.h"       // ExtrusionComponent
#include "math/geometry.h"            // MAX_SHAPE_VERTICES
#include "system/systems.h"           // WorldSystem_PlaceEntity
#include "system/ui/body3d_fields.h"  // Body3dFields_SelectedBody
#include "system/ui/collider2d_fields.h" // Collider2dFields_ActivePiece (a 2D body's piece, edited on its own)
#include "world/world2d_internal.h"     // RemapEntityInASpace (a scaled 2D body's cell occupancy)
#include "system/ui_system.h"         // UIState_GetSelectedBody2d
#include "system/viewport_system.h"   // game_viewport
#include "world/universe.h"           // G_Universe, Universe_GetBody2d, Universe_GetWorldById
#include "world/target_resolver.h"    // Target_ProjectWorldPoint (shared with the marquee)
#include "world/world3d.h"            // World3d_GetBody, World3d_RayToLocal, World3d_LocalToRootMatrix

// Handle size on screen and how near the pointer must be to grab one (window pixels).
#define GIZMO_SCREEN_LENGTH 80.0f
#define GIZMO_PICK_DISTANCE 8.0f
#define GIZMO_MIN_ARROW_PIXELS 12.0f // An arrow shorter than this on screen points (nearly) at the camera: hidden
#define GIZMO_RING_SEGMENTS 48
// The snap steps (move, turn, scale) and whether snapping is always on are the transform tool's options (GraphicsToolSetting).


#define GIZMO_MIN_SCALE 0.05f        // The smallest ratio a scale drag gives (a size never reaches zero or turns over)
#define GIZMO_SCALE_BOX_HALF 5.0f    // Half the side of a SCALE axis end's square (window pixels)
#define GIZMO_CENTRE_HALF 8.0f       // Half the side of the SCALE centre square (window pixels)

// Handle ids: an axis (0 x, 1 y, 2 z; an arrow in MOVE, a ring in ROTATE, a line ending in a square in SCALE), the
// level-plane square (MOVE) or the centre square (SCALE: scales evenly). The last two share an id: one mode has each.
enum
{
    GIZMO_HANDLE_NONE = -1,
    GIZMO_HANDLE_PLANE = 3,
    GIZMO_HANDLE_CENTRE = 3
};

// What the tool acts on this frame: the selection's primary object in its world, or one piece of it (PIECE EDITING).
typedef struct GizmoTarget
{
    bool is_body;
    EntityId id;
    World *world;
    Body3d *body;          // A 3D body (is_body)
    Body2d *entity;   // A 2D body (!is_body)
    int piece;             // The piece edited on its own (Body3dFields_ / Collider2dFields_ActivePiece), or -1 for the whole object
    float piece_angle;     // A 2D body's piece: its turn in the world (radians), else unused
    Vector3d centre;       // World-local: a body's position (or its piece's centre), an entity's (anchor x, anchor y, height)
    Quaternion3d orientation; // A body's turn (or its piece's, in the world); identity for an entity
    float length;          // The handles' length in world-local units (GIZMO_SCREEN_LENGTH on screen)
    Vector3d axes[3];      // The handles' x, y and z: the world's, or in LOCAL space the object's own (unit, world-local)
} GizmoTarget;

// Most selected objects one drag carries along with the primary (each body move is a queued command).
#define GIZMO_MAX_MEMBERS 64

// One selected object a drag moves, turns or scales, as it stood at the grab.
typedef struct GizmoMember
{
    EntityId id;
    bool is_body;
    Vector3d start_centre;
    Quaternion3d start_orientation; // A body
    float start_rotation;           // An entity (radians about z)
    Vector3d start_size;            // A body: its full size along its own axes. An entity: z its extrusion's height (0: none)
    int vertex_count;               // An entity: its outline's corners, kept in s_member_vertices[member index]
} GizmoMember;

// SCALE: each entity member's outline at the grab (its own unturned axes, from its anchor), so every frame scales it
// from these and a drag never drifts. One row per member slot, outside GizmoDrag to keep that small to copy.
static Vector2d s_member_vertices[GIZMO_MAX_MEMBERS][MAX_SHAPE_VERTICES];
// SCALE: each entity member's collider at the grab, so an edited (custom) collider is scaled with the outline from it.
static Collider2d s_member_colliders[GIZMO_MAX_MEMBERS];

// A drag in progress: the handle, the object (by id) and how it stood at the grab, and the grab's own measure
// (the distance along the arrow, the point on the plane, or the angle round the ring).
typedef struct GizmoDrag
{
    int handle;
    EntityId id;
    bool is_body;
    int piece;                      // The piece dragged on its own, or -1 for the whole object (GizmoTarget.piece)
    Vector3d start_centre;
    Quaternion3d start_orientation; // A body (or its piece, in the world)
    float start_rotation;           // An entity (radians about z)
    Vector3d start_size;            // SCALE: the body's (or piece's) full size along its own axes at the grab
    float grab_along;               // MOVE / SCALE arrow: the grab's distance along it from the start centre
    Vector2d grab_pixel;            // SCALE centre: where the pointer grabbed it (window pixels)
    Vector3d grab_point;            // MOVE plane: the grab's point on the level plane
    float last_angle;               // ROTATE: the pointer's angle round the ring last frame
    float swept;                    // ROTATE: the angle swept since the grab (unwrapped, so it can pass a half turn)
    Vector3d axes[3];               // The handles' axes at the grab (the drag measures along these)
    bool has_bounds;                // Whether start_low / start_high hold the primary's bounds (a whole object, not a piece)
    Vector3d start_low;             // The primary's world-local bounds at the grab (the box aligned with the world's axes),
    Vector3d start_high;            // which cell snapping puts on the cell lines
    World *world;                 // The primary's world (only members in it are carried along)
    GizmoMember members[GIZMO_MAX_MEMBERS]; // The primary first, then the rest of the selection in that world
    int member_count;
} GizmoDrag;

static TransformGizmoMode s_mode = TRANSFORM_GIZMO_OFF;
static bool s_local = false; // LOCAL space: the handles follow the primary object's own axes
static GizmoDrag s_drag = {.handle = GIZMO_HANDLE_NONE};
static Vector2d s_pointer = {0.0f, 0.0f}; // The pointer last frame (for the hover colour)

static const Vector3d s_axes[3] = {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}};

TransformGizmoMode TransformGizmo_GetMode(void)
{
    return s_mode;
}

void TransformGizmo_CycleMode(void)
{
    s_mode = (TransformGizmoMode)(((int)s_mode + 1) % TRANSFORM_GIZMO_MODE_COUNT);
    DragInteractionState *drag = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
    if (drag && drag->has_capture && drag->target_kind == DRAG_TARGET_TRANSFORM_HANDLE)
    {
        DragInteraction_ClearCapture(drag);
    }
    s_drag.handle = GIZMO_HANDLE_NONE;
}

bool TransformGizmo_IsLocal(void)
{
    return s_local;
}

void TransformGizmo_ToggleSpace(void)
{
    // Not mid-drag: the drag measures along the axes it grabbed with.
    if (s_drag.handle == GIZMO_HANDLE_NONE)
    {
        s_local = !s_local;
    }
}

// ---- Placement ------------------------------------------------------------------------------------------------------

// The window pixel of world-local point `point` of `world`; false when it is on or behind the camera.
static bool ProjectPoint(const World *world, Vector3d point, Vector2d *out_pixel)
{
    return Target_ProjectWorldPoint(&G_Universe, world, point, out_pixel); // The projection the marquee shares
}

// The pointer's ray at `pixel` in `world`'s local space; false when the world cannot be placed.
static bool PointerRay(const World *world, Vector2d pixel, Ray3d *out)
{
    return World_RayToLocal(world, Camera_ScreenRay(&G_Universe.camera, pixel, game_viewport.tunnel.dest_to_source_mtx),
                              out);
}

// The average centre of the primary `target` and every other selected body or entity in its world (the same members a
// drag carries, up to GIZMO_MAX_MEMBERS): the pivot of a group when the MEDIAN option is on.
static Vector3d SelectionMedian(const GizmoTarget *target)
{
    Vector3d sum = target->centre;
    int count = 1;
    for (int i = 0; i < SelectionSet_Count() && count < GIZMO_MAX_MEMBERS; i++)
    {
        TargetRef ref;
        if (!SelectionSet_Get(i, &ref) || ref.kind != TARGET_KIND_ENTITY || ref.as.entity == target->id)
        {
            continue;
        }
        World3d *world = NULL;
        const Body3d *body = World3d_GetBody(ref.as.entity, &world);
        EntityId world_id = INVALID_ENTITY_ID;
        const Body2d *entity = body ? NULL : Universe_GetBody2d(&G_Universe, ref.as.entity, &world_id);
        if (body && &world->base == target->world)
        {
            sum = VectorSum_3d(sum, body->position);
        }
        else if (entity && Universe_GetWorldById(&G_Universe, world_id) == target->world)
        {
            sum = VectorSum_3d(sum, (Vector3d){entity->anchor_position.x, entity->anchor_position.y, entity->z});
        }
        else
        {
            continue;
        }
        count++;
    }
    return VectorScale_3d(sum, 1.0f / (float)count);
}

// The selection's primary object as a target (a 3D body, else a 2D body), with its centre and handle length; false
// when there is none. The handle length is GIZMO_SCREEN_LENGTH pixels at the centre, measured along x and y.
static bool ResolveTarget(GizmoTarget *out)
{
    *out = (GizmoTarget){.piece = -1, .orientation = IDENTITY_QUATERNION};
    Body3d *body = Body3dFields_SelectedBody();
    if (body)
    {
        World3d *body_world = NULL;
    out->body = World3d_GetBody(body->id, &body_world);
    out->world = body_world ? &body_world->base : NULL;
        out->is_body = out->body != NULL;
        out->id = body->id;
        out->centre = body->position;
        out->orientation = body->orientation;
        // PIECE EDITING (the SHAPE view open): the chosen piece at rest is the target, since an edit changes the rest
        // shape.
        out->piece = out->body ? Body3dFields_ActivePiece(out->body) : -1;
        if (out->piece >= 0)
        {
            const Body3dPiecePose pose = Body3d_RestPiecePose(out->body, out->piece);
            out->centre = pose.position;
            out->orientation = pose.orientation;
        }
    }
    else
    {
        Body2d *selected = UIState_GetSelectedBody2d();
        EntityId world_id = INVALID_ENTITY_ID;
        out->entity = selected ? Universe_GetBody2d(&G_Universe, selected->id, &world_id) : NULL;
        out->world = out->entity ? Universe_GetWorldById(&G_Universe, world_id) : NULL;
        if (out->entity)
        {
            out->id = out->entity->id;
            out->centre = (Vector3d){out->entity->anchor_position.x, out->entity->anchor_position.y, out->entity->z};
            // PIECE EDITING (the SHAPE view open): the chosen collider piece is the target, at its world centre and turn.
            out->piece = Collider2dFields_ActivePiece(out->entity);
            Vector2d piece_centre;
            if (out->piece >= 0 && Collider2dFields_PieceWorldPose(out->entity, out->piece, &piece_centre, &out->piece_angle))
            {
                out->centre = (Vector3d){piece_centre.x, piece_centre.y, out->entity->z};
                out->orientation = Quaternion_FromAxisAngle(s_axes[2], out->piece_angle);
            }
            else
            {
                out->piece = -1;
            }
        }
    }
    if (!out->world || (!out->body && !out->entity))
    {
        return false;
    }
    // MEDIAN: the handles (and so the pivot of a turn or scale) sit at the group's median rather than the primary's.
    // A piece is edited alone, so it keeps its own centre.
    if (out->piece < 0 && GraphicsSettings_Get()->tools[GRAPHICS_TOOL_TRANSFORM_MEDIAN] >= 0.5f)
    {
        out->centre = SelectionMedian(out);
    }
    Vector2d c, px, py;
    if (!ProjectPoint(out->world, out->centre, &c) ||
        !ProjectPoint(out->world, VectorSum_3d(out->centre, s_axes[0]), &px) ||
        !ProjectPoint(out->world, VectorSum_3d(out->centre, s_axes[1]), &py))
    {
        return false;
    }
    const float per_unit = fmaxf(VectorMagnitude_2d(VectorDiff_2d(px, c)), VectorMagnitude_2d(VectorDiff_2d(py, c)));
    out->length = GIZMO_SCREEN_LENGTH / fmaxf(per_unit, 1e-3f);
    // The handles' axes: the world's, or in LOCAL space the object's own (a body's or piece's turned axes; an entity's
    // turn about z). SCALE always uses the object's own: a size or outline is only stretched along them.
    for (int a = 0; a < 3; a++)
    {
        out->axes[a] = s_axes[a];
    }
    const bool own_axes = s_local || s_mode == TRANSFORM_GIZMO_SCALE;
    if (own_axes && (out->is_body || out->piece >= 0))
    {
        // A body's or piece's own turned axes (an entity's piece turns about z, so its axes are x and y turned).
        const Basis3d own = Quaternion_ToBasis(out->orientation);
        out->axes[0] = own.basis_u;
        out->axes[1] = own.basis_v;
        out->axes[2] = own.basis_w;
    }
    else if (own_axes)
    {
        out->axes[0] = VectorNormalize_3d((Vector3d){out->entity->local_axis_x.x, out->entity->local_axis_x.y, 0.0f});
        out->axes[1] = VectorNormalize_3d((Vector3d){out->entity->local_axis_y.x, out->entity->local_axis_y.y, 0.0f});
    }
    return true;
}

// Whether axis `axis` has a handle in the current mode for this target: every arrow and the plane square in MOVE; in
// ROTATE every ring for a body, only z for a 2D body (it turns only about the up axis); in SCALE every axis and the
// centre square for a body, and for a 2D body x, y and the centre square, with z only when it has an extrusion (a
// height to scale).
static bool HasHandle(const GizmoTarget *target, int handle)
{
    if (s_mode == TRANSFORM_GIZMO_MOVE)
    {
        // A 2D body's piece lies in the plane: no height arrow.
        return handle >= 0 && handle <= GIZMO_HANDLE_PLANE && (target->is_body || target->piece < 0 || handle != 2);
    }
    if (s_mode == TRANSFORM_GIZMO_SCALE)
    {
        return handle >= 0 && handle <= GIZMO_HANDLE_CENTRE &&
               (target->is_body || handle != 2 || (target->piece < 0 && EntityRegistry_GetExtrusion(target->id) != NULL));
    }
    return handle >= 0 && handle < 3 && (target->is_body || handle == 2);
}

// The other two of `axes` beside axis `axis` (u, v: a ring round it runs from u toward v).
static void AxesAround(const Vector3d axes[3], int axis, Vector3d *out_u, Vector3d *out_v)
{
    *out_u = axes[(axis + 1) % 3];
    *out_v = axes[(axis + 2) % 3];
}

// The screen outline of a handle as a polyline (`out`, up to GIZMO_RING_SEGMENTS + 1 points; `closed` when the last
// point joins the first): an arrow's two ends, the plane square's four corners, or a ring's points. Points behind the
// camera break it (their count is 0 then). False when the handle is not shown (an arrow seen end-on).
static bool HandleOutline(const GizmoTarget *target, int handle, Vector2d *out, int *out_count, bool *out_closed)
{
    *out_count = 0;
    *out_closed = false;
    const float l = target->length;
    if (s_mode == TRANSFORM_GIZMO_SCALE && handle == GIZMO_HANDLE_CENTRE)
    {
        // A square on screen round the centre (it scales evenly, so it faces the camera whichever way the body turns).
        Vector2d c;
        if (!ProjectPoint(target->world, target->centre, &c))
        {
            return false;
        }
        const float h = GIZMO_CENTRE_HALF;
        out[0] = (Vector2d){c.x - h, c.y - h};
        out[1] = (Vector2d){c.x + h, c.y - h};
        out[2] = (Vector2d){c.x + h, c.y + h};
        out[3] = (Vector2d){c.x - h, c.y + h};
        *out_count = 4;
        *out_closed = true;
        return true;
    }
    if ((s_mode == TRANSFORM_GIZMO_MOVE || s_mode == TRANSFORM_GIZMO_SCALE) && handle < 3)
    {
        if (!ProjectPoint(target->world, target->centre, &out[0]) ||
            !ProjectPoint(target->world, VectorSum_3d(target->centre, VectorScale_3d(target->axes[handle], l)), &out[1]) ||
            VectorMagnitude_2d(VectorDiff_2d(out[1], out[0])) < GIZMO_MIN_ARROW_PIXELS)
        {
            return false;
        }
        *out_count = 2;
        return true;
    }
    if (s_mode == TRANSFORM_GIZMO_MOVE)
    {
        // The square across x and y, from a quarter to two fifths of the arrows' length.
        const float a = 0.25f * l, b = 0.4f * l;
        const float along_x[4] = {a, b, b, a};
        const float along_y[4] = {a, a, b, b};
        for (int i = 0; i < 4; i++)
        {
            const Vector3d corner = VectorSum_3d(VectorScale_3d(target->axes[0], along_x[i]), VectorScale_3d(target->axes[1], along_y[i]));
            if (!ProjectPoint(target->world, VectorSum_3d(target->centre, corner), &out[i]))
            {
                return false;
            }
        }
        *out_count = 4;
        *out_closed = true;
        return true;
    }
    Vector3d u, v;
    AxesAround(target->axes, handle, &u, &v);
    for (int i = 0; i < GIZMO_RING_SEGMENTS; i++)
    {
        const float t = (2.0f * PI * (float)i) / (float)GIZMO_RING_SEGMENTS;
        const Vector3d p = VectorSum_3d(target->centre, VectorSum_3d(VectorScale_3d(u, cosf(t) * l), VectorScale_3d(v, sinf(t) * l)));
        if (!ProjectPoint(target->world, p, &out[i]))
        {
            return false;
        }
    }
    *out_count = GIZMO_RING_SEGMENTS;
    *out_closed = true;
    return true;
}

// The distance from `p` to segment a-b (window pixels).
static float DistanceToSegment(Vector2d p, Vector2d a, Vector2d b)
{
    const Vector2d ab = VectorDiff_2d(b, a);
    const float length_sq = (ab.x * ab.x) + (ab.y * ab.y);
    float t = (length_sq > 1e-9f) ? (((p.x - a.x) * ab.x) + ((p.y - a.y) * ab.y)) / length_sq : 0.0f;
    t = ClampFloat(t, 0.0f, 1.0f);
    return VectorMagnitude_2d(VectorDiff_2d(p, (Vector2d){a.x + (ab.x * t), a.y + (ab.y * t)}));
}

// Whether `p` is inside the convex polygon `points` (either winding).
static bool InsidePolygon(Vector2d p, const Vector2d *points, int count)
{
    int sign = 0;
    for (int i = 0; i < count; i++)
    {
        const Vector2d a = points[i], b = points[(i + 1) % count];
        const float cross = ((b.x - a.x) * (p.y - a.y)) - ((b.y - a.y) * (p.x - a.x));
        const int s = (cross > 0.0f) ? 1 : (cross < 0.0f ? -1 : 0);
        if (s != 0 && sign != 0 && s != sign)
        {
            return false;
        }
        sign = (s != 0) ? s : sign;
    }
    return true;
}

// The handle under `pixel` (GIZMO_HANDLE_NONE for none): the plane square when the pointer is inside it, else the
// arrow or ring nearest within GIZMO_PICK_DISTANCE.
static int PickHandle(const GizmoTarget *target, Vector2d pixel)
{
    Vector2d outline[GIZMO_RING_SEGMENTS + 1];
    int count = 0;
    bool closed = false;
    if (HasHandle(target, GIZMO_HANDLE_PLANE) && HandleOutline(target, GIZMO_HANDLE_PLANE, outline, &count, &closed) &&
        InsidePolygon(pixel, outline, count))
    {
        return GIZMO_HANDLE_PLANE;
    }
    int best = GIZMO_HANDLE_NONE;
    float best_distance = GIZMO_PICK_DISTANCE;
    for (int handle = 0; handle < 3; handle++)
    {
        if (!HasHandle(target, handle) || !HandleOutline(target, handle, outline, &count, &closed))
        {
            continue;
        }
        const int segments = closed ? count : count - 1;
        for (int i = 0; i < segments; i++)
        {
            const float d = DistanceToSegment(pixel, outline[i], outline[(i + 1) % count]);
            if (d <= best_distance)
            {
                best_distance = d;
                best = handle;
            }
        }
    }
    return best;
}

// ---- Dragging -------------------------------------------------------------------------------------------------------

// Where the pointer's ray at `pixel` meets the plane through `point` with normal `normal` (either side); false when it
// runs along it or meets it behind the camera.
static bool RayOnPlane(const World *world, Vector2d pixel, Vector3d point, Vector3d normal, Vector3d *out)
{
    Ray3d ray;
    float t = 0.0f;
    if (!PointerRay(world, pixel, &ray) || !Ray3d_IntersectPlane(ray, (Plane3d){normal, VectorDot_3d(normal, point)}, &t))
    {
        return false;
    }
    *out = Ray3d_PointAt(ray, t);
    return true;
}

// The plane an arrow along `axis` is dragged on: the one holding the axis that faces the camera most (its normal is
// the view direction with its part along the axis taken out). False when the camera looks straight along the axis.
static bool ArrowPlane(const World *world, Vector2d pixel, Vector3d axis, Vector3d *out_normal)
{
    Ray3d ray;
    if (!PointerRay(world, pixel, &ray))
    {
        return false;
    }
    const Vector3d d = VectorNormalize_3d(ray.direction);
    const Vector3d n = VectorDiff_3d(d, VectorScale_3d(axis, VectorDot_3d(d, axis)));
    if (VectorMagnitude_3d(n) < 1e-3f)
    {
        return false;
    }
    *out_normal = VectorNormalize_3d(n);
    return true;
}

// The pointer's distance along arrow `axis` from `origin` (where its ray meets the arrow's plane); false as ArrowPlane.
static bool AlongArrow(const World *world, Vector2d pixel, Vector3d origin, Vector3d axis, float *out)
{
    Vector3d normal, hit;
    if (!ArrowPlane(world, pixel, axis, &normal) || !RayOnPlane(world, pixel, origin, normal, &hit))
    {
        return false;
    }
    *out = VectorDot_3d(VectorDiff_3d(hit, origin), axis);
    return true;
}

// The pointer's angle round ring `axis` about `centre` (radians, from u toward v); false when its ray misses the ring's
// plane (the ring seen edge-on).
static bool AngleRoundRing(const World *world, Vector2d pixel, Vector3d centre, const Vector3d axes[3], int axis,
                           float *out)
{
    Vector3d hit, u, v;
    if (!RayOnPlane(world, pixel, centre, axes[axis], &hit))
    {
        return false;
    }
    AxesAround(axes, axis, &u, &v);
    const Vector3d offset = VectorDiff_3d(hit, centre);
    *out = atan2f(VectorDot_3d(offset, v), VectorDot_3d(offset, u));
    return true;
}

// `value` rounded to the nearest whole `step`.
static float Snap(float value, float step)
{
    return roundf(value / step) * step;
}

// The transform tool's snap steps from its options card: a move in world units, a turn in radians (the option is in
// degrees) and a scale ratio.
static float MoveSnapStep(void)
{
    return GraphicsSettings_Get()->tools[GRAPHICS_TOOL_TRANSFORM_MOVE_SNAP];
}
static float TurnSnapStep(void)
{
    return GraphicsSettings_Get()->tools[GRAPHICS_TOOL_TRANSFORM_TURN_SNAP] * DEG2RAD;
}
static float ScaleSnapStep(void)
{
    return GraphicsSettings_Get()->tools[GRAPHICS_TOOL_TRANSFORM_SCALE_SNAP];
}

// Whether a snapped move goes to the world's cells (the CELLS option) rather than by the move snap step.
static bool SnapToCells(void)
{
    return GraphicsSettings_Get()->tools[GRAPHICS_TOOL_TRANSFORM_CELLS] >= 0.5f;
}

// The world-local box round a whole object, aligned with the world's axes: a 3D body's box round every piece as it
// stands (Body3d_BoundsCorners), a 2D body's outline bounds from its height up to its extrusion's top. False for a
// piece edited on its own (its move snaps by the step).
static bool TargetBounds(const GizmoTarget *target, Vector3d *out_low, Vector3d *out_high)
{
    if (target->piece >= 0)
    {
        return false;
    }
    if (target->is_body)
    {
        Vector3d corners[8];
        Body3d_BoundsCorners(target->body, corners);
        Vector3d low = corners[0];
        Vector3d high = corners[0];
        for (int i = 1; i < 8; i++)
        {
            low = (Vector3d){fminf(low.x, corners[i].x), fminf(low.y, corners[i].y), fminf(low.z, corners[i].z)};
            high = (Vector3d){fmaxf(high.x, corners[i].x), fmaxf(high.y, corners[i].y), fmaxf(high.z, corners[i].z)};
        }
        *out_low = low;
        *out_high = high;
        return true;
    }
    const Body2d *entity = target->entity;
    const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(entity->id);
    *out_low = (Vector3d){entity->bounds_origin.x, entity->bounds_origin.y, entity->z};
    *out_high = (Vector3d){entity->bounds_origin.x + entity->bounds_size.x, entity->bounds_origin.y + entity->bounds_size.y,
                           entity->z + (extrusion ? extrusion->height : 0.0f)};
    return true;
}

// CELL SNAPPING: the move `distance` along world axis `axis` (0 x, 1 y, 2 z) adjusted so the primary's side nearer to a
// cell line lands on it. A world's cells are one local unit across (lattice cell (i, j) spans [i, i + 1]), and its
// layers one unit tall, so the cell lines are the whole numbers. Whichever of the low and high sides needs the smaller
// correction wins, so a thin wall goes flush against a line from either side.
static float SnapAlongToCells(int axis, float distance)
{
    const float low = VectorComponent_3d(s_drag.start_low, axis) + distance;
    const float high = VectorComponent_3d(s_drag.start_high, axis) + distance;
    const float to_low = roundf(low) - low;
    const float to_high = roundf(high) - high;
    return distance + ((fabsf(to_low) <= fabsf(to_high)) ? to_low : to_high);
}

// A snapped move's distance along handle axis `handle`: to the cells when the CELLS option is on and the axis is one of
// the world's (with LOCAL axes turned, or a piece on its own, it snaps by the step instead), else by the step.
static float SnapMove(int handle, float distance)
{
    const Vector3d axis = s_drag.axes[handle];
    const bool world_axis = VectorDot_3d(axis, s_axes[handle]) > 0.9999f;
    if (SnapToCells() && s_drag.has_bounds && world_axis)
    {
        return SnapAlongToCells(handle, distance);
    }
    return Snap(distance, MoveSnapStep());
}

// Whether a drag snaps: Ctrl snaps, unless the SNAP option is on, which snaps always and lets Ctrl turn it off.
static bool SnapActive(bool ctrl_down)
{
    const bool always = GraphicsSettings_Get()->tools[GRAPHICS_TOOL_TRANSFORM_SNAP] >= 0.5f;
    return always != ctrl_down;
}

// Put a member at `centre` turned to `orientation` (a body) or `rotation` (an entity, about z), held still: a body
// through CMD_MOVE_BODY3D, an entity through its drag's placement with its height and turn set as the Transform card
// sets them (a height is never below the ground). Nothing when it is gone or has left the drag's world.
static void PlaceMember(const GizmoMember *member, Vector3d centre, Quaternion3d orientation, float rotation)
{
    if (member->is_body)
    {
        World3d *world = NULL;
        if (World3d_GetBody(member->id, &world) && &world->base == s_drag.world)
        {
            MoveBody3dCommand move = {.body_id = member->id, .position = centre, .orientation = orientation};
            EnqueueMoveBody3d(&move);
        }
        return;
    }
    EntityId world_id = INVALID_ENTITY_ID;
    Body2d *entity = Universe_GetBody2d(&G_Universe, member->id, &world_id);
    World *world = entity ? Universe_GetWorldById(&G_Universe, world_id) : NULL;
    if (!entity || world != s_drag.world)
    {
        return;
    }
    entity->rotation = rotation;
    Body2d_SyncRotation(entity);
    entity->angular_velocity = 0.0f;
    entity->z = fmaxf(centre.z, 0.0f);
    entity->vz = 0.0f;
    WorldSystem_PlaceEntity(entity, World_As2d(world), (Vector2d){centre.x, centre.y});
}

// The drag's members: the primary `target` first, then every other selected entity or body in the same world (up to
// GIZMO_MAX_MEMBERS), each as it stands now.
static void GatherMembers(const GizmoTarget *target)
{
    s_drag.world = target->world;
    s_drag.member_count = 0;
    s_drag.members[s_drag.member_count++] = (GizmoMember){
        .id = target->id, .is_body = target->is_body, .start_centre = target->centre,
        .start_orientation = target->is_body ? target->body->orientation : IDENTITY_QUATERNION,
        .start_rotation = target->is_body ? 0.0f : target->entity->rotation};
    for (int i = 0; i < SelectionSet_Count() && s_drag.member_count < GIZMO_MAX_MEMBERS; i++)
    {
        TargetRef ref;
        if (!SelectionSet_Get(i, &ref) || ref.kind != TARGET_KIND_ENTITY || ref.as.entity == target->id)
        {
            continue;
        }
        World3d *world = NULL;
        const Body3d *body = World3d_GetBody(ref.as.entity, &world);
        if (body && &world->base == target->world)
        {
            s_drag.members[s_drag.member_count++] = (GizmoMember){.id = body->id, .is_body = true,
                                                                  .start_centre = body->position,
                                                                  .start_orientation = body->orientation};
            continue;
        }
        EntityId world_id = INVALID_ENTITY_ID;
        const Body2d *entity = body ? NULL : Universe_GetBody2d(&G_Universe, ref.as.entity, &world_id);
        if (entity && Universe_GetWorldById(&G_Universe, world_id) == target->world)
        {
            s_drag.members[s_drag.member_count++] = (GizmoMember){
                .id = entity->id, .start_centre = (Vector3d){entity->anchor_position.x, entity->anchor_position.y, entity->z},
                .start_orientation = IDENTITY_QUATERNION, .start_rotation = entity->rotation};
        }
    }
    // What a scale works from: each body's size, each entity's outline and extrusion height, as they are at the grab.
    for (int i = 0; i < s_drag.member_count; i++)
    {
        GizmoMember *member = &s_drag.members[i];
        if (member->is_body)
        {
            const Body3d *body = World3d_GetBody(member->id, NULL);
            member->start_size = body ? Body3dFields_BodySize(body) : ZERO_VECTOR_3D;
            continue;
        }
        const Body2d *entity = Universe_GetBody2d(&G_Universe, member->id, NULL);
        const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(member->id);
        const size_t count = entity ? entity->surface.surface_vectors.count : 0;
        member->start_size = (Vector3d){0.0f, 0.0f, extrusion ? extrusion->height : 0.0f};
        member->vertex_count = (count <= MAX_SHAPE_VERTICES) ? (int)count : 0;
        if (entity)
        {
            s_member_colliders[i] = entity->collider;
        }
        for (int v = 0; v < member->vertex_count; v++)
        {
            s_member_vertices[i][v] = ((const Vector2d *)entity->surface.surface_vectors.items)[v];
        }
    }
}

// Move every member by `offset` (world-local), each keeping its turn.
static void MoveMembers(Vector3d offset)
{
    Undo_NoteEdit(); // The handle drag's step (its press snapshot) is taken by its first move
    for (int i = 0; i < s_drag.member_count; i++)
    {
        const GizmoMember *member = &s_drag.members[i];
        PlaceMember(member, VectorSum_3d(member->start_centre, offset), member->start_orientation, member->start_rotation);
    }
}

// Turn every member by `turn` radians about the world-local unit axis `axis` through the pivot (the handles' centre): each centre
// swings round it and each body's orientation is turned by it (pre-multiplied, so the turn is about that axis however
// the body stood). An entity turns only about the up axis, so its own rotation follows the turn's part about z.
static void TurnMembers(Vector3d axis, float turn)
{
    Undo_NoteEdit();
    const Quaternion3d q = Quaternion_FromAxisAngle(axis, turn);
    const Vector3d pivot = s_drag.start_centre; // The handles' centre: the primary's, or the group's median
    const float about_z = (fabsf(axis.z) > 0.999f) ? (axis.z > 0.0f ? turn : -turn) : 0.0f;
    for (int i = 0; i < s_drag.member_count; i++)
    {
        const GizmoMember *member = &s_drag.members[i];
        const Vector3d centre = VectorSum_3d(pivot, Quaternion_RotateVector(q, VectorDiff_3d(member->start_centre, pivot)));
        PlaceMember(member, centre, Quaternion_Multiply(q, member->start_orientation), member->start_rotation + about_z);
    }
}

// PIECE EDITING: put the dragged piece of `target`'s body at `centre` (world-local), turned to `orientation` (in the
// world) and sized `size` (its own axes). Absolute from the grab, so repeated frames never drift; the other pieces
// stay where they are (Body3dFields_PlacePiece).
static void PlaceDragPiece(const GizmoTarget *target, Vector3d centre, Quaternion3d orientation, Vector3d size,
                           float angle)
{
    Undo_NoteEdit();
    if (target->is_body)
    {
        Body3dFields_PlacePiece(target->body, s_drag.piece, centre, orientation, size);
    }
    else
    {
        // A 2D body's piece: the centre's x and y, the turn about z (`angle`, radians in the world) and the size's x
        // and y (Collider2dFields_PlacePiece).
        Collider2dFields_PlacePiece(target->entity, s_drag.piece, (Vector2d){centre.x, centre.y}, angle,
                                    (Vector2d){size.x, size.y});
    }
}

// SCALE: the ratio of the pointer at `pixel` to the grab for the dragged handle of `target`: along an axis, the
// pointer's distance along it over the grab's; for the centre square, one handle length of drag right or up doubles it
// and left or down shrinks it. Ctrl snaps to tenths; never below GIZMO_MIN_SCALE. False when the pointer's measure
// cannot be taken this frame (the axis seen end-on).
static bool ScaleRatio(const GizmoTarget *target, Vector2d pixel, bool snap, float *out)
{
    float ratio = 1.0f;
    if (s_drag.handle == GIZMO_HANDLE_CENTRE)
    {
        const float drag = (pixel.x - s_drag.grab_pixel.x) - (pixel.y - s_drag.grab_pixel.y); // Screen y runs down
        ratio = 1.0f + (drag / GIZMO_SCREEN_LENGTH);
    }
    else
    {
        float along = 0.0f;
        if (!AlongArrow(target->world, pixel, s_drag.start_centre, s_drag.axes[s_drag.handle], &along))
        {
            return false;
        }
        ratio = along / s_drag.grab_along;
    }
    *out = fmaxf(snap ? Snap(ratio, ScaleSnapStep()) : ratio, GIZMO_MIN_SCALE);
    return true;
}

// The per-axis ratios a scale of `ratio` gives an object: all three for the centre square or a ball (`ball`, which
// keeps its shape whichever handle is dragged), else only the dragged axis (x, y, z in order).
static Vector3d ScaleRatios(float ratio, bool ball)
{
    if (s_drag.handle == GIZMO_HANDLE_CENTRE || ball)
    {
        return (Vector3d){ratio, ratio, ratio};
    }
    float r[3] = {1.0f, 1.0f, 1.0f};
    r[s_drag.handle] = ratio;
    return (Vector3d){r[0], r[1], r[2]};
}

// Whether `body` is a single ball (it can only be scaled evenly).
static bool IsBall(const Body3d *body)
{
    return body->piece_count == 1 && body->pieces[0].shape == BODY3D_SHAPE_SPHERE;
}

// SCALE one entity member (slot `slot`) by `r` along its own axes: its outline's x and y from the grab's, and its
// extrusion's height by z when it has one. False when it is gone or has left the drag's world.
static bool ScaleEntityMember(int slot, Vector3d r)
{
    const GizmoMember *member = &s_drag.members[slot];
    EntityId world_id = INVALID_ENTITY_ID;
    Body2d *entity = Universe_GetBody2d(&G_Universe, member->id, &world_id);
    World *world = entity ? Universe_GetWorldById(&G_Universe, world_id) : NULL;
    // A 2D matter entity's outline is derived from its cells (world/matter_body2d.h): it is not scaled.
    if (!entity || world != s_drag.world || member->vertex_count == 0 || EntityRegistry_GetMatter(member->id))
    {
        return false;
    }
    // The outline is held unturned (the renderer and collision turn it by the entity's axes), so scaling its own x and
    // y is a plain per-component multiply.
    Vector2d scaled[MAX_SHAPE_VERTICES];
    for (int v = 0; v < member->vertex_count; v++)
    {
        scaled[v] = (Vector2d){s_member_vertices[slot][v].x * r.x, s_member_vertices[slot][v].y * r.y};
    }
    if (!GeometryEditor_ReshapeEntity(World_As2d(world), entity, scaled, (size_t)member->vertex_count))
    {
        return false;
    }
    // A collider that follows the outline was refitted by the reshape. An edited (custom) one is scaled from its grab
    // copy about the anchor, and the geometry and space map are updated again for it.
    if (s_member_colliders[slot].custom)
    {
        const Matrix2x2 previous_box = Body2d_SnappedWorldExtent(entity);
        entity->collider = Collider2d_Scaled(&s_member_colliders[slot], (Vector2d){r.x, r.y});
        Body2d_RebuildGeometry(entity);
        RemapEntityInASpace(&world->grid_space.space, entity, previous_box, &World_As2d(world)->cell_occupancy);
    }
    ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(member->id);
    if (extrusion && member->start_size.z > 0.0f)
    {
        extrusion->height = member->start_size.z * r.z;
    }
    return true;
}

// SCALE: scale by `ratio` (ScaleRatio). PIECE EDITING resizes only the dragged piece. Otherwise every member is scaled
// along its own axes (a body's size through Body3dFields_Resize, held still; an entity's outline and extrusion) and its
// centre is moved away from or toward the primary's along the handles' axes by the same ratios, so a group grows or
// shrinks as one about the primary. A member that cannot be scaled (a matter body) is left where it is.
static void ScaleMembers(const GizmoTarget *target, float ratio)
{
    Undo_NoteEdit();
    if (s_drag.piece >= 0)
    {
        // A ball (a 3D sphere piece, a 2D circle piece) keeps its shape whichever handle is dragged.
        const bool round_piece = target->is_body
                                     ? target->body->pieces[s_drag.piece].shape == BODY3D_SHAPE_SPHERE
                                     : target->entity->collider.pieces[s_drag.piece].shape == PIECE2D_CIRCLE;
        const Vector3d r = ScaleRatios(ratio, round_piece);
        const Vector3d size = {s_drag.start_size.x * r.x, s_drag.start_size.y * r.y, s_drag.start_size.z * r.z};
        PlaceDragPiece(target, s_drag.start_centre, s_drag.start_orientation, size, s_drag.start_rotation);
        return;
    }
    const Vector3d pivot = s_drag.start_centre; // The handles' centre: the primary's, or the group's median
    const Vector3d spread = ScaleRatios(ratio, false); // How the group's spacing scales along the handles' axes
    for (int i = 0; i < s_drag.member_count; i++)
    {
        const GizmoMember *member = &s_drag.members[i];
        bool scaled = false;
        if (member->is_body)
        {
            Body3d *body = World3d_GetBody(member->id, NULL);
            const Vector3d r = body ? ScaleRatios(ratio, IsBall(body)) : spread;
            const Vector3d size = {member->start_size.x * r.x, member->start_size.y * r.y, member->start_size.z * r.z};
            scaled = body && Body3dFields_Resize(body, size);
        }
        else
        {
            scaled = ScaleEntityMember(i, spread);
        }
        if (!scaled)
        {
            continue;
        }
        // Its centre's offset from the pivot, measured along each handle axis and scaled by that axis's ratio.
        const Vector3d offset = VectorDiff_3d(member->start_centre, pivot);
        const float along[3] = {spread.x, spread.y, spread.z};
        Vector3d moved = ZERO_VECTOR_3D;
        for (int a = 0; a < 3; a++)
        {
            moved = VectorSum_3d(moved, VectorScale_3d(s_drag.axes[a], VectorDot_3d(offset, s_drag.axes[a]) * along[a]));
        }
        PlaceMember(member, VectorSum_3d(pivot, moved), member->start_orientation, member->start_rotation);
    }
}

// Begin dragging handle `handle` of `target`, grabbed at `pixel`. False when the grab's measure cannot be taken (the
// handle seen edge-on from here).
static bool BeginDrag(const GizmoTarget *target, int handle, Vector2d pixel)
{
    GizmoDrag drag = {.handle = handle, .id = target->id, .is_body = target->is_body, .piece = target->piece,
                      .start_centre = target->centre, .start_orientation = target->orientation,
                      .start_rotation = target->is_body ? 0.0f : target->entity->rotation, .grab_pixel = pixel};
    if (target->is_body)
    {
        drag.start_size = (target->piece >= 0) ? Body3dFields_PieceSize(target->body, target->piece)
                                               : Body3dFields_BodySize(target->body);
    }
    else if (target->piece >= 0)
    {
        // A 2D body's piece: its world turn is what a turn drag adds to, its size is x and y.
        const Vector2d size = Collider2dFields_PieceSize(target->entity, target->piece);
        drag.start_rotation = target->piece_angle;
        drag.start_size = (Vector3d){size.x, size.y, 0.0f};
    }
    for (int a = 0; a < 3; a++)
    {
        drag.axes[a] = target->axes[a];
    }
    drag.has_bounds = TargetBounds(target, &drag.start_low, &drag.start_high);
    bool ok = false;
    if (s_mode == TRANSFORM_GIZMO_SCALE && handle == GIZMO_HANDLE_CENTRE)
    {
        ok = true; // Measured on screen from the grab pixel
    }
    else if (s_mode == TRANSFORM_GIZMO_SCALE)
    {
        // The ratio divides by the grab's distance along the axis, so a grab too near the centre is refused.
        ok = AlongArrow(target->world, pixel, target->centre, drag.axes[handle], &drag.grab_along) &&
             fabsf(drag.grab_along) > 0.05f * target->length;
    }
    else if (s_mode == TRANSFORM_GIZMO_MOVE && handle == GIZMO_HANDLE_PLANE)
    {
        ok = RayOnPlane(target->world, pixel, target->centre, drag.axes[2], &drag.grab_point);
    }
    else if (s_mode == TRANSFORM_GIZMO_MOVE)
    {
        ok = AlongArrow(target->world, pixel, target->centre, drag.axes[handle], &drag.grab_along);
    }
    else
    {
        ok = AngleRoundRing(target->world, pixel, target->centre, drag.axes, handle, &drag.last_angle);
    }
    if (ok)
    {
        s_drag = drag;
        GatherMembers(target); // (Unused by a piece drag, which acts on the piece alone)
    }
    return ok;
}

// Carry the drag on to the pointer at `pixel` (Ctrl snaps). False when the dragged object is no longer the target.
static bool UpdateDrag(const GizmoTarget *target, Vector2d pixel, bool snap)
{
    if (target->id != s_drag.id || target->is_body != s_drag.is_body || target->piece != s_drag.piece)
    {
        return false;
    }
    const Vector3d start = s_drag.start_centre;
    if (s_mode == TRANSFORM_GIZMO_SCALE)
    {
        float ratio = 1.0f;
        if (ScaleRatio(target, pixel, snap, &ratio))
        {
            ScaleMembers(target, ratio);
        }
        return true;
    }
    if (s_mode == TRANSFORM_GIZMO_MOVE)
    {
        Vector3d offset = ZERO_VECTOR_3D;
        if (s_drag.handle == GIZMO_HANDLE_PLANE)
        {
            Vector3d hit;
            if (!RayOnPlane(target->world, pixel, start, s_drag.axes[2], &hit))
            {
                return true; // Edge-on from here: it stays put this frame
            }
            // Across the plane only (its x and y), snapped along each of them.
            const Vector3d moved = VectorDiff_3d(hit, s_drag.grab_point);
            float along_x = VectorDot_3d(moved, s_drag.axes[0]);
            float along_y = VectorDot_3d(moved, s_drag.axes[1]);
            if (snap)
            {
                along_x = SnapMove(0, along_x);
                along_y = SnapMove(1, along_y);
            }
            offset = VectorSum_3d(VectorScale_3d(s_drag.axes[0], along_x), VectorScale_3d(s_drag.axes[1], along_y));
        }
        else
        {
            float along = 0.0f;
            if (!AlongArrow(target->world, pixel, start, s_drag.axes[s_drag.handle], &along))
            {
                return true;
            }
            float distance = along - s_drag.grab_along;
            distance = snap ? SnapMove(s_drag.handle, distance) : distance;
            offset = VectorScale_3d(s_drag.axes[s_drag.handle], distance);
        }
        if (s_drag.piece >= 0)
        {
            PlaceDragPiece(target, VectorSum_3d(start, offset), s_drag.start_orientation, s_drag.start_size,
                           s_drag.start_rotation);
        }
        else
        {
            MoveMembers(offset);
        }
        return true;
    }
    // ROTATE: the swept angle, unwrapped frame by frame (each step taken the short way round), about the ring's axis.
    float angle = 0.0f;
    if (!AngleRoundRing(target->world, pixel, start, s_drag.axes, s_drag.handle, &angle))
    {
        return true;
    }
    float step = angle - s_drag.last_angle;
    step = (step > PI) ? step - (2.0f * PI) : (step < -PI ? step + (2.0f * PI) : step);
    s_drag.swept += step;
    s_drag.last_angle = angle;
    const float turn = snap ? Snap(s_drag.swept, TurnSnapStep()) : s_drag.swept;
    if (s_drag.piece >= 0)
    {
        // A piece turns about its own centre: only its orientation changes (pre-multiplied, as TurnMembers turns).
        const Quaternion3d q = Quaternion_FromAxisAngle(s_drag.axes[s_drag.handle], turn);
        PlaceDragPiece(target, start, Quaternion_Multiply(q, s_drag.start_orientation), s_drag.start_size,
                       s_drag.start_rotation + turn); // (A 2D piece turns about z only: its ring is the z one)
    }
    else
    {
        TurnMembers(s_drag.axes[s_drag.handle], turn);
    }
    return true;
}

// Cancel the drag in progress: put every member (or the dragged piece) back as it stood at the grab, by the drag's own
// absolute placements with no offset, turn or scale, and drop the undo step the drag's first edit recorded.
static void CancelDrag(const GizmoTarget *target)
{
    if (s_drag.piece >= 0)
    {
        PlaceDragPiece(target, s_drag.start_centre, s_drag.start_orientation, s_drag.start_size, s_drag.start_rotation);
    }
    else if (s_mode == TRANSFORM_GIZMO_SCALE)
    {
        ScaleMembers(target, 1.0f);
    }
    else if (s_mode == TRANSFORM_GIZMO_MOVE)
    {
        MoveMembers(ZERO_VECTOR_3D);
    }
    else
    {
        TurnMembers(s_drag.axes[s_drag.handle], 0.0f);
    }
    Undo_CancelGesture();
}

// While a handle is dragged Esc cancels it, so raylib's exit key (Esc closes the game) is off for that time, as it is
// while a dropdown or the options card is open; back on when the drag has ended, however it ended.
static void UpdateExitKey(bool dragging)
{
    static bool s_exit_key_off = false;
    if (dragging != s_exit_key_off)
    {
        SetExitKey(dragging ? KEY_NULL : KEY_ESCAPE);
        s_exit_key_off = dragging;
    }
}

InputRouteResult TransformGizmo_Update(const InputFrame *input)
{
    if (!input)
    {
        return INPUT_ROUTE_IGNORED;
    }
    s_pointer = input->pointer_position;
    DragInteractionState *drag_ctx = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
    const bool dragging = drag_ctx->has_capture && drag_ctx->target_kind == DRAG_TARGET_TRANSFORM_HANDLE;
    UpdateExitKey(dragging);
    GizmoTarget target;
    const bool has_target = s_mode != TRANSFORM_GIZMO_OFF && ResolveTarget(&target);
    if (dragging)
    {
        if (input->left_released)
        {
            s_drag.handle = GIZMO_HANDLE_NONE;
            return INPUT_ROUTE_HANDLED;
        }
        // Esc or a right click abandons the drag: everything goes back to the grab.
        if (has_target && (input->right_pressed || IsKeyPressed(KEY_ESCAPE)))
        {
            CancelDrag(&target);
            DragInteraction_ClearCapture(drag_ctx);
            s_drag.handle = GIZMO_HANDLE_NONE;
            return INPUT_ROUTE_HANDLED;
        }
        if (!has_target || !UpdateDrag(&target, input->pointer_position, SnapActive(input->ctrl_down)))
        {
            DragInteraction_ClearCapture(drag_ctx);
            s_drag.handle = GIZMO_HANDLE_NONE;
            return INPUT_ROUTE_HANDLED;
        }
        return INPUT_ROUTE_CAPTURED;
    }
    if (!has_target || !(input->left_pressed || (input->left_down && !drag_ctx->has_capture &&
                                                 drag_ctx->pointer_state.left_button_hold_ticks == 1)))
    {
        return INPUT_ROUTE_IGNORED;
    }
    const int handle = PickHandle(&target, input->pointer_position);
    // A press off every handle is not the gizmo's: choosing a piece by click is the selection gesture's (a plain click
    // on a selected body, or Alt+click; see universe_system.c), so it works with the gizmo off or on.
    if (handle == GIZMO_HANDLE_NONE || !BeginDrag(&target, handle, input->pointer_position))
    {
        return INPUT_ROUTE_IGNORED;
    }
    DragInteraction_BeginCapture(drag_ctx, DRAG_TARGET_TRANSFORM_HANDLE, &s_drag, ZERO_VECTOR_2D);
    return INPUT_ROUTE_CAPTURED;
}

bool TransformGizmo_IsDragging(void)
{
    return s_drag.handle != GIZMO_HANDLE_NONE;
}

void TransformGizmo_Draw(void)
{
    GizmoTarget target;
    if (s_mode == TRANSFORM_GIZMO_OFF || !ResolveTarget(&target))
    {
        return;
    }
    static const ColourRgba axis_colours[3] = {{230, 70, 70, 255}, {90, 200, 90, 255}, {80, 140, 255, 255}};
    const ColourRgba active = {253, 249, 0, 255};
    const ColourRgba plane_colour = {230, 230, 230, 255};
    const int hovered = (s_drag.handle != GIZMO_HANDLE_NONE) ? s_drag.handle : PickHandle(&target, s_pointer);
    Vector2d outline[GIZMO_RING_SEGMENTS + 1];
    for (int handle = 0; handle <= GIZMO_HANDLE_PLANE; handle++)
    {
        int count = 0;
        bool closed = false;
        if (!HasHandle(&target, handle) || !HandleOutline(&target, handle, outline, &count, &closed))
        {
            continue;
        }
        const ColourRgba colour = (handle == hovered) ? active : (handle < 3 ? axis_colours[handle] : plane_colour);
        const int segments = closed ? count : count - 1;
        for (int i = 0; i < segments; i++)
        {
            Gfx2d_DrawLine(outline[i], outline[(i + 1) % count], (handle == hovered) ? 4.0f : 3.0f, colour);
        }
        if (s_mode == TRANSFORM_GIZMO_MOVE && handle < 3)
        {
            Gfx2d_DrawCircle(outline[1], 6.0f, colour); // The arrow's head
            Gfx2d_DrawCircleOutline(outline[1], 6.0f, (ColourRgba){0, 0, 0, 255});
        }
        else if (s_mode == TRANSFORM_GIZMO_SCALE && handle < 3)
        {
            // The axis end's square (a scale handle, told apart from a move arrow's round head).
            const float h = GIZMO_SCALE_BOX_HALF;
            const Vector2d origin = {outline[1].x - h, outline[1].y - h};
            Gfx2d_DrawRect(origin, (Vector2d){2.0f * h, 2.0f * h}, colour);
            Gfx2d_DrawRectOutline(origin, (Vector2d){2.0f * h, 2.0f * h}, 1.0f, (ColourRgba){0, 0, 0, 255});
        }
    }
    // The centre, so the pivot of a turn is plain to see.
    Vector2d centre;
    if (ProjectPoint(target.world, target.centre, &centre))
    {
        Gfx2d_DrawCircle(centre, 3.0f, plane_colour);
    }
}
