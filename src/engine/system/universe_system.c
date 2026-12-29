/**********************************************************************************************
*
UNIVERSE SYSTEM MODULE
*
**********************************************************************************************/
#include "entities/fluid_catalogue.h" // InitFluidCatalogue
#include "raylib.h"
#include "world/universe_renderer.h"
#include "world/world.h"
#include "camera/camera.h"
#include "math/cvectors2d.h"
#include "math/affine_space_ops.h"
#include "common/common.h"
#include "math/helpers.h" // RADIANS_PER_DEGREE
#include "system/universe_system.h"
#include "system/player_system.h" // PlayerSystem_DrawCrosshair (an overlay)
#include "system/viewport_system.h"
#include "system/debug_overlay_system.h"
#include "input/drag_interaction.h"
#include "system/systems.h"
#include "system/ui_system.h"
#include "system/ui/state_manager_system.h"
#include "system/ui/popup_menu.h"
#include "system/ui/toolbar_system.h"
#include "system/command_system.h"
#include "world/world2d_internal.h"
#include "world/target_resolver.h"
#include "entities/entity_registry.h"
#include "system/texture_registry.h"
#include "entities/entity_catalogue.h"
#include "persistence/scene_io.h"  // SceneIO_SetStatus (a refused body prefab)
#include "entities/sun.h"            // SunComponent (the default sun)
#include "world/tile_catalogue.h" // InitTileCatalogue (data-driven tile palette)
#include "world/world3d.h" // 3D bodies: picking and dragging
#include "system/entities/matter_system.h" // MatterSystem_Blast (the Blast tool)
#include "system/graphics_settings.h"      // The Blast tool's radius and speed
#include "world/world_renderer3d.h" // UniverseRenderer3d_RenderSunShadow
#include "world/sun_shadow.h"       // SunShadow_Verify (start-up self-check)
#include "system/frame_profiler.h"  // PROFILE_BEGIN / PROFILE_END (the shadow and light map phases)
#include "physics/matter_grid.h"    // MatterGrid_Verify (start-up self-check)
#include "world/matter_bench.h"     // MatterBench_RunIfRequested (the matter timings, on request)
#include "world/point_shadow.h"     // PointShadow_Verify (start-up self-check)
#include "editor/undo.h"   // Undo_NoteEdit (a world drag is an undo step)
#include "system/ui/matter_fields.h" // MatterFields_ActiveMaterial (the material a paint stroke lays down)
#include "system/ui/panel_shared.h"  // PanelShared_ChoosePiece (a click on a body chooses its piece)
#include "world/matter_body3d.h"       // MatterBody3d_PaintAt (a stroke on a 3D matter body)
#include "world/matter_body2d.h"     // MatterBody2d_PaintAt (a stroke on a 2D matter entity)

static bool camera_diagnostic_printed = false;
ColourRgba camera_marker_colour = {86, 139, 127, 230};
static OrbitCameraController cam_ctrl = {0};

// World id captured by a world-container drag. DragInteraction_BeginCapture needs a non-NULL target token, so the
// capture points at this id rather than at a World (pointers into G_Universe.worlds[] are invalidated by delete
// compaction). The drag update re-resolves it every frame. INVALID_ENTITY_ID whenever no world drag is armed.
static EntityId g_world_drag_id = INVALID_ENTITY_ID;

// Enqueue a delete for each world id. Ids resolve independently at drain time, so no ordering is needed. Shared by
// the DELETE key and the World Manager DELETE WORLD button. Returns how many deletes were enqueued.
int EnqueueDeleteWorlds(const EntityId *world_ids, int count)
{
    int enqueued = 0;
    for (int i = 0; world_ids && i < count; i++)
    {
        if (EnqueueDeleteWorld(world_ids[i])) // reuse the existing world-delete path
        {
            enqueued++;
        }
    }
    return enqueued;
}
static bool World_IsDraggable(const World *world)
{
    return world && (world->flags & WORLD_FLAG_DRAGGABLE) != 0;
}

// Press-resolved interaction state for the game viewport. Resolved ONCE on left_pressed and read
// on the subsequent left_down/left_released frames so no stage re-picks the pointer per frame.
typedef struct GamePress
{
    TargetRef select_ref;   // Full resolver result at press (entity/cell/world/none) -> what a CLICK commits.
    bool      valid;        // True between left_pressed and left_released for a viewport press.
    bool      modified;     // Ctrl/Shift held at press time -> toggle instead of replace on commit.
    bool      armed_move;   // True if the press escalated to a movable, already-selected target and armed a capture.
    bool      choose_piece; // A click (not a drag) also chooses the collider piece under the press: a plain press on an
                            // already-selected body, or any unmodified Alt press on a body.
    Vector2d  pixel;        // Where the press landed (window pixels): the point the chosen piece is picked at.
    // (Whether the press became a drag is the shared pointer's latched flag, game_drag_ctx->pointer_state.dragged.)
} GamePress;

// A single module-local record (no allocation), reset on left_pressed and consumed on
// left_released. The escalated drag target itself is NOT stored: the DragInteraction capture
// already holds the target + anchor, so only the fact that a move was armed matters afterwards.
static GamePress g_game_press = {0};

// Most other selected bodies one body drag carries along with the dragged one.
#define BODY_DRAG_MAX_MEMBERS 64

// A 3D body being dragged with the mouse (world3d.h): it slides on the level plane through the point where it was
// grabbed (world-local height grab_height), keeping the grab point under the pointer, and is held still meanwhile.
// When the pointer leaves the body's world for another (WorldSystem_ResolveDropWorld, as an entity drag decides), the
// body is moved there through CMD_MOVE_ENTITY: into a 2D world it becomes an entity, whose drag the world stage then
// carries on; into another 3D world it stays a body and this drag goes on.
typedef struct BodyDrag
{
    bool active;
    EntityId body_id;
    float grab_height;   // World-local z of the grabbed point
    Vector3d grab_offset; // Body centre minus the grabbed point (x and y used)
    EntityId pending_world_id; // World a move was queued to last frame (INVALID_ENTITY_ID: none)
    EntityId refused_world_id; // World a queued move was refused into, not asked again during this drag
    // A Shift+drag TURNS the body about the world's vertical axis through its centre instead of moving it: the angle
    // the pointer sweeps round the centre (on the level plane at the centre's height) is added to the orientation it
    // had when pressed.
    bool turning;
    Quaternion3d start_orientation;
    float start_angle; // Pointer's angle round the centre at the press (radians, world-local)
    // MULTI-MOVE, as the 2D body drag does it: the other selected bodies in the dragged body's world follow it by
    // the same x/y offset, each from the position it had at the press (the 2D snapshot store's base_anchor). Selected
    // objects in other worlds (every 2D body, as no entity lives in a 3D world) stay put, as in 2D.
    Vector3d primary_start;                           // The dragged body's position at the press
    int member_count;                                 // Followers held below
    EntityId member_ids[BODY_DRAG_MAX_MEMBERS];       // Followers' ids (re-resolved every frame, so a deleted one is skipped)
    Vector3d member_start[BODY_DRAG_MAX_MEMBERS];     // Each follower's position at the press
} BodyDrag;
static BodyDrag g_body_drag = {0};

// The pointer's screen ray (source space, Camera_ScreenRay).
static Ray3d PointerRay(Vector2d pixel)
{
    return Camera_ScreenRay(&G_Universe.camera, pixel, game_viewport.tunnel.dest_to_source_mtx);
}

// CELL PAINT IN A 3D WORLD (the 3D view). The pointer's ray is taken into every 3D world and the nearest volume cell or
// floor it meets wins (World3d_PickVolumeCell). A click places a cell of the active tile in front of the face met (on
// the floor: on layer 0 there), so cells stack; with `erase` (Ctrl) it empties the cell met instead. The edit is one
// command (CMD_SET_VOLUME_CELL), which grows the world when the new cell lies beside its grid. False when the ray meets
// no 3D world, so the 2D cell paint runs as before.
static bool PaintVolumeCellAt(Vector2d pixel, bool erase)
{
    const Ray3d ray = PointerRay(pixel);
    World *best_world = NULL;
    World3dCellPick best = {.t = INFINITY};
    for (int i = 0; i < G_Universe.world_count; i++)
    {
        World *world = &G_Universe.worlds[i].base;
        const World3d *world_3d = World_AsConst3d(world);
        Ray3d local;
        World3dCellPick pick;
        if (world_3d && (world->flags & WORLD_FLAG_VISIBLE) && World3d_RayToLocal(world_3d, ray, &local) &&
            World3d_PickVolumeCell(world_3d, local, best.t, &pick) && pick.t < best.t)
        {
            best = pick;
            best_world = world;
        }
    }
    if (!best_world)
    {
        return false;
    }
    const Space2d *space = &best_world->grid_space.space;
    const int *cell = erase ? best.hit : best.place;
    if (erase && best.on_floor)
    {
        return true; // Nothing to empty on the bare floor
    }
    if (cell[2] < 0)
    {
        return true; // Below the floor (met from underneath)
    }
    EnqueueSetVolumeCell(best_world->grid_space.object.id, cell[0] + (int)space->grid_origin.x,
                         cell[1] + (int)space->grid_origin.y, cell[2], UIState_GetActiveTileType(), !erase);
    return true;
}

