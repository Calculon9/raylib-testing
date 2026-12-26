#include "editor/geometry_editor.h"

#include <math.h>

#include "input/drag_interaction.h"
#include "math/geometry.h"            // MAX_SHAPE_VERTICES
#include "raylib.h"                   // GetTime (double-clicks)
#include "system/gfx2d.h"
#include "system/systems.h"
#include "system/ui_system.h"
#include "system/viewport_system.h"
#include "world/universe.h"
#include "world/world2d_internal.h"
#include "world/world3d.h"            // World3d_GetBody, World3d_RayToLocal, World3d_LocalToRootMatrix
#include "physics/body3d.h"           // Body3d_Footprint, Body3d_Make
#include "system/ui/body3d_fields.h"  // Body3dFields_SelectedBody
#include "system/ui/collider2d_fields.h" // Collider2dFields_* (a POLYGON collider piece's corner edits)
#include "camera/camera.h"            // Camera_ProjectPoint3d, Camera_ScreenRay
#include "editor/undo.h"              // Undo_NoteEdit (a vertex drag is an undo step)
#include "entities/entity_registry.h"  // EntityRegistry_GetMatter (a matter body has no handles)
#include "world/collider_view.h"       // COLLIDER_COLOUR (collider piece handles; outline handles stay white)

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
    int piece;  // Which of its pieces (the COLLIDER tab's chosen one when grabbed)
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
    // UIState_GetSelectedBody2d at the call sites, so a NULL check here is equivalent to (and far
    // cheaper than) a universe-wide entity scan.
    // A 2D matter entity's outline and pieces are derived from its cells (world/matter_entity.h), so it has no handles.
    return UIState_IsGeometryEditActive() && (selected_object != NULL) &&
           !EntityRegistry_GetMatter(selected_object->id);
}

static void RefreshBodyGeometry(World2d *world, Newtonoid2d *object,
                                  Matrix2x2 previous_box)
{
    Newtonoid_RebuildGeometry(object);

    RemapEntityInASpace(&world->base.grid_space.space, object, previous_box,
                        &world->cell_occupancy);
}

// The grid-snapped box `object` covers now: taken before its outline changes, so the space map can be moved off the
// cells it used to cover (RemapEntityInASpace).
static Matrix2x2 SnappedBoxOf(const Newtonoid2d *object)
{
    return Newtonoid_SnappedWorldExtent(object); // The outline and the collider pieces, at the current pose
}

bool GeometryEditor_ReshapeEntity(World2d *world, Newtonoid2d *object, const Vector2d *vertices, size_t count)
{
    if (!GeometryEditor_ReshapeEntityAt(world, object, object ? object->anchor_position : ZERO_VECTOR_2D, NULL, vertices,
                                        count))
    {
        return false;
    }
    // Held still while it is reshaped, as a dragged vertex is.
    object->velocity = ZERO_VECTOR_2D;
    object->acceleration = ZERO_VECTOR_2D;
    object->momentum = ZERO_VECTOR_2D;
    return true;
}

bool GeometryEditor_ReshapeEntityAt(World2d *world, Newtonoid2d *object, Vector2d anchor, const Collider2d *collider,
                                    const Vector2d *vertices, size_t count)
{
    if (!world || !object || !vertices || count < 3 || count > MAX_SHAPE_VERTICES ||
        object->surface.surface_vectors.count == 0)
    {
        return false;
    }
    // The cells the entity covers NOW, before anything moves, so the space map can be moved off them afterwards.
    const Matrix2x2 previous_box = SnappedBoxOf(object);
    object->anchor_position = anchor;
    if (collider)
    {
        object->collider = *collider; // Set before the rebuild, which keeps a custom collider (and refits otherwise)
    }
    // Grow or shrink the outline's array to the new count first (an added or removed vertex), then copy every vertex.
    LArray *outline = &object->surface.surface_vectors;
    while ((size_t)outline->count < count)
    {
        if (!LArray_Push(outline, (void *)&vertices[0]))
        {
            return false;
        }
    }
    while ((size_t)outline->count > count)
    {
        LArray_Pop(outline, NULL);
    }
    Vector2d *local_vertices = (Vector2d *)outline->items;
    for (size_t index = 0; index < count; index++)
    {
        local_vertices[index] = vertices[index];
    }
    RefreshBodyGeometry(world, object, previous_box);
    return true;
}

// ---- Adding and removing vertices (shared by the 2D and 3D editors) -------------------------------------------------

// Two presses at most this far apart in time and on screen make a double-click (an added vertex). The lower time
// bound keeps one press from counting twice: a press is noticed on its first frame or its first held frame.
#define GEOMETRY_EDITOR_DOUBLE_CLICK_SECONDS 0.5 // The Windows default double-click time
#define GEOMETRY_EDITOR_DOUBLE_CLICK_MIN_SECONDS 0.05
#define GEOMETRY_EDITOR_DOUBLE_CLICK_PIXELS 6.0f

static double s_last_edge_press_time = -1.0;
static Vector2d s_last_edge_press_pixel = {0.0f, 0.0f};

