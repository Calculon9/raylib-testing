#include "editor/geometry_editor.h"

#include "input/drag_interaction.h"
#include "raylib.h"
#include "system/gfx2d.h"
#include "system/systems.h"
#include "system/ui_system.h"
#include "system/viewport_system.h"
#include "world/universe.h"
#include "world/world_internal.h"
#include "world/world3d.h"            // World3d_BodyOfId, World3d_RayToLocal, World3d_LocalToRootMatrix
#include "physics/body3d.h"           // Body3d_Footprint, Body3d_Make
#include "system/ui/body3d_fields.h"  // Body3dFields_SelectedBody
#include "camera/camera.h"            // Camera_ProjectPoint3d, Camera_ScreenRay
#include "editor/undo.h"              // Undo_NoteEdit (a vertex drag is an undo step)
#include "entities/entity_registry.h"  // EntityRegistry_GetMatter (a matter body has no handles)

typedef struct
{
    Newtonoid2d *object;
    int vertex_index;
} VertexHandleTarget;

static VertexHandleTarget vertex_handle_target = {0};

// The footprint corner of a selected 3D body being dragged: the body is kept by id (a body pointer moves when its
// world's body array changes), the corner by its index in the footprint, and `top` says which face's handle was
// grabbed (the drag slides the corner on that face's plane, so it stays under the pointer).
// The handle of a selected 3D body being dragged: a prism outline corner of a box or hull piece, or a corner of a
// convex piece (`corner_mode`). The body is kept by id (a body pointer moves when its world's body array changes), the
// corner by its index; `top` says which end of a prism was grabbed (the drag slides the outline corner on that end's
// plane), and `grab_normal` is the direction from the corner back toward the camera at the grab (world-local), the
// plane a convex corner slides on by default.
typedef struct
{
    EntityId body_id;
    int piece;  // Which of its pieces (the SHAPE tab's chosen one when grabbed)
    int corner;
    bool top;
    bool corner_mode;
    Vector3d grab_normal;
} FootprintHandleTarget;

static FootprintHandleTarget footprint_handle_target = {.body_id = INVALID_ENTITY_ID, .corner = -1};

// Pixel radius within which a press grabs a handle (both editors).
#define GEOMETRY_EDITOR_HANDLE_RADIUS 10.0f

// Whether the geometry editor acts on selected_object: the toolbar toggle is on and there is a selection.
static bool GeometryEditor_IsEnabled(const Newtonoid2d *selected_object)
{
    // Geometry editing is gated on the independent UIState flag (driven by the toolbar toggle)
    // AND a live selection: the editor only ever operates on the selected object, so a NULL
    // selection can never be edited. selected_object is already existence-validated by
    // UIState_GetSelectedObject at the call sites, so a NULL check here is equivalent to (and far
    // cheaper than) a universe-wide entity scan.
    return UIState_IsGeometryEditActive() && (selected_object != NULL);
}

static void RefreshObjectGeometry(World2d *world, Newtonoid2d *object,
                                  Matrix2x2 previous_box)
{
    RebuildNewtonoidGeometry(object);

    RemapEntityInASpace(&world->grid_space.space, object, previous_box,
                        &world->cell_occupancy);
}

// The grid-snapped box `object` covers now: taken before its outline changes, so the space map can be moved off the
// cells it used to cover (RemapEntityInASpace).
static Matrix2x2 SnappedBoxOf(const Newtonoid2d *object)
{
    Vector2d corners[4] = {0};
    CalcSnappedAABB_Vertices(object->surface.surface_vectors.items, object->surface.surface_vectors.count,
                             object->anchor_position, corners);
    return CalcAABBCoords_Tight(corners, 4, ZERO_VECTOR_2D);
}

bool GeometryEditor_ReshapeEntity(World2d *world, Newtonoid2d *object, const Vector2d *vertices, size_t count)
{
    if (!world || !object || !vertices || count != object->surface.surface_vectors.count)
    {
        return false;
    }
    const Matrix2x2 previous_box = SnappedBoxOf(object);
    Vector2d *local_vertices = (Vector2d *)object->surface.surface_vectors.items;
    for (size_t index = 0; index < count; index++)
    {
        local_vertices[index] = vertices[index];
    }
    RefreshObjectGeometry(world, object, previous_box);
    // Held still while it is reshaped, as a dragged vertex is.
    object->velocity = ZERO_VECTOR_2D;
    object->acceleration = ZERO_VECTOR_2D;
    object->momentum = ZERO_VECTOR_2D;
    return true;
}