void UniverseSystem_BlastAtPixel(Vector2d pixel)
{
    const Ray3d ray = PointerRay(pixel);
    float t = 0.0f;
    World3d *world = NULL;
    Ray3d local;
    const float *tools = GraphicsSettings_Get()->tools; // The tool's radius and speed (its right-click card)
    const EntityId id = World3d_PickBody(&G_Universe, ray, &t);
    if (id != INVALID_ENTITY_ID && World3d_GetBody(id, &world) && World3d_RayToLocal(world, ray, &local))
    {
        Undo_NoteEdit();
        MatterSystem_Blast(&world->base, Ray3d_PointAt(local, t), tools[GRAPHICS_TOOL_BLAST_RADIUS],
                           tools[GRAPHICS_TOOL_BLAST_SPEED]);
        return;
    }
    // No body: a 2D body under the pointer, blasted at the point of its world's ground under the pointer (at the
    // entity's height), in its world (only 2D matter entities lose matter there; the rest are thrown).
    const TargetRef ref = Target_ResolveAtPoint(&G_Universe, ResolvePixelToWorldFrame(&G_Universe.root_world.base, pixel), pixel);
    EntityId world_id = INVALID_ENTITY_ID;
    const Body2d *entity = (ref.kind == TARGET_KIND_ENTITY)
                                    ? Universe_GetBody2d(&G_Universe, ref.as.entity, &world_id)
                                    : NULL;
    World *entity_world = entity ? Universe_GetWorldById(&G_Universe, world_id) : NULL;
    if (!entity_world || entity_world->kind != WORLD_KIND_2D)
    {
        return;
    }
    const Vector2d point = ResolvePixelToWorldFrame(entity_world, pixel);
    Undo_NoteEdit();
    MatterSystem_Blast(entity_world, (Vector3d){point.x, point.y, entity->z}, tools[GRAPHICS_TOOL_BLAST_RADIUS],
                       tools[GRAPHICS_TOOL_BLAST_SPEED]);
}

// Arm a drag of the selected 3D body body_id grabbed under pixel. False when it is not a body or the grab point
// cannot be found (the ray misses it).
static bool ArmBodyDrag(EntityId body_id, Vector2d pixel);

// A MATTER PAINT stroke: from a press on the SELECTED matter object (with TOOL_MATTER_PAINT active) until the button is
// released, the object's cells under the pointer take the matter card's active material. The stroke owns the press (no
// selection, move or marquee) and is one undo step, noted as it begins.
typedef struct MatterStroke
{
    bool active;
    EntityId id; // The object being painted (a 3D body or a 2D body)
} MatterStroke;
static MatterStroke g_matter_stroke = {0};

// The object under `pixel`: a 3D body when the pointer's ray hits one (*out_is_body true), else a 2D body resolved at
// the pointer, as the Blast tool picks. False when there is neither.
static bool EntityUnderPixel(Vector2d pixel, EntityId *out_id, bool *out_is_body)
{
    float t = 0.0f;
    const EntityId body_id = World3d_PickBody(&G_Universe, PointerRay(pixel), &t);
    if (body_id != INVALID_ENTITY_ID)
    {
        *out_id = body_id;
        *out_is_body = true;
        return true;
    }
    const TargetRef ref = Target_ResolveAtPoint(&G_Universe, ResolvePixelToWorldFrame(&G_Universe.root_world.base, pixel), pixel);
    *out_id = (ref.kind == TARGET_KIND_ENTITY) ? ref.as.entity : INVALID_ENTITY_ID;
    *out_is_body = false;
    return *out_id != INVALID_ENTITY_ID;
}

// Paint the stroke's object where `pixel` touches it, with the brush of the tool settings (radius and depth in the
// object's cells). Nothing when the pointer is off the object.
static void PaintStrokeAt(Vector2d pixel)
{
    EntityId id = INVALID_ENTITY_ID;
    bool is_body = false;
    if (!EntityUnderPixel(pixel, &id, &is_body) || id != g_matter_stroke.id)
    {
        return;
    }
    const float *tools = GraphicsSettings_Get()->tools;
    const int material = MatterFields_ActiveMaterial(id);
    const bool surface_only = tools[GRAPHICS_TOOL_PAINT_SURFACE] >= 0.5f;
    if (is_body)
    {
        // The touched point and the ray's direction in the body's world (the depth reaches in along the ray).
        const Ray3d ray = PointerRay(pixel);
        World3d *world = NULL;
        Ray3d local;
        float t = 0.0f;
        if (World3d_PickBody(&G_Universe, ray, &t) == id && World3d_GetBody(id, &world) &&
            World3d_RayToLocal(world, ray, &local))
        {
            MatterBody3d_PaintAt(id, Ray3d_PointAt(local, t), local.direction, tools[GRAPHICS_TOOL_PAINT_RADIUS],
                               tools[GRAPHICS_TOOL_PAINT_DEPTH], material, surface_only);
        }
        return;
    }
    EntityId world_id = INVALID_ENTITY_ID;
    World *world = Universe_GetBody2d(&G_Universe, id, &world_id) ? Universe_GetWorldById(&G_Universe, world_id) : NULL;
    if (world)
    {
        MatterBody2d_PaintAt(id, ResolvePixelToWorldFrame(world, pixel), tools[GRAPHICS_TOOL_PAINT_RADIUS], material,
                             surface_only);
    }
}

// Begin a stroke when `pixel` is over the selected matter object, painting at once. False (nothing begun) otherwise, so
// the press goes on as usual (a click on another object still selects it).
static bool BeginMatterStroke(Vector2d pixel)
{
    EntityId id = INVALID_ENTITY_ID;
    bool is_body = false;
    if (!EntityUnderPixel(pixel, &id, &is_body) || !EntityRegistry_GetMatter(id) ||
        !SelectionSet_Contains((TargetRef){.kind = TARGET_KIND_ENTITY, .as.entity = id}))
    {
        return false;
    }
    Undo_NoteEdit(); // The whole stroke is one step
    g_matter_stroke = (MatterStroke){.active = true, .id = id};
    PaintStrokeAt(pixel);
    return true;
}

// Gather the followers of the armed body drag: every other selected 3D body in the dragged body's world, with the
// position it has now. Mirrors the 2D SnapshotSelectionMotion: the dragged body must itself be in the selection, and
// members in other worlds (every selected 2D body among them) are skipped.
static void CollectBodyDragFollowers(const World3d *world)
{
    g_body_drag.member_count = 0;
    if (!SelectionSet_Contains((TargetRef){.kind = TARGET_KIND_ENTITY, .as.entity = g_body_drag.body_id}))
    {
        return; // Dragging an unselected body is not a multi-move
    }
    const int selected = SelectionSet_Count();
    for (int i = 0; i < selected; i++)
    {
        TargetRef ref;
        World3d *member_world = NULL;
        if (!SelectionSet_Get(i, &ref) || ref.kind != TARGET_KIND_ENTITY || ref.as.entity == g_body_drag.body_id)
        {
            continue;
        }
        // Only a 3D body of the same world follows. A 2D body never lives in a 3D world (World2d_AddBody refuses),
        // so a selected entity is always in another world and, as in 2D, stays where it is.
        const Body3d *member = World3d_GetBody(ref.as.entity, &member_world);
        if (!member || member_world != world)
        {
            continue;
        }
        if (g_body_drag.member_count >= BODY_DRAG_MAX_MEMBERS)
        {
            LOG_WARN("Body drag: more than %d other bodies selected; the rest do not move.\n", BODY_DRAG_MAX_MEMBERS);
            break;
        }
        g_body_drag.member_ids[g_body_drag.member_count] = ref.as.entity;
        g_body_drag.member_start[g_body_drag.member_count] = member->position;
        g_body_drag.member_count++;
    }
}