// Note a press at `pixel` on an edge (or a convex piece's surface); true when it is the second of a double-click. A
// double-click's second press starts afresh, so a third press does not add another vertex.
static bool NoteEdgePress(Vector2d pixel)
{
    const double now = GetTime();
    const double since = now - s_last_edge_press_time;
    if (since < GEOMETRY_EDITOR_DOUBLE_CLICK_MIN_SECONDS && s_last_edge_press_time >= 0.0)
    {
        return false; // The same press, seen on its next frame
    }
    const bool second = s_last_edge_press_time >= 0.0 && since <= GEOMETRY_EDITOR_DOUBLE_CLICK_SECONDS &&
                        VectorWithinDistance_2d(pixel, s_last_edge_press_pixel, GEOMETRY_EDITOR_DOUBLE_CLICK_PIXELS);
    s_last_edge_press_time = second ? -1.0 : now;
    s_last_edge_press_pixel = pixel;
    return second;
}

// The distance from `p` to segment a-b (window pixels), and in *out_t how far along it the nearest point is (0 at a,
// 1 at b).
static float SegmentDistance(Vector2d p, Vector2d a, Vector2d b, float *out_t)
{
    const Vector2d ab = VectorDiff_2d(b, a);
    const float length_sq = (ab.x * ab.x) + (ab.y * ab.y);
    float t = (length_sq > 1e-9f) ? (((p.x - a.x) * ab.x) + ((p.y - a.y) * ab.y)) / length_sq : 0.0f;
    t = fminf(fmaxf(t, 0.0f), 1.0f);
    *out_t = t;
    return VectorMagnitude_2d(VectorDiff_2d(p, (Vector2d){a.x + (ab.x * t), a.y + (ab.y * t)}));
}

// Whether Delete was pressed this frame for the editor (not typed into a text field).
static bool DeletePressed(const InputFrame *input)
{
    return input->delete_pressed && !UIState_TextFieldHasFocus();
}

// The 2D entity's vertex whose handle is under `pixel` (within the handle radius), or -1. The handles sit at the
// anchor plus each vertex, as they are drawn.
static int EntityVertexAt(World *world, const Newtonoid2d *object, Vector2d pixel)
{
    const Matrix3x3 world_to_pixel = ResolveWorldToPixelMatrix(world, &G_Universe.camera);
    const Vector2d *vertices = object->surface.surface_vectors.items;
    for (int index = 0; index < object->surface.surface_vectors.count; index++)
    {
        const Vector2d handle = TransformCoordinates(world_to_pixel, VectorSum_2d(vertices[index], object->anchor_position));
        if (VectorWithinDistance_2d(handle, pixel, GEOMETRY_EDITOR_HANDLE_RADIUS))
        {
            return index;
        }
    }
    return -1;
}

// The 2D entity's outline edge nearest `pixel` within the handle radius (the edge from vertex i to i + 1, wrapping),
// or -1; *out_t is how far along it the pointer is.
static int EntityEdgeAt(World *world, const Newtonoid2d *object, Vector2d pixel, float *out_t)
{
    const Matrix3x3 world_to_pixel = ResolveWorldToPixelMatrix(world, &G_Universe.camera);
    const Vector2d *vertices = object->surface.surface_vectors.items;
    const int count = object->surface.surface_vectors.count;
    float best = GEOMETRY_EDITOR_HANDLE_RADIUS;
    int best_edge = -1;
    for (int i = 0; i < count; i++)
    {
        const Vector2d a = TransformCoordinates(world_to_pixel, VectorSum_2d(vertices[i], object->anchor_position));
        const Vector2d b = TransformCoordinates(world_to_pixel, VectorSum_2d(vertices[(i + 1) % count], object->anchor_position));
        float t = 0.0f;
        const float distance = SegmentDistance(pixel, a, b, &t);
        if (distance <= best)
        {
            best = distance;
            best_edge = i;
            *out_t = t;
        }
    }
    return best_edge;
}

// Grab 2D vertex `index` of `object` (the vertex drag takes it from here).
static void CaptureEntityVertex(Newtonoid2d *object, int index)
{
    vertex_handle_target.object = object;
    vertex_handle_target.vertex_index = index;
    DragInteraction_BeginCapture(DragInteraction_GetContext(DRAG_CONTEXT_GAME), DRAG_TARGET_VERTEX_HANDLE,
                                 &vertex_handle_target, ZERO_VECTOR_2D);
}

// Remove vertex `index` of `object`'s outline (an outline keeps at least three). One undo step.
static bool RemoveEntityVertex(World2d *world, Newtonoid2d *object, int index)
{
    const int count = object->surface.surface_vectors.count;
    if (count <= 3 || index < 0 || index >= count)
    {
        return false;
    }
    Vector2d kept[MAX_SHAPE_VERTICES];
    int kept_count = 0;
    for (int i = 0; i < count; i++)
    {
        if (i != index)
        {
            kept[kept_count++] = ((const Vector2d *)object->surface.surface_vectors.items)[i];
        }
    }
    Undo_NoteEdit();
    vertex_handle_target.vertex_index = -1; // The grabbed vertex may be gone: no handle stays highlighted
    return GeometryEditor_ReshapeEntity(world, object, kept, (size_t)kept_count);
}