static bool GeometryEditor_TryBeginDrag(World2d *world, Vector2d pixel_coords, Newtonoid2d *object)
{
    if (!GeometryEditor_IsEnabled(object) ||
        object->surface.surface_vectors.count == 0)
    {
        LOG_INFO("Geometry editor hit-test skipped: world=%p object=%p mode=%d view=%d\n",
                 (void *)world, (void *)object, world ? world->mode : -1,
                 G_UIState.active_view);
        return false;
    }

    Matrix3x3 world_to_pixel = ResolveWorldToPixelMatrix(world, &G_Universe.camera);
    Vector2d *vertices = object->surface.surface_vectors.items;
    const float handle_radius = GEOMETRY_EDITOR_HANDLE_RADIUS;

    for (size_t index = 0; index < object->surface.surface_vectors.count; index++)
    {
        Vector2d world_vertex = VectorSum_2d(vertices[index], object->anchor_position);
        Vector2d pixel_vertex = TransformCoordinates(world_to_pixel, world_vertex);
        LOG_INFO("Geometry editor vertex %zu: mouse=(%.1f,%.1f) handle=(%.1f,%.1f)\n",
                 index, pixel_coords.x, pixel_coords.y, pixel_vertex.x, pixel_vertex.y);
        if (VectorWithinDistance_2d(pixel_vertex, pixel_coords, handle_radius))
        {
            vertex_handle_target.object = object;
            vertex_handle_target.vertex_index = (int)index;
            DragInteraction_BeginCapture(
                DragInteraction_GetContext(DRAG_CONTEXT_GAME),
                DRAG_TARGET_VERTEX_HANDLE, &vertex_handle_target, ZERO_VECTOR_2D);
            LOG_INFO("Geometry editor captured vertex handle: index=%d target_kind=%d\n",
                     vertex_handle_target.vertex_index,
                     DragInteraction_GetContext(DRAG_CONTEXT_GAME)->target_kind);
            return true;
        }
    }

    return false;
}

static bool GeometryEditor_UpdateDrag(World2d *world, Vector2d pixel_coords, Newtonoid2d *selected_object)
{
    DragInteractionState *drag_ctx = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
    if (!GeometryEditor_IsEnabled(selected_object))
    {
        DragInteraction_ClearCapture(drag_ctx);
        return false;
    }

    if (!drag_ctx->has_capture ||
        drag_ctx->target_kind != DRAG_TARGET_VERTEX_HANDLE ||
        drag_ctx->target != &vertex_handle_target)
    {
        return false;
    }

    Newtonoid2d *object = vertex_handle_target.object;
    if (!object || object != selected_object ||
        vertex_handle_target.vertex_index < 0 ||
        (size_t)vertex_handle_target.vertex_index >= object->surface.surface_vectors.count)
    {
        DragInteraction_ClearCapture(drag_ctx);
        return false;
    }

    Undo_NoteEdit(); // The vertex drag's step (its press snapshot) is taken by its first move
    Matrix2x2 previous_box = SnappedBoxOf(object);

    Vector2d previous_geometry_center = object->local_geometry_center;
    Vector2d local_coords = ResolvePixelToWorldFrame(world, pixel_coords);
    Vector2d *vertex = &((Vector2d *)object->surface.surface_vectors.items)[vertex_handle_target.vertex_index];
    *vertex = VectorDiff_2d(local_coords, object->anchor_position);

    // Keep the local geometry centered on the anchor while preserving world-space vertex positions.
    RebuildNewtonoidGeometry(object);
    Vector2d center_delta = VectorSum_2d(
        object->local_geometry_center,
        (Vector2d){-previous_geometry_center.x, -previous_geometry_center.y});
    object->anchor_position = VectorSum_2d(object->anchor_position, center_delta);
    Vector2d *local_vertices = (Vector2d *)object->surface.surface_vectors.items;
    for (size_t index = 0; index < object->surface.surface_vectors.count; index++)
    {
        local_vertices[index] = VectorSum_2d(
            local_vertices[index],
            (Vector2d){-center_delta.x, -center_delta.y});
    }
    RefreshObjectGeometry(world, object, previous_box);
    object->velocity = ZERO_VECTOR_2D;
    object->acceleration = ZERO_VECTOR_2D;
    object->momentum = ZERO_VECTOR_2D;
    return true;
}