static bool ArmBodyDrag(EntityId body_id, Vector2d pixel)
{
    World3d *world = NULL;
    Body3d *body = World3d_GetBody(body_id, &world);
    Ray3d local;
    float t = 0.0f;
    if (!body || !World3d_RayToLocal(world, PointerRay(pixel), &local) ||
        World3d_RayCast(world, local, 0, &t) < 0)
    {
        return false;
    }
    Vector3d grab = Ray3d_PointAt(local, t);
    g_body_drag = (BodyDrag){.active = true, .body_id = body_id, .grab_height = grab.z,
                             .grab_offset = VectorDiff_3d(body->position, grab),
                             .primary_start = body->position,
                             .pending_world_id = INVALID_ENTITY_ID, .refused_world_id = INVALID_ENTITY_ID};
    CollectBodyDragFollowers(world);
    return true;
}

void UniverseSystem_ContinueDragAsBody(EntityId body_id, Vector2d pixel)
{
    if (ArmBodyDrag(body_id, pixel))
    {
        return;
    }
    // The ray misses it (it can land just beside the pointer): grab it at its centre, so it still follows the pointer.
    World3d *world = NULL;
    const Body3d *body = World3d_GetBody(body_id, &world);
    if (body)
    {
        g_body_drag = (BodyDrag){.active = true, .body_id = body_id, .grab_height = body->position.z,
                                 .primary_start = body->position,
                                 .pending_world_id = INVALID_ENTITY_ID, .refused_world_id = INVALID_ENTITY_ID};
        CollectBodyDragFollowers(world);
    }
}

// Move the dragged body so its grab point is where the pointer's ray meets the grab plane (CMD_MOVE_BODY3D, with no
// motion, so it hangs there until released), or into the world the pointer has moved to (see BodyDrag). Ends the drag
// when the body is gone; when it has become an entity, that entity's drag is armed in its place.
static void DriveBodyDrag(Vector2d pixel)
{
    World3d *world = NULL;
    Body3d *body = World3d_GetBody(g_body_drag.body_id, &world);
    if (!body)
    {
        g_body_drag.active = false;
        // Moved out into a 2D world: the drag goes on as the entity's, measured from the pointer as it is now (the
        // entity starts at the pointer), as a drag that crosses into another world is re-seeded.
        DragInteractionState *drag = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
        if (drag && Universe_GetBody2d(&G_Universe, g_body_drag.body_id, NULL) &&
            WorldSystem_ArmEntityDragById(g_body_drag.body_id, false))
        {
            drag->pointer_state.initial_pos = drag->pointer_state.current_pos;
            drag->pointer_state.previous_pos = drag->pointer_state.current_pos;
        }
        return;
    }

    // A move queued last frame has run by now (the command queue drains once a frame): it either took the body to
    // another 3D world or was refused, and a refused world is not asked again.
    if (g_body_drag.pending_world_id != INVALID_ENTITY_ID)
    {
        if (world->base.grid_space.object.id != g_body_drag.pending_world_id)
        {
            g_body_drag.refused_world_id = g_body_drag.pending_world_id;
        }
        else
        {
            g_body_drag.member_count = 0; // It crossed: as in 2D, only the dragged one moves to another world
        }
        g_body_drag.pending_world_id = INVALID_ENTITY_ID;
    }
    EntityId drop_world_id = WorldSystem_ResolveDropWorld(pixel);
    World *drop_world = Universe_GetWorldById(&G_Universe, drop_world_id);
    if (drop_world && drop_world != &world->base && drop_world_id != g_body_drag.refused_world_id)
    {
        if (EnqueueMoveBody2d(g_body_drag.body_id, world->base.grid_space.object.id, drop_world_id, drop_world_id,
                              ResolvePixelToWorldFrame(drop_world, pixel), ENTITY_ROLE_NONE,
                              true)) // User drag: it stays selected (the role mask is unused for a body)
        {
            g_body_drag.pending_world_id = drop_world_id;
        }
        return;
    }

    Ray3d local;
    float t = 0.0f;
    Plane3d grab_plane = {{0.0f, 0.0f, 1.0f}, g_body_drag.grab_height};
    if (!World3d_RayToLocal(world, PointerRay(pixel), &local) || !Ray3d_IntersectPlane(local, grab_plane, &t))
    {
        return; // The plane is behind the camera from here: the body stays where it is
    }
    Vector3d point = Ray3d_PointAt(local, t);
    MoveBody3dCommand move = {.body_id = g_body_drag.body_id,
                              .position = {point.x + g_body_drag.grab_offset.x, point.y + g_body_drag.grab_offset.y,
                                           body->position.z},
                              .orientation = body->orientation};
    EnqueueMoveBody3d(&move);

    // The followers move by the same x/y offset the dragged body has moved since the press, each from its own start
    // and at its own height and orientation. The same command moves them, so each wakes (and what rested on it wakes
    // by the solver's rules) exactly as a single body does. A follower deleted or moved to another world mid-drag no
    // longer resolves in this world and is skipped.
    const float shift_x = move.position.x - g_body_drag.primary_start.x;
    const float shift_y = move.position.y - g_body_drag.primary_start.y;
    for (int i = 0; i < g_body_drag.member_count; i++)
    {
        World3d *member_world = NULL;
        const Body3d *member = World3d_GetBody(g_body_drag.member_ids[i], &member_world);
        if (!member || member_world != world)
        {
            continue;
        }
        MoveBody3dCommand follow = {.body_id = g_body_drag.member_ids[i],
                                    .position = {g_body_drag.member_start[i].x + shift_x,
                                                 g_body_drag.member_start[i].y + shift_y, member->position.z},
                                    .orientation = member->orientation};
        EnqueueMoveBody3d(&follow);
    }
}

// The angle (radians, world-local, about z) of the point where the pointer's ray at `pixel` meets the level plane
// through the body's centre, measured round that centre. False when the plane is behind the camera from there.
static bool PointerAngleRoundBody(const World3d *world, const Body3d *body, Vector2d pixel, float *out_angle)
{
    Ray3d local;
    float t = 0.0f;
    Plane3d centre_plane = {{0.0f, 0.0f, 1.0f}, body->position.z};
    if (!World3d_RayToLocal(world, PointerRay(pixel), &local) || !Ray3d_IntersectPlane(local, centre_plane, &t))
    {
        return false;
    }
    Vector3d point = Ray3d_PointAt(local, t);
    *out_angle = atan2f(point.y - body->position.y, point.x - body->position.x);
    return true;
}

// Arm a Shift+drag turn of the selected 3D body body_id pressed at pixel (BodyDrag.turning). False when it is not a
// body or the pointer's angle round it cannot be found.
static bool ArmBodyTurn(EntityId body_id, Vector2d pixel)
{
    World3d *world = NULL;
    Body3d *body = World3d_GetBody(body_id, &world);
    float angle = 0.0f;
    if (!body || !PointerAngleRoundBody(world, body, pixel, &angle))
    {
        return false;
    }
    g_body_drag = (BodyDrag){.active = true, .body_id = body_id, .turning = true,
                             .start_orientation = body->orientation, .start_angle = angle,
                             .pending_world_id = INVALID_ENTITY_ID, .refused_world_id = INVALID_ENTITY_ID};
    return true;
}

// Turn the body by the angle the pointer has swept round its centre since the press, about the world's vertical axis
// (CMD_MOVE_BODY3D, in place and with no motion, so it hangs as it is turned and falls when released). Ends the turn
// when the body is gone.
static void DriveBodyTurn(Vector2d pixel)
{
    World3d *world = NULL;
    Body3d *body = World3d_GetBody(g_body_drag.body_id, &world);
    float angle = 0.0f;
    if (!body)
    {
        g_body_drag.active = false;
        return;
    }
    if (!PointerAngleRoundBody(world, body, pixel, &angle))
    {
        return;
    }
    // Pre-multiplying applies the sweep about the world's z after the press-time orientation, so a tipped body turns
    // round the vertical, not round its own (tilted) axis.
    Quaternion3d sweep = Quaternion_FromAxisAngle((Vector3d){0.0f, 0.0f, 1.0f}, angle - g_body_drag.start_angle);
    MoveBody3dCommand move = {.body_id = g_body_drag.body_id,
                              .position = body->position,
                              .orientation = Quaternion_Multiply(sweep, g_body_drag.start_orientation)};
    EnqueueMoveBody3d(&move);
}