// Add a vertex to `object`'s outline on edge `edge` (vertex edge to edge + 1), `t` of the way along, and grab it.
// One undo step. False when the outline is full.
static bool InsertEntityVertex(World2d *world, Newtonoid2d *object, int edge, float t)
{
    const int count = object->surface.surface_vectors.count;
    if (count >= MAX_SHAPE_VERTICES)
    {
        return false;
    }
    const Vector2d *vertices = object->surface.surface_vectors.items;
    Vector2d grown[MAX_SHAPE_VERTICES];
    int grown_count = 0;
    for (int i = 0; i < count; i++)
    {
        grown[grown_count++] = vertices[i];
        if (i == edge)
        {
            // The new vertex goes between the edge's two ends, so the outline's order (and winding) is kept.
            const Vector2d a = vertices[i], b = vertices[(i + 1) % count];
            grown[grown_count++] = (Vector2d){a.x + ((b.x - a.x) * t), a.y + ((b.y - a.y) * t)};
        }
    }
    Undo_NoteEdit();
    if (!GeometryEditor_ReshapeEntity(world, object, grown, (size_t)grown_count))
    {
        return false;
    }
    CaptureEntityVertex(object, edge + 1);
    return true;
}

static bool GeometryEditor_TryBeginDrag(World2d *world, Vector2d pixel_coords, Newtonoid2d *object)
{
    if (!GeometryEditor_IsEnabled(object) ||
        object->surface.surface_vectors.count == 0)
    {
        LOG_INFO("Geometry editor hit-test skipped: world=%p object=%p mode=%d view=%d\n",
                 (void *)world, (void *)object, world ? world->base.mode : -1,
                 G_UIState.active_view);
        return false;
    }

    const int index = EntityVertexAt(&world->base, object, pixel_coords);
    if (index < 0)
    {
        return false;
    }
    CaptureEntityVertex(object, index);
    LOG_INFO("Geometry editor captured vertex handle: index=%d target_kind=%d\n",
             vertex_handle_target.vertex_index,
             DragInteraction_GetContext(DRAG_CONTEXT_GAME)->target_kind);
    return true;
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
    Vector2d local_coords = ResolvePixelToWorldFrame(&world->base, pixel_coords);
    Vector2d *vertex = &((Vector2d *)object->surface.surface_vectors.items)[vertex_handle_target.vertex_index];
    *vertex = VectorDiff_2d(local_coords, object->anchor_position);

    // Keep the local geometry centered on the anchor while preserving world-space vertex positions.
    Newtonoid_RebuildGeometry(object);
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
    // Edited collider pieces stay where they are in the world: they move by the same delta the outline did (the
    // outline's own handles take no account of the entity's turn, so neither does this shift).
    Collider2dFields_KeepPiecesInPlace(object, (Vector2d){-center_delta.x, -center_delta.y});
    RefreshBodyGeometry(world, object, previous_box);
    object->velocity = ZERO_VECTOR_2D;
    object->acceleration = ZERO_VECTOR_2D;
    object->momentum = ZERO_VECTOR_2D;
    return true;
}

// ---- Corner editing of a POLYGON collider piece of a selected 2D entity ----------------------------------------------
// The editor edits whichever Entity Manager tab is open: with the LOOK tab (or any other but COLLIDER) the outline (the
// look); with the COLLIDER tab and a POLYGON chosen piece that piece's corners instead: grab and drag, double-click an
// edge to add one, Delete over one to remove it (a box or circle piece has no corners, so nothing is edited). Each
// accepted edit
// is one undo step (Collider2dFields_*); a move that would make the piece non-convex is refused, so the corner waits
// at its last good place. The handles sit where the piece is in the world, turned with the entity.

// The piece corner being dragged (the entity by id, so a moved entity pointer cannot dangle).
typedef struct
{
    EntityId entity_id;
    int piece;
    int corner;
} PieceHandleTarget;

static PieceHandleTarget piece_handle_target = {.entity_id = INVALID_ENTITY_ID, .piece = -1, .corner = -1};

// The chosen piece of `entity` when the editor edits its corners (editing on, COLLIDER tab open, piece a POLYGON), or -1.
static int ActivePolygonPiece(const Newtonoid2d *entity)
{
    if (!GeometryEditor_IsEnabled(entity))
    {
        return -1;
    }
    const int piece = Collider2dFields_ActivePiece(entity);
    return (piece >= 0 && entity->collider.pieces[piece].shape == PIECE2D_POLYGON) ? piece : -1;
}

// The pieces' corners in the world (Collider2d_WorldPiece) into out[]; returns the count.
static int PieceWorldCorners(const Newtonoid2d *entity, int piece, Vector2d out[COLLIDER2D_MAX_PIECE_POINTS])
{
    return Collider2d_WorldPiece(entity, piece, out, COLLIDER2D_MAX_PIECE_POINTS);
}