// ---- Prism outline editing of a selected 3D body (its box or hull piece's footprint) ----------------------------
// A box or hull body is a convex footprint stood up along its own z (Body3d_Footprint), so its editable geometry is
// that footprint's corners, as a 2D entity's is its outline. Each corner has a handle on the bottom and top faces; a
// drag slides the corner across the grabbed face's plane, the body is made again from its params with the new
// footprint (a box becomes a hull on its first edit) and its position is shifted by the centroid's move, so every
// other corner stays where it is in the world. A sphere has no corners and only resizes (its Size field).
// Handles sit on the pieces at REST (Body3d_RestPiecePose): an edit changes the rest shape, so a piece that follows an
// animated mesh segment is edited where it stands at rest, not where the clip has carried it.

// The selected 3D body whose chosen piece's footprint the editor edits (the toggle on and that piece a box or hull),
// or NULL. *out_world (may be NULL) receives its world and *out_piece (may be NULL) the piece's index.
static Body3d *GeometryEditor_SelectedFootprintBody(World2d **out_world, int *out_piece)
{
    if (!UIState_IsGeometryEditActive())
    {
        return NULL;
    }
    Body3d *selected = Body3dFields_SelectedBody();
    const int piece = Body3dFields_SelectedPiece(selected);
    // A matter body's pieces come from its cells, so it has no piece or corner handles.
    if (!selected || selected->pieces[piece].shape == BODY3D_SHAPE_SPHERE ||
        (selected->id != INVALID_ENTITY_ID && EntityRegistry_GetMatter(selected->id)))
    {
        return NULL;
    }
    if (out_piece)
    {
        *out_piece = piece;
    }
    return World3d_BodyOfId(selected->id, out_world);
}

// Footprint corner `point` (the piece's own x, y) on the placed piece's bottom or top face, world-local.
static Vector3d FootprintCornerPoint(const Body3dPiecePose *pose, Vector2d point, bool top)
{
    Basis3d axes = Quaternion_ToBasis(pose->orientation);
    Vector3d across = VectorSum_3d(VectorScale_3d(axes.basis_u, point.x), VectorScale_3d(axes.basis_v, point.y));
    Vector3d up = VectorScale_3d(axes.basis_w, top ? pose->half_extents.z : -pose->half_extents.z);
    return VectorSum_3d(pose->position, VectorSum_3d(across, up));
}

// The window pixel of world-local point `point` in `world` (world-local to root, then the camera's projection, as the
// 3D drawing places it). False when the point is on or behind the camera.
static bool ProjectWorldPoint(const World2d *world, Vector3d point, Vector2d *out_pixel)
{
    Vector4d root = Matrix4x4_MultiplyVector(World3d_LocalToRootMatrix(world),
                                             (Vector4d){point.x, point.y, point.z, 1.0f});
    bool in_front = false;
    *out_pixel = Camera_ProjectPoint3d(&G_Universe.camera, (Vector3d){root.x, root.y, root.z},
                                       game_viewport.tunnel.source_to_dest_mtx, &in_front);
    return in_front;
}

// Whether footprint `points` (count corners, in order) is strictly convex and counter-clockwise: every other corner
// lies strictly to the left of every edge. This keeps a dragged corner from folding the footprint in on itself, which
// Body3d_Make would otherwise mend by quietly dropping corners (and renumbering the rest).
static bool FootprintIsConvex(const Vector2d *points, int count)
{
    for (int edge = 0; edge < count; edge++)
    {
        Vector2d a = points[edge];
        Vector2d b = points[(edge + 1) % count];
        for (int k = 0; k < count; k++)
        {
            if (k == edge || k == (edge + 1) % count)
            {
                continue;
            }
            // The z of (b - a) x (p - a): above 0 when p is to the left of the edge a -> b.
            float turn = ((b.x - a.x) * (points[k].y - a.y)) - ((b.y - a.y) * (points[k].x - a.x));
            if (!(turn > 1e-6f))
            {
                return false;
            }
        }
    }
    return true;
}