// Report whether a target ref denotes a thing that can be dragged. ENTITY is always movable; a
// WORLD is movable only when its id resolves to a live, draggable NESTED world (the universe root
// world is a navigation container and is never draggable); CELL and NONE are never movable. A
// stale id (e.g. after a mid-press delete) resolves to NULL and is therefore not movable.
static bool RefIsMovable(TargetRef ref)
{
    switch (ref.kind)
    {
        case TARGET_KIND_ENTITY:
            return true;
        case TARGET_KIND_WORLD:
        {
            World *world = Universe_GetWorldById(&G_Universe, ref.as.world_id);
            return world && world != &G_Universe.root_world.base && World_IsDraggable(world);
        }
        case TARGET_KIND_CELL:
        case TARGET_KIND_NONE:
        default:
            return false;
    }
}

// Compute the drag target for a press: "what movable, already-selected target contains this
// point?". This is a separate lookup from the selection resolve (select_ref) and does NOT call
// Target_ResolveAtPoint again. Precedence (first match wins):
//   1. A selected ENTITY the resolver hit directly (entities are unconditionally movable, so
//      membership is tested directly rather than via RefIsMovable).
//   2. Else the deepest world under the pointer (Target_PickWorldAtPixel) and then its ancestors, nearest
//      first: the first one that is already selected decides. If it is movable (valid + draggable) it
//      is the drag target, so a press on a CELL inside a selected world (or on a hosted world whose
//      parent is selected) drags that selected WORLD. A selected but non-draggable world yields NONE
//      rather than silently handing the drag to its ancestor.
//   3. Else NONE (a subsequent drag becomes a marquee; a release commits the select_ref).
static TargetRef EscalateDragTarget(TargetRef select_ref, Vector2d pointer_universe, Vector2d pointer_pixel)
{
    // Step 1: a selected entity the resolver hit on its polygon.
    if (select_ref.kind == TARGET_KIND_ENTITY && SelectionSet_Contains(select_ref))
    {
        return select_ref;
    }

    // Step 2: the owning nested world, if movable and selected.
    // INVALID_ENTITY_ID means no nested world is under the point (the root is never returned).
    // Walk from the deepest world up through its ancestors (the loop ends at the root, which is never selectable here).
    // The shared pick names the deepest world (a raised 3D world where it is drawn); the root world ends the walk.
    PointerPick pick;
    Target_PickWorldAtPixel(&G_Universe, pointer_universe, pointer_pixel, &pick);
    EntityId candidate = pick.world_id;
    while (candidate != INVALID_ENTITY_ID && !Universe_IsRootWorldId(&G_Universe, candidate))
    {
        TargetRef world_ref = { .kind = TARGET_KIND_WORLD, .as.world_id = candidate };
        if (SelectionSet_Contains(world_ref))
        {
            return RefIsMovable(world_ref) ? world_ref : (TargetRef){ .kind = TARGET_KIND_NONE };
        }
        candidate = Universe_GetWorldParentId(&G_Universe, candidate);
    }

    // Step 3: nothing movable and selected under the press.
    return (TargetRef){ .kind = TARGET_KIND_NONE };
}

// Commit a click selection from the pending press's select_ref. Plain (no modifier) REPLACES the
// set (clear then add); a NONE ref only clears (the empty-space deselect, now on release). A
// modifier TOGGLES the ref into/out of the set. The context world follows the set's primary, so
// no separate world state is updated here. The back-compat primary single-fields are re-synced
// from the set afterwards. A press flagged choose_piece (GamePress) also chooses the collider piece under the pointer.
static void CommitClickSelection(void)
{
    TargetRef select_ref = g_game_press.select_ref;

    if (!g_game_press.modified)
    {
        // Plain click: replace the whole action set with the single resolved ref.
        SelectionSet_Clear(); // REPLACE: drop any prior selection (an empty click deselects everything)
        if (select_ref.kind != TARGET_KIND_NONE)
        {
            SelectionSet_Add(select_ref);
        }
    }
    else
    {
        // Modified click: toggle the ref into/out of the set (ignores NONE).
        SelectionSet_Toggle(select_ref);
    }

    UIState_SyncPrimaryFieldsFromSet(); // keep the back-compat primary fields in step

    // PIECE CHOICE (a 2D or 3D body alike): the plain click above has just made the body the whole selection, so it is
    // the primary even when it was one of several. Choosing a piece is a view setting, not an edit: no undo step.
    if (g_game_press.choose_piece && select_ref.kind == TARGET_KIND_ENTITY)
    {
        const int piece = Target_PickPieceAtPixel(&G_Universe, select_ref.as.entity, g_game_press.pixel);
        if (piece >= 0)
        {
            PanelShared_ChoosePiece(piece);
        }
    }
}

void SyncUniverseCameraToViewport(void)
{
    Camera_SetDestinationFrame(&G_Universe.camera, &game_viewport.frame);
    Camera_SetSourceFrame(&G_Universe.camera, &G_Universe.camera.frame);
}

OrbitCameraController *GetUniverseOrbitCameraController(void)
{
    return &cam_ctrl;
}

bool SetUniverseCameraBasis(Basis2d basis)
{
    Basis2d normalised_basis;
    if (!Basis2d_NormaliseAndValidate(basis, &normalised_basis))
    {
        return false;
    }

    float u_mag = VectorMagnitude_2d(normalised_basis.u);
    G_Universe.camera.rotation = VectorRadians_2d(normalised_basis.u);
    G_Universe.camera.zoom = u_mag;

    if (cam_ctrl.camera == &G_Universe.camera)
    {
        cam_ctrl.target_zoom = G_Universe.camera.zoom;
        cam_ctrl.target_source_focus_coords = G_Universe.camera.source_focus_coords;
    }

    UpdateCameraFull(&G_Universe.camera);
    return true;
}

// Drop per-gesture input state that points at things a scene load destroys: the world-drag id and the
// pending game press (selection ref, armed-move flag). Pure state clear, no side effects on the worlds.
void Universe_ResetTransientInput(void)
{
    g_world_drag_id = INVALID_ENTITY_ID;
    g_game_press = (GamePress){0};
    g_body_drag = (BodyDrag){0};
}

// Copy the camera's plain-value view state (focus, zoom, rotation, tilt, distance, focus height, far ratio, 3D view)
// into `out`. Frame and tunnel
// members hold pointers and matrices owned by the live camera, so they are deliberately left untouched in `out`.
void UniverseSystem_GetCameraState(Camera2d *out)
{
    if (!out)
    {
        return;
    }
    const Camera2d *camera = &G_Universe.camera;
    out->source_focus_coords = camera->source_focus_coords;
    out->zoom = camera->zoom;
    out->rotation = camera->rotation;
    out->tilt = camera->tilt;
    out->distance = camera->distance;
    out->focus_height = camera->focus_height;
    out->far_ratio = camera->far_ratio;
    out->view_3d = camera->view_3d;
}

// Apply a saved view state to the universe camera. The controller targets are set equal to the new values so
// the smoothing does not glide away from (or back to) the old view, then the matrices are rebuilt.
void UniverseSystem_SetCameraState(const Camera2d *in)
{
    if (!in)
    {
        return;
    }
    Camera2d *camera = &G_Universe.camera;
    camera->source_focus_coords = in->source_focus_coords;
    camera->zoom = in->zoom;
    camera->rotation = in->rotation;
    camera->tilt = in->tilt;
    camera->distance = in->distance;
    camera->focus_height = in->focus_height;
    camera->far_ratio = in->far_ratio;
    camera->view_3d = in->view_3d;

    if (cam_ctrl.camera == camera)
    {
        cam_ctrl.target_zoom = camera->zoom;
        cam_ctrl.target_source_focus_coords = camera->source_focus_coords;
    }

    SyncUniverseCameraToViewport();
    UpdateCameraFull(camera);
}

// The default sun's heading and elevation in degrees (the values sun_0 had), converted to radians below.
#define DEFAULT_SUN_HEADING_DEGREES (-123.7f)
#define DEFAULT_SUN_ELEVATION_DEGREES 50.0f