// The corner of polygon piece `piece` whose handle is under `pixel` (within the handle radius), or -1.
static int PieceCornerAt(World *world, const Newtonoid2d *entity, int piece, Vector2d pixel)
{
    const Matrix3x3 world_to_pixel = ResolveWorldToPixelMatrix(world, &G_Universe.camera);
    Vector2d corners[COLLIDER2D_MAX_PIECE_POINTS];
    const int count = PieceWorldCorners(entity, piece, corners);
    for (int i = 0; i < count; i++)
    {
        if (VectorWithinDistance_2d(TransformCoordinates(world_to_pixel, corners[i]), pixel,
                                    GEOMETRY_EDITOR_HANDLE_RADIUS))
        {
            return i;
        }
    }
    return -1;
}

// The edge (corner i to i + 1, wrapping) of polygon piece `piece` nearest `pixel` within the handle radius, or -1;
// *out_t is how far along it the pointer is.
static int PieceEdgeAt(World *world, const Newtonoid2d *entity, int piece, Vector2d pixel, float *out_t)
{
    const Matrix3x3 world_to_pixel = ResolveWorldToPixelMatrix(world, &G_Universe.camera);
    Vector2d corners[COLLIDER2D_MAX_PIECE_POINTS];
    const int count = PieceWorldCorners(entity, piece, corners);
    float best = GEOMETRY_EDITOR_HANDLE_RADIUS;
    int best_edge = -1;
    for (int i = 0; i < count; i++)
    {
        float t = 0.0f;
        const float distance = SegmentDistance(pixel, TransformCoordinates(world_to_pixel, corners[i]),
                                               TransformCoordinates(world_to_pixel, corners[(i + 1) % count]), &t);
        if (distance <= best)
        {
            best = distance;
            best_edge = i;
            *out_t = t;
        }
    }
    return best_edge;
}

// Grab corner `corner` of polygon piece `piece` of `entity` (the corner drag takes it from here).
static void CapturePieceCorner(const Newtonoid2d *entity, int piece, int corner)
{
    piece_handle_target = (PieceHandleTarget){.entity_id = entity->id, .piece = piece, .corner = corner};
    DragInteraction_BeginCapture(DragInteraction_GetContext(DRAG_CONTEXT_GAME), DRAG_TARGET_VERTEX_HANDLE,
                                 &piece_handle_target, ZERO_VECTOR_2D);
}

// Move the grabbed corner under the pointer at `pixel`: the world point taken into the piece's own axes (the entity's
// axes, minus the piece's offset, turned back by the piece's own turn).
static void UpdatePieceCornerDrag(World *world, Vector2d pixel, Newtonoid2d *entity)
{
    const Piece2d *piece = &entity->collider.pieces[piece_handle_target.piece];
    const Vector2d local = VectorDiff_2d(
        Collider2dFields_EntityLocalPoint(entity, ResolvePixelToWorldFrame(world, pixel)), piece->offset);
    const float c = cosf(-piece->angle), s = sinf(-piece->angle);
    Collider2dFields_SetPolygonPoint(entity, piece_handle_target.piece, piece_handle_target.corner,
                                     (Vector2d){(local.x * c) - (local.y * s), (local.x * s) + (local.y * c)});
}