// Make `body` again with piece `piece`'s footprint `points` (count corners, convex and counter-clockwise, in the
// piece's own x, y), keeping its id, its other settings and every corner of every piece in its place in the world
// (Body3dFields_RebuildInPlace: Body3d_Make re-centres the footprint on its centroid and the body on its centre of mass,
// and the in-place rebuild moves the body to match). The corners are put back in the given order afterwards (the
// convex hull Body3d_Make takes may start at another corner; the corner set is unchanged, so its centring shift is the
// difference of the corner sums over the count), so the dragged corner keeps its index. Its motion is stopped, as a 2D
// entity's is while its vertices are dragged. False (the body unchanged) when the new footprint is refused.
static bool ReshapeBodyFootprint(Body3d *body, int piece, const Vector2d *points, int count)
{
    Body3dParams params = Body3d_ParamsOf(body);
    Body3dPiece *edited = &params.pieces[piece];
    edited->shape = BODY3D_SHAPE_HULL; // A box's first edit makes it a hull of its four corners
    edited->half_extents = (Vector3d){0.0f, 0.0f, edited->half_extents.z};
    edited->hull_count = count;
    for (int i = 0; i < count; i++)
    {
        edited->hull_points[i] = points[i];
    }
    params.linear_velocity = ZERO_VECTOR_3D;
    params.angular_velocity = ZERO_VECTOR_3D;
    if (!Body3dFields_RebuildInPlace(body, &params))
    {
        return false;
    }
    Body3dPiece *made = &body->pieces[piece];
    if (made->hull_count != count)
    {
        return true; // (A convex footprint keeps every corner, so this does not happen; the body is still whole.)
    }
    Vector2d given_sum = ZERO_VECTOR_2D;
    Vector2d made_sum = ZERO_VECTOR_2D;
    for (int i = 0; i < count; i++)
    {
        given_sum = VectorSum_2d(given_sum, points[i]);
        made_sum = VectorSum_2d(made_sum, made->hull_points[i]);
    }
    Vector2d centroid = {(given_sum.x - made_sum.x) / (float)count, (given_sum.y - made_sum.y) / (float)count};
    for (int i = 0; i < count; i++)
    {
        made->hull_points[i] = VectorDiff_2d(points[i], centroid);
    }
    return true;
}

// Grab the footprint handle of the selected body nearest the pointer at `pixel` (within the handle radius); false
// when none is that close.
static bool GeometryEditor_TryBeginBodyDrag(Vector2d pixel)
{
    World2d *world = NULL;
    int piece = 0;
    Body3d *body = GeometryEditor_SelectedFootprintBody(&world, &piece);
    Vector2d footprint[BODY3D_MAX_HULL_POINTS];
    int count = body ? Body3d_PieceFootprint(&body->pieces[piece], footprint) : 0;
    const Body3dPiecePose pose = body ? Body3d_RestPiecePose(body, piece) : (Body3dPiecePose){0};
    float best_distance = GEOMETRY_EDITOR_HANDLE_RADIUS;
    int best_corner = -1;
    bool best_top = false;
    for (int face = 0; face < 2; face++)
    {
        for (int i = 0; i < count; i++)
        {
            Vector2d handle;
            if (!ProjectWorldPoint(world, FootprintCornerPoint(&pose, footprint[i], face == 1), &handle))
            {
                continue;
            }
            float distance = VectorMagnitude_2d(VectorDiff_2d(handle, pixel));
            if (distance <= best_distance)
            {
                best_distance = distance;
                best_corner = i;
                best_top = (face == 1);
            }
        }
    }
    if (best_corner < 0)
    {
        return false;
    }
    footprint_handle_target = (FootprintHandleTarget){.body_id = body->id, .piece = piece, .corner = best_corner,
                                                      .top = best_top, .corner_mode = false};
    DragInteraction_BeginCapture(DragInteraction_GetContext(DRAG_CONTEXT_GAME), DRAG_TARGET_VERTEX_HANDLE,
                                 &footprint_handle_target, ZERO_VECTOR_2D);
    return true;
}