// Attach the default sun to the root world, so a new scene starts with an editable light. A scene LOADED from a file
// brings its own sun (or none) and never runs this. If the attach fails the scene is simply unlit (no lighting effects),
// which is a valid scene.
static void AttachDefaultSun(void)
{
    SunComponentParams params = SunComponent_DefaultParams(); // Strength 0.45, ambient 0.55
    params.heading = DEFAULT_SUN_HEADING_DEGREES * RADIANS_PER_DEGREE;
    params.elevation = DEFAULT_SUN_ELEVATION_DEGREES * RADIANS_PER_DEGREE;
    SunComponent sun;
    if (!SunComponent_Initialise(&sun, &params) ||
        !EntityRegistry_AttachComponent(G_Universe.root_world.base.grid_space.object.id, ENTITY_COMPONENT_SUN, &sun))
    {
        LOG_WARN("Could not attach the default sun; the scene is unlit.\n");
    }
}

void InitUniverseSystem(void)
{
    extern float gravity;

    EntityRegistry_Init();
    // Initialise the engine-owned texture registry here, beside the entity registry: this site runs
    // after InitWindow so the GL context exists when LoadOrGet uploads textures to the GPU.
    TextureRegistry_Init();
    // Load the data-driven tile palette. MUST run AFTER TextureRegistry_Init (tile definitions
    // resolve their optional texture_path to a TextureId at load time) and before InitUI reads
    // TilePalette_TypeCount for the active-tile clamp.
    InitTileCatalogue();
    InitFluidCatalogue(); // The fluid types containers hold (the fluids folder)
    Vector2d universe_resolution = UniverseRenderer_GetResolution();
    G_Universe.resolution = universe_resolution;
    Universe_Init(&G_Universe, ZERO_VECTOR_2D, (Vector2d){7, 5}, gravity);

    Vector2d default_lens_size = {
        game_viewport.frame.local_max.x - game_viewport.frame.local_min.x,
        game_viewport.frame.local_max.y - game_viewport.frame.local_min.y};
    G_Universe.camera = CreateCamera2d(&G_Universe.camera.frame, &game_viewport.frame);
    G_Universe.camera.frame = CreateFrame2d(IDENTITY_BASIS_2D, ZERO_VECTOR_2D, default_lens_size);
    G_Universe.camera.source_focus_coords = ZERO_VECTOR_2D;
    G_Universe.camera.rotation = 0.0f;
    G_Universe.camera.zoom = 1.0f;

    SyncUniverseCameraToViewport();
    cam_ctrl = CreateOrbitCameraController(&G_Universe.camera);
    // The 3D camera functions (the 3D engine's view) must agree with the 2D ground mapping: checked once at start-up
    // over a sweep of camera settings and logged (CAMERA 3D: ...).
    Camera_VerifyProjection(&G_Universe.camera, game_viewport.tunnel.source_to_dest_mtx);
    // The sun's shadow map fit: a ray test of its maths, logged once (SUN SHADOW: ...).
    SunShadow_Verify();
    PointShadow_Verify();
    MatterGrid_Verify(); // The matter grids' islands, resampling, pieces and faces (logs MATTER GRID: ...)
    MatterBench_RunIfRequested(); // Only with MATTER_BENCH set: the matter cell timings (logs MATTER BENCH: ...)

    *GetNextWorldBodyCountPtr() = 1;
    CreateNewWorld(false); // starter world stays unselected so launch shows the ROOT context
    AttachDefaultSun();    // a new scene starts with an editable sun on the root world
}

InputRouteResult UpdateUniverseSystem(const InputFrame *input, InputRouteResult prior_result)
{
    if (!input || prior_result != INPUT_ROUTE_IGNORED)
    {
        return prior_result;
    }

    Matrix3x3 root_world_to_pixel = ResolveWorldToPixelMatrix(&G_Universe.root_world.base, &G_Universe.camera);
    bool cursor_in_game_viewport = ViewportRegion_ContainsPixel(&game_viewport, input->pointer_position);

    if (!camera_diagnostic_printed)
    {
        Vector2d game_viewport_local_centre = ResolveGameViewportLocalCenter();
        Vector2d game_viewport_pixel_centre = TransformCoordinates(root_world_to_pixel, game_viewport_local_centre);
        LOG_INFO("[ROOT CAMERA DIAG] dest_origin=(%.2f, %.2f) src_focus=(%.2f, %.2f) viewport_px_center=(%.2f, %.2f) viewport_local_center=(%.2f, %.2f)\n",
                 G_Universe.camera.tunnel.destination_frame->origin_in_parent.x, G_Universe.camera.tunnel.destination_frame->origin_in_parent.y,
                 G_Universe.camera.source_focus_coords.x, G_Universe.camera.source_focus_coords.y,
                 game_viewport_pixel_centre.x, game_viewport_pixel_centre.y,
                 game_viewport_local_centre.x, game_viewport_local_centre.y);
        camera_diagnostic_printed = true;
    }

    // DELETE acts on the central SelectionSet (the single source of truth for actions). Every
    // selected world is deleted, whichever one is the primary (context) world.
    if (input->delete_pressed && !UIState_TextFieldHasFocus() && SelectionSet_Count() > 0)
    {
        // Every member carries a stable id (entity id, or world id for WORLD/CELL refs), so all
        // deletes are order-independent and enqueue in one scan. A cell whose world is deleted
        // earlier in the same batch is dropped at drain time (its world id no longer resolves).
        EntityId world_ids[UNIVERSE_MAX_WORLDS]; // bounded by the universe's world cap (stack, no alloc)
        int world_count = 0;

        TargetRef *member = NULL;
        LArray_ForEach(&G_UIState.selection_set, TargetRef *, member)
        {
            switch (member->kind)
            {
                case TARGET_KIND_ENTITY:
                    EnqueueDeleteEntity(member->as.entity); // reuse the existing entity-delete path
                    break;
                case TARGET_KIND_WORLD:
                    if (world_count < UNIVERSE_MAX_WORLDS)
                    {
                        world_ids[world_count++] = member->as.world_id;
                    }
                    break;
                case TARGET_KIND_CELL:
                    // Mark absent; the handler resolves the world and lattice coordinate at drain time.
                    EnqueueDeleteCell(member->as.cell.world_id, member->as.cell.lattice_x,
                                      member->as.cell.lattice_y);
                    break;
                default:
                    // NONE members have no delete action in this stage; skip.
                    break;
            }
        }

        EnqueueDeleteWorlds(world_ids, world_count);

        // Clear the set now that every member has been enqueued: enqueue-all-then-clear keeps the
        // ForEach loop reading a stable set, and no ref to a world about to be deleted survives.
        // Keep the back-compat primary fields in step.
        SelectionSet_Clear();
        UIState_SyncPrimaryFieldsFromSet();

        return INPUT_ROUTE_HANDLED;
    }

    UpdateUniverseInput(input, cursor_in_game_viewport);
    DragInteractionState *game_drag_ctx = DragInteraction_GetContext(DRAG_CONTEXT_GAME);

    // A live world-container drag owns the frame on both down AND release frames: the capture is
    // torn down by DragInteraction_EndContextFrame at frame end, so returning CAPTURED here keeps
    // any other stage from claiming it. Entity captures and the marquee deliberately fall through
    // to IGNORED so the (unconditionally-run) world stage drives the entity move / marquee commit.
    if (game_drag_ctx->has_capture &&
        game_drag_ctx->target_kind == DRAG_TARGET_WORLD_CONTAINER)
    {
        return INPUT_ROUTE_CAPTURED;
    }

    // The generic classifier in UpdateUniverseInput has already committed any click selection and
    // armed/driven captures. A press or release frame is consumed here (HANDLED); on a plain down
    // frame we return IGNORED so the world stage can drive an armed entity capture.
    if (input->left_pressed || input->left_released)
    {
        return INPUT_ROUTE_HANDLED;
    }

    return INPUT_ROUTE_IGNORED;
}