// The editor's frame while it edits polygon piece `piece` of `entity` (see the section note above).
static InputRouteResult UpdatePieceEditor(World *world, const InputFrame *input, Newtonoid2d *entity, int piece)
{
    DragInteractionState *drag_ctx = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
    const Vector2d pixel = input->pointer_position;
    if (drag_ctx->has_capture && drag_ctx->target_kind == DRAG_TARGET_VERTEX_HANDLE)
    {
        // Another handle's capture (the outline's) cannot continue while a piece is edited, nor can a stale piece's.
        if (drag_ctx->target != &piece_handle_target || piece_handle_target.entity_id != entity->id ||
            piece_handle_target.piece != piece || piece_handle_target.corner >= entity->collider.pieces[piece].count)
        {
            DragInteraction_ClearCapture(drag_ctx);
            return INPUT_ROUTE_HANDLED;
        }
        if (!input->left_released)
        {
            UpdatePieceCornerDrag(world, pixel, entity);
        }
        return input->left_released ? INPUT_ROUTE_HANDLED : INPUT_ROUTE_CAPTURED;
    }
    // Delete over a corner's handle removes that corner (and is kept from deleting the entity).
    if (DeletePressed(input))
    {
        const int corner = PieceCornerAt(world, entity, piece, pixel);
        if (corner >= 0)
        {
            piece_handle_target.corner = -1; // The grabbed corner may be gone: no handle stays highlighted
            Collider2dFields_RemovePolygonPoint(entity, piece, corner);
            return INPUT_ROUTE_HANDLED;
        }
    }
    if (input->left_pressed || (input->left_down && !drag_ctx->has_capture &&
                                drag_ctx->pointer_state.left_button_hold_ticks == 1))
    {
        const int corner = PieceCornerAt(world, entity, piece, pixel);
        if (corner >= 0)
        {
            CapturePieceCorner(entity, piece, corner);
            return INPUT_ROUTE_CAPTURED;
        }
        // A press on an edge (off the handles) is the editor's; the second of a double-click adds a corner there.
        float t = 0.0f;
        const int edge = PieceEdgeAt(world, entity, piece, pixel, &t);
        if (edge >= 0)
        {
            const Piece2d *source = &entity->collider.pieces[piece];
            const Vector2d a = entity->collider.points[source->first + edge];
            const Vector2d b = entity->collider.points[source->first + ((edge + 1) % source->count)];
            const Vector2d added = {a.x + ((b.x - a.x) * t), a.y + ((b.y - a.y) * t)};
            if (NoteEdgePress(pixel) && Collider2dFields_InsertPolygonPoint(entity, piece, edge, added))
            {
                CapturePieceCorner(entity, piece, edge + 1);
                return INPUT_ROUTE_CAPTURED;
            }
            return INPUT_ROUTE_HANDLED;
        }
    }
    return INPUT_ROUTE_IGNORED;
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
static Body3d *GeometryEditor_SelectedFootprintBody(World3d **out_world, int *out_piece)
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
    return World3d_GetBody(selected->id, out_world);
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
static bool ProjectWorldPoint(const World3d *world, Vector3d point, Vector2d *out_pixel)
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

// Grab a body handle described by `target` (the prism or convex corner drag takes it from here).
static void CaptureBodyHandle(FootprintHandleTarget target)
{
    footprint_handle_target = target;
    DragInteraction_BeginCapture(DragInteraction_GetContext(DRAG_CONTEXT_GAME), DRAG_TARGET_VERTEX_HANDLE,
                                 &footprint_handle_target, ZERO_VECTOR_2D);
}

// The prism outline corner of `body`'s piece `piece` whose handle (on either end) is nearest `pixel` within the handle
// radius, or -1; *out_top says which end. `footprint` / `count` are the piece's outline (Body3d_PieceFootprint).
static int FootprintCornerAt(const World3d *world, const Body3dPiecePose *pose, const Vector2d *footprint, int count,
                             Vector2d pixel, bool *out_top)
{
    float best_distance = GEOMETRY_EDITOR_HANDLE_RADIUS;
    int best_corner = -1;
    for (int face = 0; face < 2; face++)
    {
        for (int i = 0; i < count; i++)
        {
            Vector2d handle;
            if (!ProjectWorldPoint(world, FootprintCornerPoint(pose, footprint[i], face == 1), &handle))
            {
                continue;
            }
            const float distance = VectorMagnitude_2d(VectorDiff_2d(handle, pixel));
            if (distance <= best_distance)
            {
                best_distance = distance;
                best_corner = i;
                *out_top = (face == 1);
            }
        }
    }
    return best_corner;
}

// The prism outline edge (corner i to i + 1, wrapping, on either end) nearest `pixel` within the handle radius, or -1;
// *out_t is how far along it the pointer is and *out_top which end.
static int FootprintEdgeAt(const World3d *world, const Body3dPiecePose *pose, const Vector2d *footprint, int count,
                           Vector2d pixel, float *out_t, bool *out_top)
{
    float best_distance = GEOMETRY_EDITOR_HANDLE_RADIUS;
    int best_edge = -1;
    for (int face = 0; face < 2; face++)
    {
        for (int i = 0; i < count; i++)
        {
            Vector2d a, b;
            if (!ProjectWorldPoint(world, FootprintCornerPoint(pose, footprint[i], face == 1), &a) ||
                !ProjectWorldPoint(world, FootprintCornerPoint(pose, footprint[(i + 1) % count], face == 1), &b))
            {
                continue;
            }
            float t = 0.0f;
            const float distance = SegmentDistance(pixel, a, b, &t);
            if (distance <= best_distance)
            {
                best_distance = distance;
                best_edge = i;
                *out_t = t;
                *out_top = (face == 1);
            }
        }
    }
    return best_edge;
}

// Grab the footprint handle of the selected body nearest the pointer at `pixel` (within the handle radius); false
// when none is that close.
static bool GeometryEditor_TryBeginBodyDrag(Vector2d pixel)
{
    World3d *world = NULL;
    int piece = 0;
    Body3d *body = GeometryEditor_SelectedFootprintBody(&world, &piece);
    Vector2d footprint[BODY3D_MAX_HULL_POINTS];
    int count = body ? Body3d_PieceFootprint(&body->pieces[piece], footprint) : 0;
    const Body3dPiecePose pose = body ? Body3d_RestPiecePose(body, piece) : (Body3dPiecePose){0};
    bool top = false;
    const int corner = FootprintCornerAt(world, &pose, footprint, count, pixel, &top);
    if (corner < 0)
    {
        return false;
    }
    CaptureBodyHandle((FootprintHandleTarget){.body_id = body->id, .piece = piece, .corner = corner, .top = top,
                                              .corner_mode = false});
    return true;
}

// Move the grabbed footprint corner to where the pointer's ray at `pixel` meets the grabbed face's plane. A position
// that would make the footprint concave (or fold it) is skipped, so the corner waits at its last good place. False
// (the capture dropped) when the grabbed body is no longer the selected one.
static bool GeometryEditor_UpdateBodyDrag(Vector2d pixel)
{
    DragInteractionState *drag_ctx = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
    World3d *world = NULL;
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
static bool PointerRayInWorld(const World3d *world, Vector2d pixel, Ray3d *out)
{
    return World3d_RayToLocal(world, Camera_ScreenRay(&G_Universe.camera, pixel, game_viewport.tunnel.dest_to_source_mtx),
                              out);
}

// The corner of `body`'s convex piece `piece` whose handle is nearest `pixel` within the handle radius, or -1.
static int ConvexCornerAt(const World3d *world, const Body3d *body, int piece, Vector2d pixel)
{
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
    return best;
}

// Grab corner `corner` of `body`'s convex piece `piece`, pressed at `pixel` (its default plane faces the camera as it
// does now), and choose it. False when the pointer's ray cannot be placed in the world.
static bool CaptureConvexCorner(const World3d *world, const Body3d *body, int piece, int corner, Vector2d pixel)
{
    Ray3d ray;
    if (!PointerRayInWorld(world, pixel, &ray))
    {
        return false;
    }
    CaptureBodyHandle((FootprintHandleTarget){.body_id = body->id, .piece = piece, .corner = corner, .corner_mode = true,
                                              .grab_normal = VectorNormalize_3d(VectorScale_3d(ray.direction, -1.0f))});
    Body3dFields_SelectCorner(corner);
    return true;
}

// Grab the corner handle of the selected body's convex chosen piece nearest the pointer at `pixel` (within the handle
// radius); false when none is that close.
static bool GeometryEditor_TryBeginCornerDrag(Vector2d pixel)
{
    World3d *world = NULL;
    int piece = 0;
    Body3d *body = GeometryEditor_SelectedFootprintBody(&world, &piece);
    if (!body || body->pieces[piece].shape != BODY3D_SHAPE_CONVEX)
    {
        return false;
    }
    const int best = ConvexCornerAt(world, body, piece, pixel);
    return best >= 0 && CaptureConvexCorner(world, body, piece, best, pixel);
}

// Move the grabbed convex corner to where the pointer's ray meets its plane (see above; Shift: up and down only, Ctrl:
// across only). False (the capture dropped) when the grabbed body or piece is no longer the selected one.
static bool GeometryEditor_UpdateCornerDrag(const InputFrame *input)
{
    DragInteractionState *drag_ctx = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
    World3d *world = NULL;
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
static void GeometryEditor_DrawCornerHandles(const World3d *world, const Body3d *body, int piece)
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
        // A collider handle: the collider colour (an outline handle is white), the chosen corner yellow.
        Gfx2d_DrawCircle(handle, 5.0f, chosen ? (ColourRgba){253, 249, 0, 255} : COLLIDER_COLOUR);
        Gfx2d_DrawCircleOutline(handle, 5.0f, (ColourRgba){0, 0, 0, 255});
    }
}

// Delete with the pointer over a handle of the selected body's chosen piece: remove that corner (a prism outline keeps
// at least three, a convex solid four; one undo step). True when the pointer was over a handle (so the key is the
// editor's even when the removal is refused, and never deletes the body by surprise).
static bool RemoveBodyCornerUnder(Vector2d pixel)
{
    World3d *world = NULL;
    int piece = 0;
    Body3d *body = GeometryEditor_SelectedFootprintBody(&world, &piece);
    if (!body)
    {
        return false;
    }
    if (body->pieces[piece].shape == BODY3D_SHAPE_CONVEX)
    {
        const int corner = ConvexCornerAt(world, body, piece, pixel);
        if (corner < 0)
        {
            return false;
        }
        Undo_NoteEdit();
        Body3dFields_RemoveCornerAt(body, piece, corner);
        return true;
    }
    Vector2d footprint[BODY3D_MAX_HULL_POINTS];
    const int count = Body3d_PieceFootprint(&body->pieces[piece], footprint);
    const Body3dPiecePose pose = Body3d_RestPiecePose(body, piece);
    bool top = false;
    const int corner = FootprintCornerAt(world, &pose, footprint, count, pixel, &top);
    if (corner < 0)
    {
        return false;
    }
    if (count > 3)
    {
        // The rest in order: a convex outline less one corner is still convex.
        for (int i = corner; i + 1 < count; i++)
        {
            footprint[i] = footprint[i + 1];
        }
        Undo_NoteEdit();
        ReshapeBodyFootprint(body, piece, footprint, count - 1);
        footprint_handle_target.corner = -1; // The grabbed corner is gone: no handle stays highlighted
    }
    return true;
}

// A press at `pixel` off the handles of the selected body's chosen piece. For a box or hull, a press on its prism
// outline's edge is the editor's (HANDLED), and the second of a double-click adds a corner there, nudged just outside
// the edge so the outline stays strictly convex, and grabs it on that end (CAPTURED). For a convex piece, the second
// press of a double-click on its surface adds a corner there (Body3dFields_AddCornerAt) and grabs it; the first press
// is left to selection (IGNORED), as the press is on the body anyway.
static InputRouteResult PressOffBodyHandles(Vector2d pixel)
{
    World3d *world = NULL;
    int piece = 0;
    Body3d *body = GeometryEditor_SelectedFootprintBody(&world, &piece);
    if (!body)
    {
        return INPUT_ROUTE_IGNORED;
    }
    const Body3dPiecePose pose = Body3d_RestPiecePose(body, piece);
    if (body->pieces[piece].shape == BODY3D_SHAPE_CONVEX)
    {
        Ray3d ray;
        float t = 0.0f;
        if (!PointerRayInWorld(world, pixel, &ray) || World3d_RayCastPieces(body, ray, &t) != piece ||
            !NoteEdgePress(pixel))
        {
            return INPUT_ROUTE_IGNORED;
        }
        // The hit on its surface, in the piece's own axes from its centre.
        const Vector3d local = Quaternion_RotateVector(Quaternion_Conjugate(pose.orientation),
                                                       VectorDiff_3d(Ray3d_PointAt(ray, t), pose.position));
        Undo_NoteEdit();
        const int corner = Body3dFields_AddCornerAt(body, piece, local);
        return (corner >= 0 && CaptureConvexCorner(world, body, piece, corner, pixel)) ? INPUT_ROUTE_CAPTURED
                                                                                         : INPUT_ROUTE_HANDLED;
    }
    Vector2d footprint[BODY3D_MAX_HULL_POINTS + 1];
    const int count = Body3d_PieceFootprint(&body->pieces[piece], footprint);
    float t = 0.0f;
    bool top = false;
    const int edge = FootprintEdgeAt(world, &pose, footprint, count, pixel, &t, &top);
    if (edge < 0)
    {
        return INPUT_ROUTE_IGNORED;
    }
    if (!NoteEdgePress(pixel) || count >= BODY3D_MAX_HULL_POINTS)
    {
        return INPUT_ROUTE_HANDLED;
    }
    // The new corner `t` along the edge, pushed out by 2% of its length along the edge's outward normal (the outline
    // runs counter-clockwise, so outward is the edge turned a quarter clockwise): a corner exactly on the edge would
    // not be a true corner.
    const Vector2d a = footprint[edge], b = footprint[(edge + 1) % count];
    const Vector2d along = VectorDiff_2d(b, a);
    const Vector2d outward = {along.y * 0.02f, -along.x * 0.02f};
    const Vector2d added = {a.x + (along.x * t) + outward.x, a.y + (along.y * t) + outward.y};
    for (int i = count; i > edge + 1; i--)
    {
        footprint[i] = footprint[i - 1];
    }
    footprint[edge + 1] = added;
    if (!FootprintIsConvex(footprint, count + 1))
    {
        return INPUT_ROUTE_HANDLED;
    }
    Undo_NoteEdit();
    if (!ReshapeBodyFootprint(body, piece, footprint, count + 1))
    {
        return INPUT_ROUTE_HANDLED;
    }
    CaptureBodyHandle((FootprintHandleTarget){.body_id = body->id, .piece = piece, .corner = edge + 1, .top = top,
                                              .corner_mode = false});
    return INPUT_ROUTE_CAPTURED;
}

// The body editor's input for a selected body's chosen piece: its prism outline handles (a box or hull) or its corner
// handles (a convex piece). A press on a handle grabs it, holding drags it, and the release lets it go; Delete over a
// handle removes it and a double-click adds one (PressOffBodyHandles). A press elsewhere is left to the later stages
// (selecting, dragging the body).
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
    if (DeletePressed(input) && RemoveBodyCornerUnder(input->pointer_position))
    {
        return INPUT_ROUTE_HANDLED;
    }
    if (input->left_pressed || (input->left_down && !drag_ctx->has_capture &&
                                drag_ctx->pointer_state.left_button_hold_ticks == 1))
    {
        const bool grabbed = GeometryEditor_TryBeginCornerDrag(input->pointer_position) ||
                             GeometryEditor_TryBeginBodyDrag(input->pointer_position);
        return grabbed ? INPUT_ROUTE_CAPTURED : PressOffBodyHandles(input->pointer_position);
    }
    return INPUT_ROUTE_IGNORED;
}