// Move the grabbed footprint corner to where the pointer's ray at `pixel` meets the grabbed face's plane. A position
// that would make the footprint concave (or fold it) is skipped, so the corner waits at its last good place. False
// (the capture dropped) when the grabbed body is no longer the selected one.
static bool GeometryEditor_UpdateBodyDrag(Vector2d pixel)
{
    DragInteractionState *drag_ctx = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
    World2d *world = NULL;
    int piece = 0;
    Body3d *body = GeometryEditor_SelectedFootprintBody(&world, &piece);
    Vector2d footprint[BODY3D_MAX_HULL_POINTS];
    int count = body ? Body3d_PieceFootprint(&body->pieces[piece], footprint) : 0;
    if (!body || body->id != footprint_handle_target.body_id || piece != footprint_handle_target.piece ||
        footprint_handle_target.corner >= count)
    {
        DragInteraction_ClearCapture(drag_ctx);
        return false;
    }

    // The face's plane: through the grabbed corner, square to the piece's own z.
    const Body3dPiecePose pose = Body3d_RestPiecePose(body, piece);
    Basis3d axes = Quaternion_ToBasis(pose.orientation);
    Vector3d corner = FootprintCornerPoint(&pose, footprint[footprint_handle_target.corner], footprint_handle_target.top);
    Plane3d face = {axes.basis_w, VectorDot_3d(axes.basis_w, corner)};
    Ray3d local;
    float t = 0.0f;
    if (!World3d_RayToLocal(world, Camera_ScreenRay(&G_Universe.camera, pixel, game_viewport.tunnel.dest_to_source_mtx),
                            &local) ||
        !Ray3d_IntersectPlane(local, face, &t))
    {
        return true; // The plane is edge-on or behind the camera from here: the corner stays put
    }
    // The hit point in the piece's own x, y (its offset from the piece's centre along its own axes).
    Vector3d offset = VectorDiff_3d(Ray3d_PointAt(local, t), pose.position);
    footprint[footprint_handle_target.corner] = (Vector2d){VectorDot_3d(offset, axes.basis_u),
                                                           VectorDot_3d(offset, axes.basis_v)};
    if (FootprintIsConvex(footprint, count))
    {
        ReshapeBodyFootprint(body, piece, footprint, count);
    }
    return true;
}

// ---- Corner editing of a convex piece -------------------------------------------------------------------------------
// A convex piece's corners are free 3D points, each with a handle. The mouse gives only a 2D point, so a grabbed corner
// slides on a plane through it: by default the plane facing the camera (as it faced it at the grab); with Shift held
// it moves only up and down (the upright plane through it facing the camera, keeping its x, y); with Ctrl held only
// across at its height (the level plane through it). Each move rebuilds the piece in place (Body3dFields_SetCorner),
// and a move that would stop the corner being a true corner of the solid is refused, so the corner waits at its last
// good place and never drops out or renumbers.

// The pointer's ray at `pixel` in `world`'s local space; false when the world's placement cannot be inverted.
static bool PointerRayInWorld(const World2d *world, Vector2d pixel, Ray3d *out)
{
    return World3d_RayToLocal(world, Camera_ScreenRay(&G_Universe.camera, pixel, game_viewport.tunnel.dest_to_source_mtx),
                              out);
}

// Grab the corner handle of the selected body's convex chosen piece nearest the pointer at `pixel` (within the handle
// radius); false when none is that close.
static bool GeometryEditor_TryBeginCornerDrag(Vector2d pixel)
{
    World2d *world = NULL;
    int piece = 0;
    Body3d *body = GeometryEditor_SelectedFootprintBody(&world, &piece);
    if (!body || body->pieces[piece].shape != BODY3D_SHAPE_CONVEX)
    {
        return false;
    }
    const Body3dPiecePose pose = Body3d_RestPiecePose(body, piece);
    Vector3d corners[2 * BODY3D_MAX_HULL_POINTS];
    const int count = Body3d_PoseCorners(&pose, corners);
    float best_distance = GEOMETRY_EDITOR_HANDLE_RADIUS;
    int best = -1;
    for (int i = 0; i < count; i++)
    {
        Vector2d handle;
        if (ProjectWorldPoint(world, corners[i], &handle) &&
            VectorMagnitude_2d(VectorDiff_2d(handle, pixel)) <= best_distance)
        {
            best_distance = VectorMagnitude_2d(VectorDiff_2d(handle, pixel));
            best = i;
        }
    }
    Ray3d ray;
    if (best < 0 || !PointerRayInWorld(world, pixel, &ray))
    {
        return false;
    }
    footprint_handle_target = (FootprintHandleTarget){.body_id = body->id, .piece = piece, .corner = best,
                                                      .corner_mode = true,
                                                      .grab_normal = VectorNormalize_3d(VectorScale_3d(ray.direction, -1.0f))};
    Body3dFields_SelectCorner(best);
    DragInteraction_BeginCapture(DragInteraction_GetContext(DRAG_CONTEXT_GAME), DRAG_TARGET_VERTEX_HANDLE,
                                 &footprint_handle_target, ZERO_VECTOR_2D);
    return true;
}