void UpdateUniverseInput(const InputFrame *input, bool cursor_in_game_viewport)
{
    if (!input)
    {
        return;
    }

    Matrix3x3 pixel_to_universe = ResolvePixelToWorldMatrix(&G_Universe.root_world.base, &G_Universe.camera);
    DragInteractionState *game_drag_ctx = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
    Vector2d mouse_pixel_coords = input->pointer_position;
    Vector2d mouse_universe_coords = TransformCoordinates(pixel_to_universe, mouse_pixel_coords);

    if (cursor_in_game_viewport)
    {
        float wheel_move = input->wheel_delta;
        Vector2d pan_delta = ZERO_VECTOR_2D;
        float current_speed = cam_ctrl.base_pan_speed / cam_ctrl.target_zoom;

        // Pan in world space, which is y-up (unlike raylib's y-down screen space):
        // W moves the view up (+y) and S moves it down (-y).
        // Behaviour change: panning is skipped while Ctrl is held so Ctrl+S (save) does not also pan the view.
        // Ctrl+W/A/D therefore no longer pan either.
        bool pan_allowed = !input->ctrl_down;
        if (pan_allowed && IsKeyDown(KEY_W))
            pan_delta.y += current_speed;
        if (pan_allowed && IsKeyDown(KEY_S))
            pan_delta.y -= current_speed;
        if (pan_allowed && IsKeyDown(KEY_A))
            pan_delta.x -= current_speed;
        if (pan_allowed && IsKeyDown(KEY_D))
            pan_delta.x += current_speed;

        if (pan_delta.x != 0.0f || pan_delta.y != 0.0f)
        {
            OrbitController_Pan(&cam_ctrl, pan_delta, frame_counter.delta_time);
        }

        if (IsKeyDown(KEY_LEFT_CONTROL))
        {
            if (wheel_move > 0.0f)
                cam_ctrl.target_zoom *= cam_ctrl.zoom_speed;
            else if (wheel_move < 0.0f)
                cam_ctrl.target_zoom /= cam_ctrl.zoom_speed;
        }

        if (IsKeyDown(KEY_LEFT_SHIFT))
        {
            if (wheel_move > 0.0f)
                OrbitController_Rotate(&cam_ctrl, -0.05f);
            else if (wheel_move < 0.0f)
                OrbitController_Rotate(&cam_ctrl, 0.05f);
        }

        // Alt + wheel tilts the camera from flat top-down toward a perspective view of the ground
        // (wheel up tilts further back, wheel down returns toward top-down). Clamped by the camera.
        if (IsKeyDown(KEY_LEFT_ALT))
        {
            if (wheel_move > 0.0f)
                OrbitController_Tilt(&cam_ctrl, 0.05f);
            else if (wheel_move < 0.0f)
                OrbitController_Tilt(&cam_ctrl, -0.05f);
        }
    }

    // ------------------------------------------------------------------------------------------
    // Generic game-viewport interaction: resolve -> escalate -> classify (click=select /
    // drag-selected=move / drag-unselected=marquee). Selection is committed on RELEASE-as-click,
    // never on the bare down frame, so no sub-threshold frame can clobber an existing selection.
    // ------------------------------------------------------------------------------------------

    // MATTER PAINT: a plain press on the selected matter object begins a stroke, which takes the press (the generic
    // press below never runs, so nothing selects, moves or draws a marquee); it paints while held and ends on release.
    if (g_matter_stroke.active)
    {
        if (input->left_down && cursor_in_game_viewport)
        {
            PaintStrokeAt(mouse_pixel_coords);
        }
        if (!input->left_down || input->left_released)
        {
            g_matter_stroke.active = false;
        }
    }
    else if (input->left_pressed && cursor_in_game_viewport && !input->ctrl_down && !input->shift_down &&
             UIState_GetActiveTool() == TOOL_MATTER_PAINT && BeginMatterStroke(mouse_pixel_coords))
    {
        g_game_press = (GamePress){0}; // Not a selection press: its down and release do nothing
        g_body_drag.active = false;
    }
    else if (input->left_pressed && cursor_in_game_viewport)
    {
        // PRESS: resolve the selection ref once and remember the press. Do NOT touch the
        // SelectionSet on this frame.
        g_game_press = (GamePress){
            // Pass the raw pixel alongside the universe point: the universe point drives the
            // "which world" pick, the pixel drives the basis-correct per-world local point.
            .select_ref   = Target_ResolveAtPoint(&G_Universe, mouse_universe_coords, mouse_pixel_coords),
            .valid        = true,
            .modified     = input->ctrl_down || input->shift_down,
            .armed_move   = false,
            .pixel        = mouse_pixel_coords,
        };
        // PIECE CHOICE: an unmodified click on a body chooses the piece under it when the body was already selected
        // (the first click selects the whole body) or when Alt is held (select and choose in one step). A modified
        // click is the toggle-click and never chooses.
        g_game_press.choose_piece = !g_game_press.modified && g_game_press.select_ref.kind == TARGET_KIND_ENTITY &&
                                    (input->alt_down || SelectionSet_Contains(g_game_press.select_ref));
        g_world_drag_id = INVALID_ENTITY_ID; // A new press starts with no world drag armed.
        g_body_drag.active = false;

        // Only a plain (unmodified) press arms a move; a modified press is always a toggle-click,
        // so it never begins a drag (dragging to toggle is not a gesture the model supports).
        // The one exception: Shift pressed on an already-selected 3D body arms a TURN about its vertical axis
        // (BodyDrag.turning). Released without dragging it is still the Shift toggle-click, as the turn only starts
        // once the press drags; a Shift press anywhere else still drags an additive marquee.
        if (g_game_press.modified && input->shift_down && !input->ctrl_down &&
            g_game_press.select_ref.kind == TARGET_KIND_ENTITY &&
            SelectionSet_Contains(g_game_press.select_ref) &&
            World3d_GetBody(g_game_press.select_ref.as.entity, NULL))
        {
            g_game_press.armed_move = ArmBodyTurn(g_game_press.select_ref.as.entity, mouse_pixel_coords);
        }
        else if (!g_game_press.modified)
        {
            TargetRef drag_target = EscalateDragTarget(g_game_press.select_ref, mouse_universe_coords, mouse_pixel_coords);
            if (drag_target.kind == TARGET_KIND_ENTITY && World3d_GetBody(drag_target.as.entity, NULL))
            {
                // A selected 3D body: dragged here, on its grab plane (no DragInteraction capture; see BodyDrag).
                g_game_press.armed_move = ArmBodyDrag(drag_target.as.entity, mouse_pixel_coords);
            }
            else if (drag_target.kind == TARGET_KIND_ENTITY)
            {
                // Entity leaf arm lives in the world stage (it owns the snapshot statics).
                g_game_press.armed_move = WorldSystem_ArmEntityDragById(drag_target.as.entity, false);
            }
            else if (drag_target.kind == TARGET_KIND_WORLD &&
                     UIState_GetActiveTool() != TOOL_CELL_PAINT &&
                     UIState_GetActiveTool() != TOOL_SPAWN)
            {
                // World leaf arm: begin the container capture with the world's current origin as
                // anchor (the same anchor the old lazy threshold-frame path used).
                //
                // Cell-paint/spawn precedence: while TOOL_CELL_PAINT or TOOL_SPAWN is active that
                // tool wins over the world-drag gate, so we SUPPRESS the WORLD_CONTAINER capture
                // even for a selected (draggable) world. Without this guard, pressing inside a
                // selected world arms a container capture, the frame is then handled on the CAPTURED
                // path, and the no-capture click-commit site below (where the cell-paint ADD and the
                // spawn commit live) is skipped — which is exactly why cell paint failed on a
                // selected world. Leaving the press unarmed keeps it on the no-capture click path so
                // the tool commit fires.
                //
                // The capture's target token is &g_world_drag_id (an id, never a World *), so a
                // world deleted or compacted mid-drag is simply not found on the next frame.
                World *world = Universe_GetWorldById(&G_Universe, drag_target.as.world_id);
                if (world)
                {
                    g_world_drag_id = drag_target.as.world_id;
                    DragInteraction_BeginCapture(game_drag_ctx, DRAG_TARGET_WORLD_CONTAINER, &g_world_drag_id,
                                                 world->grid_space.space.frame.origin_in_parent);
                }
                g_game_press.armed_move = game_drag_ctx->has_capture;
            }
        }
    }
    else if (input->left_down && g_game_press.valid && cursor_in_game_viewport)
    {
        // DOWN: drive whatever was armed, or begin a marquee once an unselected-target press drags.
        if (g_body_drag.active)
        {
            if (DragInteraction_IsDragActive(game_drag_ctx, INPUT_DRAG_THRESHOLD_PIXELS))
            {
                if (g_body_drag.turning)
                {
                    DriveBodyTurn(mouse_pixel_coords);
                }
                else
                {
                    DriveBodyDrag(mouse_pixel_coords);
                }
            }
        }
        else if (game_drag_ctx->has_capture)
        {
            // World container moves are applied here; entity captures are driven by the world
            // stage (it owns HandleCapturedEntityDrag), and the marquee just tracks the pointer.
            if (game_drag_ctx->target_kind == DRAG_TARGET_WORLD_CONTAINER &&
                DragInteraction_IsDragActive(game_drag_ctx, INPUT_DRAG_THRESHOLD_PIXELS))
            {
                // Re-resolve the dragged world from its id every frame; a deleted world, the root or a
                // world that stopped being draggable ends the drag.
                World *world = Universe_GetWorldById(&G_Universe, *(const EntityId *)game_drag_ctx->target);
                if (!world || world == &G_Universe.root_world.base || !World_IsDraggable(world))
                {
                    DragInteraction_ClearCapture(game_drag_ctx);
                    g_world_drag_id = INVALID_ENTITY_ID;
                }
                else if (Universe_IsRootWorldId(&G_Universe, world->grid_space.object.parent_id))
                {
                    // A root-level world follows the pointer live: its origin is in universe space, so the root-space
                    // pointer delta applies directly. A hosted world is not touched until release (a ghost follows).
                    // Both points are read on the dragged world's own floor plane, so a raised world stays under the cursor.
                    Vector2d initial_root = ResolvePixelToRootOnWorldPlane(world, game_drag_ctx->pointer_state.initial_pos);
                    Vector2d current_root = ResolvePixelToRootOnWorldPlane(world, game_drag_ctx->pointer_state.current_pos);
                    Vector2d delta = VectorDiff_2d(current_root, initial_root);
                    Undo_NoteEdit(); // The world drag's step (its press snapshot) is taken by its first move
                    Universe_SetWorldOrigin(&G_Universe, world->grid_space.object.id,
                                            VectorSum_2d(game_drag_ctx->target_anchor, delta));
                }
            }
        }
        else if (DragInteraction_IsDragActive(game_drag_ctx, INPUT_DRAG_THRESHOLD_PIXELS))
        {
            // Nothing armed + the press has dragged => the press began on an unselected target
            // (empty space, unselected world/cell/entity). Begin a marquee (anchored at the press
            // position). This is the generic home of the former world-stage marquee begin.
            DragInteraction_BeginCapture(game_drag_ctx, DRAG_TARGET_MARQUEE, NULL,
                                         game_drag_ctx->pointer_state.initial_pos);
        }
    }
    else if (input->left_released && g_game_press.valid)
    {
        // RELEASE: classify the gesture. A capture that never crossed the drag threshold is a
        // CLICK, not a zero-length move, so it runs the selection-commit. Marquee and entity
        // captures are committed/finished by the world stage's release handlers (which run
        // unconditionally); the WORLD_CONTAINER capture is torn down at frame end. The only
        // release work this stage performs directly is the click/no-op selection commit, done
        // when there is no active capture. A modified click always lands here (never armed).
        if (!game_drag_ctx->has_capture)
        {
            bool is_click = DragInteraction_IsClick(game_drag_ctx, INPUT_CLICK_MAX_HOLD_TICKS,
                                                    INPUT_DRAG_THRESHOLD_PIXELS);
            if (is_click && cursor_in_game_viewport)
            {
                CommitClickSelection(); // R5: click -> commit selection
            }
            // else R6: press-hold past the click window with no drag -> no-op, set unchanged.
        }
        else if (!game_drag_ctx->pointer_state.dragged &&
                 (game_drag_ctx->target_kind == DRAG_TARGET_WORLD_ENTITY ||
                  game_drag_ctx->target_kind == DRAG_TARGET_WORLD_CONTAINER) &&
                 DragInteraction_IsClick(game_drag_ctx, INPUT_CLICK_MAX_HOLD_TICKS,
                                         INPUT_DRAG_THRESHOLD_PIXELS))
        {
            // R4: armed a move but never crossed the threshold => treat as a CLICK. The move
            // handlers never ran (travel < 5px), so there is nothing to undo; commit the selection
            // on the resolved ref. The capture itself is cleared at frame end (world container) or
            // by the world stage's entity release handler.
            if (cursor_in_game_viewport)
            {
                CommitClickSelection();
            }
        }
        else if (game_drag_ctx->pointer_state.dragged && game_drag_ctx->target_kind == DRAG_TARGET_WORLD_CONTAINER &&
                 cursor_in_game_viewport)
        {
            // World drop: resolve the release through the shared drop resolver (the ghost uses the same call), then
            // nest / move within the host / un-nest through the command queue, or cancel. A release outside the
            // viewport skips this branch: a hosted world was never mutated, a root-level one stays where it was.
            EntityId world_id = g_world_drag_id;
            EntityId old_parent_id = Universe_GetWorldParentId(&G_Universe, world_id);
            bool root_level = Universe_IsRootWorldId(&G_Universe, old_parent_id);
            // The same plane points the live move and the ghost use (the dragged world's own floor plane).
            const World *dragged_world = Universe_GetWorldById(&G_Universe, world_id);
            Vector2d initial_root = ResolvePixelToRootOnWorldPlane(dragged_world, game_drag_ctx->pointer_state.initial_pos);
            Vector2d current_root = ResolvePixelToRootOnWorldPlane(dragged_world, game_drag_ctx->pointer_state.current_pos);
            EntityId new_parent_id;
            Matrix3x3 world_to_root;
            bool valid = Universe_ResolveWorldDrop(&G_Universe, world_id, current_root,
                                                   VectorDiff_2d(current_root, initial_root), &new_parent_id, &world_to_root);
            if (!valid)
            {
                // Cancel: a root-level world springs back to its pre-drag origin; a hosted one was never moved.
                if (root_level && old_parent_id != INVALID_ENTITY_ID)
                {
                    Universe_SetWorldOrigin(&G_Universe, world_id, game_drag_ctx->target_anchor);
                }
                LOG_INFO("World drop cancelled: no valid position for world #%u here.\n",
                         (unsigned)EntityId_GetSlotIndex(world_id));
            }
            else if (!(root_level && Universe_IsRootWorldId(&G_Universe, new_parent_id)))
            {
                // Nest, move within the host, or un-nest. A free drop of a root-level world needs nothing (it is live).
                EnqueueReparentWorld(world_id, new_parent_id, world_to_root);
            }
        }
        // R1/R3 (a real marquee/move release): no selection change here; the world-stage release
        // handlers commit the marquee / restore entity physics, and the capture is torn down at
        // frame end.

        // TOOL ACTION (additive): fire the active tool on a confirmed click over an entity, but
        // ONLY on the no-capture path. When the press armed an entity drag capture (an
        // already-selected entity), the WORLD stage runs after this one and restores the entity's
        // pre-press velocity in RestoreDraggedEntitiesMotion, which would overwrite a nudge applied
        // here. That captured-click case is nudged in the world stage AFTER the restore instead
        // (see TryHandleEntityDragRelease). Here we handle only the unselected / no-capture click,
        // which has no restore to fight.
        bool tool_click = cursor_in_game_viewport && !game_drag_ctx->has_capture &&
                          !game_drag_ctx->pointer_state.dragged &&
                          DragInteraction_IsClick(game_drag_ctx, INPUT_CLICK_MAX_HOLD_TICKS,
                                                  INPUT_DRAG_THRESHOLD_PIXELS);
        if (tool_click && UIState_GetActiveTool() == TOOL_NUDGE &&
            g_game_press.select_ref.kind == TARGET_KIND_ENTITY)
        {
            Toolbar_ApplyNudgeToEntity(g_game_press.select_ref.as.entity);
        }
        else if (tool_click && UIState_GetActiveTool() == TOOL_BLAST)
        {
            UniverseSystem_BlastAtPixel(mouse_pixel_coords);
        }
        else if (tool_click && UIState_GetActiveTool() == TOOL_CELL_PAINT && G_Universe.camera.view_3d &&
                 PaintVolumeCellAt(mouse_pixel_coords, input->ctrl_down))
        {
            // Done: the click met a 3D world's cells or floor in the 3D view (see PaintVolumeCellAt).
        }
        else if (tool_click && UIState_GetActiveTool() == TOOL_CELL_PAINT)
        {
            // Cell paint: resolve the cell under the pointer presence-agnostically (so a carved-out
            // absent cell is still addressable for re-adding) and enqueue a cell-ADD (mark PRESENT).
            // Does NOT read select_ref, since an absent cell no longer surfaces a TARGET_KIND_CELL
            // ref. Additive: this runs only on a genuine click with no drag/capture, so normal
            // selection/drag is never suppressed.
            //
            // The target is an ABSOLUTE lattice coordinate. A click inside a grid paints in place; a click
            // just outside a nested world's grid (edge-adjacent to one of its PRESENT cells) makes that
            // world grow when the command drains. The root world is never a candidate.
            CellPaintTarget paint_target;
            if (Target_ResolveCellPaintTarget(&G_Universe, mouse_universe_coords, mouse_pixel_coords, &paint_target))
            {
                // Stamp the active paint tile type on commit; EnqueueAddCell marks the cell present
                // AND carries the type to the handler. Re-painting a present cell is allowed (it
                // just changes the cell's colour).
                EnqueueAddCell(paint_target.world_id, paint_target.lattice_x, paint_target.lattice_y,
                               UIState_GetActiveTileType());
            }
            else
            {
                LOG_INFO("Cell paint: no adjacent world cell at this point; nothing to extend.\n");
            }
        }
        else if (tool_click && UIState_GetActiveTool() == TOOL_SPAWN)
        {
            // Spawn tool: place the active catalogue prefab at the cursor in the ROOT WORLD. Reuse
            // the existing CMD_CREATE_ENTITY path (root world only) — no new spawn command, no
            // nested-world targeting. mouse_universe_coords is already the root-world-local position
            // (it is exactly the value the popup assigns to anchor_position), so it is the spawn
            // anchor directly. Additive: this runs only on a genuine click with no drag/capture.
            // Over a 3D world too: the entity is moved into one afterwards (a drag), which makes it a 3D body.
            const int active_prefab = UIState_GetActivePrefab();
            const EntityCreateParams *src = Catalogue_GetParams(active_prefab);
            if (Catalogue_GetBody(active_prefab))
            {
                // A body prefab (a 3D body) stands on the floor of the 3D world under the pointer; any other world
                // refuses it (turning it into a 2D body would drop its pieces, matter and mesh).
                PointerPick body_pick;
                Target_PickWorldAtPixel(&G_Universe, mouse_universe_coords, mouse_pixel_coords, &body_pick);
                const World *pick_world = Universe_GetWorldById(&G_Universe, body_pick.world_id);
                if (pick_world && pick_world->kind == WORLD_KIND_3D)
                {
                    EnqueueSpawnBodyPrefab(body_pick.world_id, Catalogue_GetId(active_prefab), body_pick.local_point);
                }
                else
                {
                    SceneIO_SetStatus("Body prefabs spawn onto a 3D world");
                    LOG_INFO("Spawn: body prefab '%s' refused: the world under the pointer is not 3D.\n",
                             Catalogue_GetId(active_prefab));
                }
            }
            else if (src) // NULL when the catalogue is empty; a click then does nothing.
            {
                // Shallow copy is safe: a prefab-loaded EntityCreateParams has
                // physics.surface.surface_vectors.items == NULL, so the copy aliases no heap buffer.
                EntityCreateParams params = *src;
                // The anchor is the pointer on the picked world's floor plane (the ground point when none is raised).
                PointerPick spawn_pick;
                Target_PickWorldAtPixel(&G_Universe, mouse_universe_coords, mouse_pixel_coords, &spawn_pick);
                params.physics.anchor_position = spawn_pick.root_point; // Resolve cursor -> anchor.
                EnqueueCreateBody2d(&params); // Deferred spawn into the root world (selects on spawn).
            }
        }

        g_game_press.valid = false;
        g_body_drag.active = false; // A dragged body is let go where it is (and falls)
    }

    OrbitController_Update(&cam_ctrl);
}