void GeometryEditor_DrawBodyHandles(void)
{
    World3d *world = NULL;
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
            // A collider handle: the grabbed corner yellow, the others the collider colour, each with a black rim.
            bool grabbed = footprint_handle_target.body_id == body->id && footprint_handle_target.piece == piece &&
                           footprint_handle_target.corner == i && footprint_handle_target.top == (face == 1);
            ColourRgba colour = grabbed ? (ColourRgba){253, 249, 0, 255} : COLLIDER_COLOUR;
            Gfx2d_DrawCircle(handle, 5.0f, colour);
            Gfx2d_DrawCircleOutline(handle, 5.0f, (ColourRgba){0, 0, 0, 255});
        }
    }
}

InputRouteResult UpdateGeometryEditor(World *world, const InputFrame *input)
{
    if (!input)
    {
        return INPUT_ROUTE_IGNORED;
    }

    // A selected 3D body (no 2D entity is selected then) edits its footprint instead.
    if (!UIState_GetSelectedBody2d() && GeometryEditor_SelectedFootprintBody(NULL, NULL))
    {
        return UpdateBodyFootprintEditor(input);
    }

    // Resolve the selection once per frame; every helper below reuses this instead of re-querying.
    Newtonoid2d *selected_object = UIState_GetSelectedBody2d();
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

    // COLLIDER tab open on a POLYGON piece: its corners are edited, not the outline (the look).
    const int polygon_piece = ActivePolygonPiece(selected_object);
    if (polygon_piece >= 0)
    {
        return UpdatePieceEditor(world, input, selected_object, polygon_piece);
    }
    // COLLIDER tab open on a piece without corners (a box or circle): the editor edits whichever tab is open, so the
    // outline is left alone (its handles are not drawn either; resize the piece with its fields or the transform tool).
    if (Collider2dFields_ActivePiece(selected_object) >= 0)
    {
        return INPUT_ROUTE_IGNORED;
    }
    // A piece corner's capture cannot outlive the piece edit (the tab closed or another piece was chosen).
    if (drag_ctx->has_capture && drag_ctx->target_kind == DRAG_TARGET_VERTEX_HANDLE &&
        drag_ctx->target == &piece_handle_target)
    {
        DragInteraction_ClearCapture(drag_ctx);
        return INPUT_ROUTE_HANDLED;
    }

    if (drag_ctx->has_capture && drag_ctx->target_kind == DRAG_TARGET_VERTEX_HANDLE)
    {
        if (!input->left_released && !GeometryEditor_UpdateDrag(World_As2d(world), pixel_coords, selected_object))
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

    // Delete over a vertex's handle removes that vertex (and is kept from deleting the entity).
    if (DeletePressed(input))
    {
        const int index = EntityVertexAt(world, selected_object, pixel_coords);
        if (index >= 0)
        {
            RemoveEntityVertex(World_As2d(world), selected_object, index);
            return INPUT_ROUTE_HANDLED;
        }
    }

    if (input->left_pressed || (input->left_down && !drag_ctx->has_capture &&
                                drag_ctx->pointer_state.left_button_hold_ticks == 1))
    {
        bool captured = GeometryEditor_TryBeginDrag(World_As2d(world), pixel_coords, selected_object);
        if (!captured)
        {
            // A press on an edge (off the handles) is the editor's, so a click just outside the outline does not
            // drop the selection; the second of a double-click adds a vertex there and grabs it.
            float t = 0.0f;
            const int edge = EntityEdgeAt(world, selected_object, pixel_coords, &t);
            if (edge >= 0)
            {
                return (NoteEdgePress(pixel_coords) && InsertEntityVertex(World_As2d(world), selected_object, edge, t))
                           ? INPUT_ROUTE_CAPTURED
                           : INPUT_ROUTE_HANDLED;
            }
        }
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
           UIState_GetSelectedBody2d() == entity;
}

void GeometryEditor_DrawHandles(const World *world, Camera2d *universe_camera)
{
    Newtonoid2d *object = UIState_GetSelectedBody2d();
    if (!GeometryEditor_IsEnabled(object) ||
        object->surface.surface_vectors.count == 0)
    {
        return;
    }

    Matrix3x3 world_to_pixel = ResolveWorldToPixelMatrix(world, universe_camera);
    // A POLYGON piece being edited shows its own corners (where it is in the world) in place of the outline's.
    const int polygon_piece = ActivePolygonPiece(object);
    if (polygon_piece >= 0)
    {
        Vector2d corners[COLLIDER2D_MAX_PIECE_POINTS];
        const int count = PieceWorldCorners(object, polygon_piece, corners);
        for (int i = 0; i < count; i++)
        {
            const bool grabbed = piece_handle_target.entity_id == object->id &&
                                 piece_handle_target.piece == polygon_piece && piece_handle_target.corner == i;
            const Vector2d pixel_corner = TransformCoordinates(world_to_pixel, corners[i]);
            // A collider handle is in the collider colour (an outline handle is white), the grabbed one yellow.
            Gfx2d_DrawCircle(pixel_corner, 5.0f, grabbed ? (ColourRgba){253, 249, 0, 255} : COLLIDER_COLOUR);
            Gfx2d_DrawCircleOutline(pixel_corner, 5.0f, (ColourRgba){0, 0, 0, 255});
        }
        return;
    }
    // COLLIDER tab open on a box or circle piece: no corners to edit, and the outline is not the tab's (no handles).
    if (Collider2dFields_ActivePiece(object) >= 0)
    {
        return;
    }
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
        Gfx2d_DrawCircle(pixel_vertex, 5.0f, colour);
        Gfx2d_DrawCircleOutline(pixel_vertex, 5.0f, (ColourRgba){0, 0, 0, 255});
    }
}