// Move the grabbed convex corner to where the pointer's ray meets its plane (see above; Shift: up and down only, Ctrl:
// across only). False (the capture dropped) when the grabbed body or piece is no longer the selected one.
static bool GeometryEditor_UpdateCornerDrag(const InputFrame *input)
{
    DragInteractionState *drag_ctx = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
    World2d *world = NULL;
    int piece = 0;
    Body3d *body = GeometryEditor_SelectedFootprintBody(&world, &piece);
    if (!body || body->id != footprint_handle_target.body_id || piece != footprint_handle_target.piece ||
        body->pieces[piece].shape != BODY3D_SHAPE_CONVEX ||
        !Body3dConvex_Get(body->pieces[piece].convex) ||
        footprint_handle_target.corner >= Body3dConvex_Get(body->pieces[piece].convex)->point_count)
    {
        DragInteraction_ClearCapture(drag_ctx);
        return false;
    }
    const Body3dPiecePose pose = Body3d_RestPiecePose(body, piece);
    Vector3d corners[2 * BODY3D_MAX_HULL_POINTS];
    Body3d_PoseCorners(&pose, corners);
    const Vector3d corner = corners[footprint_handle_target.corner];
    Ray3d ray;
    if (!PointerRayInWorld(world, input->pointer_position, &ray))
    {
        return true;
    }
    // The plane it slides on this frame, through the corner.
    Vector3d normal = footprint_handle_target.grab_normal;
    if (input->ctrl_down)
    {
        normal = (Vector3d){0.0f, 0.0f, 1.0f}; // Level: across at its height
    }
    else if (input->shift_down)
    {
        // Upright, facing the camera: the level part of the view direction (the camera's own plane when looking
        // straight down, where up and down cannot be seen anyway).
        Vector3d level = {ray.direction.x, ray.direction.y, 0.0f};
        if (VectorMagnitude_3d(level) > 1e-4f)
        {
            normal = VectorNormalize_3d(level);
        }
    }
    float t = 0.0f;
    if (!Ray3d_IntersectPlane(ray, (Plane3d){normal, VectorDot_3d(normal, corner)}, &t))
    {
        return true; // The ray runs along the plane or away from it: the corner stays put this frame
    }
    Vector3d target = Ray3d_PointAt(ray, t);
    if (input->shift_down && !input->ctrl_down)
    {
        target = (Vector3d){corner.x, corner.y, target.z}; // Up and down only
    }
    // Into the piece's own axes, from its centre, and applied (refused when it would not stay a corner).
    const Vector3d local = Quaternion_RotateVector(Quaternion_Conjugate(pose.orientation), VectorDiff_3d(target, pose.position));
    Body3dFields_SetCorner(body, piece, footprint_handle_target.corner, local);
    return true;
}

// The corner handles of the selected body's convex chosen piece: the grabbed (or chosen) corner yellow, the others
// white, each with a black rim, as the other handles.
static void GeometryEditor_DrawCornerHandles(const World2d *world, const Body3d *body, int piece)
{
    const Body3dPiecePose pose = Body3d_RestPiecePose(body, piece);
    Vector3d corners[2 * BODY3D_MAX_HULL_POINTS];
    const int count = Body3d_PoseCorners(&pose, corners);
    for (int i = 0; i < count; i++)
    {
        Vector2d handle;
        if (!ProjectWorldPoint(world, corners[i], &handle))
        {
            continue;
        }
        const bool chosen = (i == Body3dFields_SelectedCorner());
        Gfx_DrawCircle(handle, 5.0f, chosen ? (ColourRgba){253, 249, 0, 255} : (ColourRgba){255, 255, 255, 255});
        Gfx_DrawCircleOutline(handle, 5.0f, (ColourRgba){0, 0, 0, 255});
    }
}