void DrawUniverse(void)
{
    Matrix3x3 camera_to_pixel = ResolveWorldToPixelMatrix(&G_Universe.root_world.base, &G_Universe.camera);
    CameraViewBox camera_view = GetCameraView(&G_Universe.camera, game_viewport, camera_to_pixel);
    UniverseRenderer_Draw(&G_Universe, camera_view, camera_to_pixel);
}

void DrawUniverseShadows(void)
{
    // The view box is worked out as DrawUniverse does, so the shadow map covers what the world layer will show.
    Matrix3x3 camera_to_pixel = ResolveWorldToPixelMatrix(&G_Universe.root_world.base, &G_Universe.camera);
    CameraViewBox camera_view = GetCameraView(&G_Universe.camera, game_viewport, camera_to_pixel);
    PROFILE_BEGIN(PROF_SHADOWS);
    UniverseRenderer3d_RenderSunShadow(&G_Universe, camera_view);
    UniverseRenderer3d_RenderPointShadows(&G_Universe, camera_view); // After the sun's pass has closed its own target
    PROFILE_END(PROF_SHADOWS);
}

void DrawUniverseLighting(void)
{
    PROFILE_BEGIN(PROF_LIGHTMAP);
    UniverseRenderer_DrawLighting(&G_Universe);
    PROFILE_END(PROF_LIGHTMAP);
}

bool UniverseLightingActive(void)
{
    return UniverseRenderer_LightingActive(&G_Universe);
}

void DrawUniverseOverlays(void)
{
    // Overlay the selection highlight pass on top of the drawn worlds/entities, in world space.
    WorldRenderer_DrawSelectionHighlights(&G_Universe);

    // Preview where a world drag would land (same resolver as the release).
    WorldRenderer_DrawWorldDropGhost(&G_Universe);

    // Draw the live marquee box (pixel space) above the highlights while a box drag is active.
    WorldRenderer_DrawMarquee();
    // The play crosshair, over the finished world layer (nothing unless playing with it on).
    PlayerSystem_DrawCrosshair();
}

// Create a world from the universe's creation params. When `select` is true and creation succeeds,
// the new world REPLACES the selection (same sequence as a plain click) and so becomes the context
// world. Returns the new world's id; a failed creation (INVALID_ENTITY_ID) leaves the selection untouched.
EntityId CreateNewWorld(bool select)
{
    // The new world's default cell fill and line colours come from the palette's world colours.
    const UIWorldColours world_colours = UIPalette_GetWorldColours(NULL);
    EntityId new_world_id = Universe_CreateWorld(&G_Universe, world_colours.cell_fill, world_colours.cell_line,
                                                 camera_marker_colour, G_Universe.next_spawn);
    if (new_world_id != INVALID_ENTITY_ID && select)
    {
        SelectionSet_Clear();
        SelectionSet_Add((TargetRef){ .kind = TARGET_KIND_WORLD, .as.world_id = new_world_id });
        UIState_SyncPrimaryFieldsFromSet(); // clears single-entity fields and fires selection-changed
    }
    return new_world_id;
}

// Create a world using a coordinate-space preset for this call only; see CreateNewWorld for `select`.
// Returns the new world's id, or INVALID_ENTITY_ID on failure.
EntityId CreateNewWorld_Preset(bool select, CoordinateSpacePreset preset)
{
    Vector2d previous_resolution = G_Universe.next_resolution;
    Vector2d previous_basis_u = G_Universe.next_basis_u;
    Vector2d previous_basis_v = G_Universe.next_basis_v;

    G_Universe.next_resolution = preset.resolution;
    G_Universe.next_basis_u = preset.basis.u;
    G_Universe.next_basis_v = preset.basis.v;

    EntityId new_world_id = CreateNewWorld(select);

    G_Universe.next_resolution = previous_resolution;
    G_Universe.next_basis_u = previous_basis_u;
    G_Universe.next_basis_v = previous_basis_v;

    return new_world_id;
}

int GetWorldCount(void) { return Universe_GetWorldCount(&G_Universe); }

Vector2d *GetNextWorldSpawnOriginPtr(void) { return &G_Universe.next_spawn; }
Vector2d *GetNextWorldResolutionPtr(void) { return &G_Universe.next_resolution; }
Vector2d *GetNextWorldBasisUPtr(void) { return &G_Universe.next_basis_u; }
Vector2d *GetNextWorldBasisVPtr(void) { return &G_Universe.next_basis_v; }
float *GetNextWorldGravityPtr(void) { return &G_Universe.next_gravity; }
float *GetNextWorldOriginZPtr(void) { return &G_Universe.next_origin_z; }
float *GetNextWorldScaleZPtr(void) { return &G_Universe.next_scale_z; }
Vector3d *GetNextWorldGravity3Ptr(void) { return &G_Universe.next_gravity3; }
int *GetNextWorldBodyCountPtr(void) { return &G_Universe.next_object_count; }