// The body editor's input for a selected body's chosen piece: its prism outline handles (a box or hull) or its corner
// handles (a convex piece). A press on a handle grabs it, holding drags it, and the release lets it go. A press
// elsewhere is left to the later stages (selecting, dragging the body).
static InputRouteResult UpdateBodyFootprintEditor(const InputFrame *input)
{
    DragInteractionState *drag_ctx = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
    bool dragging = drag_ctx->has_capture && drag_ctx->target_kind == DRAG_TARGET_VERTEX_HANDLE &&
                    drag_ctx->target == &footprint_handle_target;
    if (dragging)
    {
        const bool still_held = footprint_handle_target.corner_mode ? GeometryEditor_UpdateCornerDrag(input)
                                                                    : GeometryEditor_UpdateBodyDrag(input->pointer_position);
        if (!input->left_released && !still_held)
        {
            return INPUT_ROUTE_HANDLED;
        }
        return input->left_released ? INPUT_ROUTE_HANDLED : INPUT_ROUTE_CAPTURED;
    }
    if (input->left_pressed || (input->left_down && !drag_ctx->has_capture &&
                                drag_ctx->pointer_state.left_button_hold_ticks == 1))
    {
        const bool grabbed = GeometryEditor_TryBeginCornerDrag(input->pointer_position) ||
                             GeometryEditor_TryBeginBodyDrag(input->pointer_position);
        return grabbed ? INPUT_ROUTE_CAPTURED : INPUT_ROUTE_IGNORED;
    }
    return INPUT_ROUTE_IGNORED;
}

void GeometryEditor_DrawBodyHandles(void)
{
    World2d *world = NULL;
    int piece = 0;
    Body3d *body = GeometryEditor_SelectedFootprintBody(&world, &piece);
    if (body && body->pieces[piece].shape == BODY3D_SHAPE_CONVEX)
    {
        GeometryEditor_DrawCornerHandles(world, body, piece);
        return;
    }
    Vector2d footprint[BODY3D_MAX_HULL_POINTS];
    int count = body ? Body3d_PieceFootprint(&body->pieces[piece], footprint) : 0;
    const Body3dPiecePose pose = body ? Body3d_RestPiecePose(body, piece) : (Body3dPiecePose){0};
    for (int face = 0; face < 2; face++)
    {
        for (int i = 0; i < count; i++)
        {
            Vector2d handle;
            if (!ProjectWorldPoint(world, FootprintCornerPoint(&pose, footprint[i], face == 1), &handle))
            {
                continue;
            }
            // As the 2D handles: the grabbed corner yellow, the others white, each with a black rim.
            bool grabbed = footprint_handle_target.body_id == body->id && footprint_handle_target.piece == piece &&
                           footprint_handle_target.corner == i && footprint_handle_target.top == (face == 1);
            ColourRgba colour = grabbed ? (ColourRgba){253, 249, 0, 255} : (ColourRgba){255, 255, 255, 255};
            Gfx_DrawCircle(handle, 5.0f, colour);
            Gfx_DrawCircleOutline(handle, 5.0f, (ColourRgba){0, 0, 0, 255});
        }
    }
}

InputRouteResult UpdateGeometryEditor(World2d *world, const InputFrame *input)
{
    if (!input)
    {
        return INPUT_ROUTE_IGNORED;
    }

    // A selected 3D body (no 2D entity is selected then) edits its footprint instead.
    if (!UIState_GetSelectedObject() && GeometryEditor_SelectedFootprintBody(NULL, NULL))
    {
        return UpdateBodyFootprintEditor(input);
    }

    // Resolve the selection once per frame; every helper below reuses this instead of re-querying.
    Newtonoid2d *selected_object = UIState_GetSelectedObject();
    DragInteractionState *drag_ctx = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
    Vector2d pixel_coords = input->pointer_position;
    bool log_input = (frame_counter.total_frames % 300u) == 0;
    if (log_input)
    {
        LOG_INFO("Editor input begin: down=%d enabled=%d kind=%d target=%p capture=%d hold=%d mouse=(%.1f,%.1f)\n",
                 input->left_down,
                 GeometryEditor_IsEnabled(selected_object),
                 drag_ctx->target_kind,
                 drag_ctx->target,
                 drag_ctx->has_capture,
                 drag_ctx->pointer_state.left_button_hold_ticks,
                 pixel_coords.x,
                 pixel_coords.y);
    }

    if (!GeometryEditor_IsEnabled(selected_object))
    {
        if (drag_ctx->has_capture && drag_ctx->target_kind == DRAG_TARGET_VERTEX_HANDLE)
        {
            DragInteraction_ClearCapture(drag_ctx);
            return INPUT_ROUTE_HANDLED;
        }
        if (log_input)
        {
            LOG_INFO("Editor input end: consumed=0 reason=DISABLED kind=%d target=%p capture=%d hold=%d\n",
                     drag_ctx->target_kind,
                     drag_ctx->target,
                     drag_ctx->has_capture,
                     drag_ctx->pointer_state.left_button_hold_ticks);
        }
        return INPUT_ROUTE_IGNORED;
    }

    if (drag_ctx->has_capture && drag_ctx->target_kind == DRAG_TARGET_VERTEX_HANDLE)
    {
        if (!input->left_released && !GeometryEditor_UpdateDrag(world, pixel_coords, selected_object))
        {
            return INPUT_ROUTE_HANDLED;
        }
        if (log_input)
        {
            LOG_INFO("Editor input end: consumed=1 reason=VERTEX_DRAG kind=%d target=%p capture=%d hold=%d\n",
                     drag_ctx->target_kind,
                     drag_ctx->target,
                     drag_ctx->has_capture,
                     drag_ctx->pointer_state.left_button_hold_ticks);
        }
        return input->left_released ? INPUT_ROUTE_HANDLED : INPUT_ROUTE_CAPTURED;
    }

    if (input->left_pressed || (input->left_down && !drag_ctx->has_capture &&
                                drag_ctx->pointer_state.left_button_hold_ticks == 1))
    {
        bool captured = GeometryEditor_TryBeginDrag(world, pixel_coords, selected_object);
        if (log_input)
        {
            LOG_INFO("Editor input end: consumed=%d reason=PRESS kind=%d target=%p capture=%d hold=%d\n",
                     captured,
                     drag_ctx->target_kind,
                     drag_ctx->target,
                     drag_ctx->has_capture,
                     drag_ctx->pointer_state.left_button_hold_ticks);
        }
        return captured ? INPUT_ROUTE_CAPTURED : INPUT_ROUTE_IGNORED;
    }

    if (log_input)
    {
        LOG_INFO("Editor input end: consumed=0 reason=IDLE kind=%d target=%p capture=%d hold=%d\n",
                 drag_ctx->target_kind,
                 drag_ctx->target,
                 drag_ctx->has_capture,
                 drag_ctx->pointer_state.left_button_hold_ticks);
    }
    return INPUT_ROUTE_IGNORED;
}

bool GeometryEditor_ShowsWireframe(const Newtonoid2d *entity)
{
    // Same gate as the vertex handles: editing on and this is the selection (the gate rejects a NULL entity).
    return GeometryEditor_IsEnabled(entity) &&
           UIState_GetSelectedObject() == entity;
}

void GeometryEditor_DrawHandles(const World2d *world, Camera2d *universe_camera)
{
    Newtonoid2d *object = UIState_GetSelectedObject();
    if (!GeometryEditor_IsEnabled(object) ||
        object->surface.surface_vectors.count == 0)
    {
        return;
    }

    Matrix3x3 world_to_pixel = ResolveWorldToPixelMatrix(world, universe_camera);
    Vector2d *vertices = object->surface.surface_vectors.items;
    for (size_t index = 0; index < object->surface.surface_vectors.count; index++)
    {
        Vector2d world_vertex = VectorSum_2d(vertices[index], object->anchor_position);
        Vector2d pixel_vertex = TransformCoordinates(world_to_pixel, world_vertex);
        // The grabbed vertex is yellow, the others white; every handle has a black rim.
        ColourRgba colour = (index == (size_t)vertex_handle_target.vertex_index &&
                             vertex_handle_target.object == object)
                                ? (ColourRgba){253, 249, 0, 255}
                                : (ColourRgba){255, 255, 255, 255};
        Gfx_DrawCircle(pixel_vertex, 5.0f, colour);
        Gfx_DrawCircleOutline(pixel_vertex, 5.0f, (ColourRgba){0, 0, 0, 255});
    }
}