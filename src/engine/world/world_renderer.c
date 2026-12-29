/**********************************************************************************************
 *
 *   raylib - Advance Game template
 *
 **********************************************************************************************/
#include "raylib.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>  // snprintf (wall-number labels)
#include <stdlib.h> // qsort (standing-sprite depth sort)
#include <string.h> // strlen (wall-number labels)
#include "common/common.h"
#include "colour/colour.h"
#include "editor/geometry_editor.h"
#include "camera/camera.h"
#include "system/draw_primitives.h"
#include "system/ui_palette.h" // UIPalette_GetWorldColours (world colour roles)
#include "system/debug_overlay_system.h"
#include "system/systems.h"
#include "world/world.h"
#include "system/world_system.h" // WorldGridMode, world_grid_mode, the grid labels setting
#include "world/tile_catalogue.h" // TilePalette_TextureForType (texture accessor)
#include "world/world2d_internal.h"
#include "world/world3d.h"               // A 3D world's layers (its height, drawn by the axes gizmo)
#include "world/entity_gizmos.h"
#include "world/universe.h"
#include "world/universe_renderer.h"
#include "world/world_renderer.h"
#include "world/target_resolver.h"
#include "world/lighting.h"
#include "entities/entity_registry.h" // EntityRegistry_GetSprite (pulls sprite.h / texture_registry.h)
#include "combat/launcher.h"          // Launcher_ResolveFireDirection (the aim indicator)
#include "system/ui/ui_state.h"
#include "system/ui/collider2d_fields.h" // Collider2dFields_ActivePiece (the edited piece's outline)
#include "physics/collider2d.h"          // Collider2d_WorldPiece
#include "world/collider_view.h"         // The collider colour and view (colliders outlined, looks dimmed)
#include "system/player_system.h"        // PlayerSystem_HidesGizmos / IsActive (play mode hides the editor's gizmos unless the play profile keeps them)
#include "world/matter_debris.h"         // A 2D world's matter debris particles
#include "system/shaders.h"             // SHADER_PATH (the 2D matter cell shader)
#include "system/ui_system.h" // UIState_GetContextWorld (the sun arrow)
#include "input/drag_interaction.h"
#include "system/frame_profiler.h"
#include "system/gfx2d.h"          // Gfx2d_* world drawing API
#include "system/graphics_settings.h" // Min line (the zoomed-out outline floor)
#include "system/post_process.h"      // PostFX_ActiveCelBands (the cel shading effect)
#include "ui/text_region.h"           // DrawTextCustom (wall-number labels in the UI's bitmap font)

//----------------------------------------------------------------------------------
// Module Variables Definition (local)
//----------------------------------------------------------------------------------
void DrawCollisions(LArray *collisions, Matrix3x3 space_to_pixel_mtx); // Debug: unused unless re-enabled in DrawWorldEntities
static void DrawBodyVertices(Vector2d *vertices, int vertices_count, Matrix3x3 space_to_pixel_mtx,
                               ColourRgba line_colour, ColourRgba fill_colour, float line_width,
                               const SceneLight *light, float height);
static void DrawRotatedBodyVertices(Vector2d *local_vertices, int vertices_count, Vector2d offset,
                                      Vector2d axis_x, Vector2d axis_y,
                                      Matrix3x3 space_to_pixel_mtx, ColourRgba line_colour,
                                      ColourRgba fill_colour, float line_width, const SceneLight *light, float height);
static void DrawBody2dAxes(const Body2d *body, Matrix3x3 space_to_pixel_mtx);
static void DrawBody2dAABB(const Body2d *body, Matrix3x3 space_to_pixel_mtx);
static void DrawGridSpace(GridSpace2d *grid_space, Matrix3x3 space_to_pixel_mtx);

// Region of a draw space, in that space's local units, that falls inside the game viewport.
typedef struct LocalViewBounds
{
    Vector2d min;
    Vector2d max;
    bool valid; // False when the region is unknown (non-invertible matrix); callers must not cull.
} LocalViewBounds;

// Resolve the part of a draw space the game viewport can see. The space-to-pixel matrix is
// inverted per space, so nested worlds (which have their own local basis and placement) get a
// box in their own units rather than the universe-space camera view box. A degenerate or
// non-finite result is reported as invalid so the caller draws everything instead of culling it all.
static LocalViewBounds ResolveLocalViewBounds(Matrix3x3 space_to_pixel_mtx)
{
    LocalViewBounds bounds = {0};
    CameraViewBox view = GetViewportBoundsInSpace(&game_viewport, space_to_pixel_mtx);

    // Reject non-finite or zero-area boxes (a singular matrix inverts to the zero matrix).
    if (!isfinite(view.origin.x) || !isfinite(view.origin.y) ||
        !isfinite(view.dimensions.x) || !isfinite(view.dimensions.y) ||
        view.dimensions.x <= 0.0f || view.dimensions.y <= 0.0f)
    {
        return bounds;
    }

    bounds.min = view.origin;
    bounds.max = (Vector2d){view.origin.x + view.dimensions.x, view.origin.y + view.dimensions.y};
    bounds.valid = true;
    return bounds;
}

// Conservative visibility test for one entity against a draw space's visible region. The test
// box is centred on the anchor (authoritative position) and padded generously so nothing drawn
// for the entity can be missed: the polygon, the hull/AABB/axes gizmos (which reach about
// 0.75 x bounds from the anchor) and any sprite (offset plus its full size). It may keep a few
// entities that are just off-screen, but it never drops one that is partly on-screen.
//
// A body that reaches up off the ground (airborne, or a building's walls) is drawn above its footprint, so it can be on
// screen while its footprint is not. The test then also uses the region visible at the body's top height (the view
// through the matrix raised to that height) and accepts a hit on the box spanning both regions. Under a camera above
// the body, the visible region at every height in between lies inside that box, so the test stays conservative.
//
//   body     : the entity to test.
//   sprite        : the entity's sprite component, or NULL when it has none.
//   view          : the visible region of the space the entity is drawn in (at ground level).
//   top_height    : how far the drawn body reaches above the ground (0 for a flat body on the ground).
//   space_to_pixel_mtx, height_column : the draw matrix and height column, used to find the raised region.
static bool Body2dIsPotentiallyVisible(const Body2d *body, const SpriteComponent *sprite,
                                          const LocalViewBounds *view, float top_height,
                                          Matrix3x3 space_to_pixel_mtx, Vector3d height_column)
{
    if (!view->valid)
    {
        return true; // Unknown view region: draw rather than risk hiding the entity.
    }

    // Anchor-to-furthest-vertex distance is bounded by the sum of the AABB extents; the bounding
    // radius is added as a second safeguard against a stale AABB.
    float half_extent = body->bounds_size.x + body->bounds_size.y + body->radius;
    if (SpriteComponent_HasTexture(sprite))
    {
        half_extent += (float)VectorMagnitude_2d(sprite->offset) + (float)VectorMagnitude_2d(sprite->size);
    }

    Vector2d view_min = view->min;
    Vector2d view_max = view->max;
    if (top_height > 0.0f)
    {
        Matrix3x3 raised = MatrixRaise_3x3(space_to_pixel_mtx, HeightColumnForDrawing(space_to_pixel_mtx, height_column),
                                       top_height);
        LocalViewBounds raised_view = ResolveLocalViewBounds(raised);
        if (!raised_view.valid)
        {
            return true; // The raised region is unknown: draw rather than risk hiding the entity.
        }
        view_min = (Vector2d){fminf(view_min.x, raised_view.min.x), fminf(view_min.y, raised_view.min.y)};
        view_max = (Vector2d){fmaxf(view_max.x, raised_view.max.x), fmaxf(view_max.y, raised_view.max.y)};
    }

    Vector2d centre = body->anchor_position;
    return (centre.x + half_extent >= view_min.x) && (centre.x - half_extent <= view_max.x) &&
           (centre.y + half_extent >= view_min.y) && (centre.y - half_extent <= view_max.y);
}

// Draw the tight world-space axis-aligned bounds used by the broad phase.
static void DrawBody2dAABB(const Body2d *body, Matrix3x3 space_to_pixel_mtx)
{
    if (!body || !IsGizmoEnabled(GIZMO_AABB))
    {
        return;
    }

    Vector2d min_corner = body->bounds_origin;
    Vector2d max_corner = VectorSum_2d(min_corner, body->bounds_size);
    Vector2d top_right = (Vector2d){max_corner.x, min_corner.y};
    Vector2d bottom_left = (Vector2d){min_corner.x, max_corner.y};

    DrawTransformedLineV(min_corner, top_right, space_to_pixel_mtx, game_default_palette.secondary);
    DrawTransformedLineV(top_right, max_corner, space_to_pixel_mtx, game_default_palette.secondary);
    DrawTransformedLineV(max_corner, bottom_left, space_to_pixel_mtx, game_default_palette.secondary);
    DrawTransformedLineV(bottom_left, min_corner, space_to_pixel_mtx, game_default_palette.secondary);
}

// A distinct outline colour for selected members, kept separate from the gizmo palette so a
// selection highlight never reads as an AABB gizmo. Bright cyan stands out against the world.
static const ColourRgba selection_highlight_colour = {64, 224, 255, 255};

// Marquee box palette: a faint translucent fill and a solid thin outline, kept distinct from the
// selection highlight colour so the live drag box reads as a transient overlay, not a selection.
static const ColourRgba marquee_fill_colour = {64, 224, 255, 40};
static const ColourRgba marquee_line_colour = {64, 224, 255, 200};

// How far the aim indicator extends beyond the muzzle point, in world units.
#define LAUNCHER_AIM_INDICATOR_EXTENSION 0.2f

// Draw the next-shot aim line of a selected entity that holds a Launcher: an arrow from the anchor
// along the direction the next shot would take, ending just past the muzzle. It calls the same
// Launcher_ResolveFireDirection (with the same pointer, Launcher_UserPointer) as firing, so the line always
// matches the shot. Draws nothing without a Launcher or when no direction can be resolved.
static void DrawLauncherAimIndicator(const Body2d *entity, const World *owning_world,
                                     Matrix3x3 space_to_pixel)
{
    const LauncherComponent *launcher = EntityRegistry_GetLauncher(entity->id);
    if (!launcher)
    {
        return;
    }

    Vector2d direction;
    if (!Launcher_ResolveFireDirection(owning_world, entity, launcher, Launcher_UserPointer(owning_world), &direction))
    {
        return;
    }

    float length = Launcher_MuzzleDistance(entity, launcher) + LAUNCHER_AIM_INDICATOR_EXTENSION;
    const Vector2d origin = Launcher_MuzzleOrigin(entity, launcher); // Where the shot starts: the arrow starts there
    Vector2d tip = VectorSum_2d(origin, VectorScale_2d(direction, length));
    DrawTransformedArrowV(origin, tip, space_to_pixel, selection_highlight_colour);
}

// Wall-number labels: the dark translucent plate drawn behind each number, and its margin round the text in pixels.
static const ColourRgba wall_number_plate_colour = {20, 30, 35, 200};
#define WALL_NUMBER_PLATE_MARGIN_PX 3.0f

// Number each wall of a selected entity that has a MATERIAL, so the Walls field of its slots can be filled in: wall i
// is labelled at the middle of footprint edge i (vertex i to vertex i + 1). On a building under a tilted camera the
// label sits half way up the wall; otherwise on the edge itself, raised by the body's height above the ground (z).
// Labels on or behind the near plane are skipped.
static void DrawMaterialWallNumbers(const Body2d *entity, const World *owning_world, const Camera2d *camera,
                                    Matrix3x3 space_to_pixel)
{
    if (!EntityRegistry_GetMaterial(entity->id))
    {
        return;
    }
    int count = (int)entity->surface.surface_vectors.count;
    if (count < 3)
    {
        return;
    }
    if (count > MAX_SHAPE_VERTICES)
    {
        count = MAX_SHAPE_VERTICES;
    }

    // How high the labels sit: half way up the solid under a tilted camera (where walls are drawn), plus the body's own
    // height; at that height the profile may have narrowed (a taper or dome), so the labels are pulled in to match.
    const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(entity->id);
    bool projective = MatrixIsProjective(space_to_pixel);
    bool on_solid = extrusion && projective;
    float label_height = on_solid ? extrusion->height * 0.5f : 0.0f;
    float label_scale = 1.0f;
    if (on_solid)
    {
        ExtrusionRing rings[EXTRUSION_MAX_RINGS];
        int ring_count = Extrusion_BuildRings(extrusion, rings, EXTRUSION_MAX_RINGS);
        label_scale = Extrusion_ScaleAtHeight(rings, ring_count, label_height);
    }
    float lift = entity->z + label_height;
    Matrix3x3 label_mtx = space_to_pixel;
    if (lift > 0.0f)
    {
        Vector3d height_column = ResolveWorldHeightColumn(owning_world, camera);
        label_mtx = MatrixRaise_3x3(space_to_pixel, HeightColumnForDrawing(space_to_pixel, height_column), lift);
    }

    Vector2d footprint[MAX_SHAPE_VERTICES];
    Vector2d world_vertices[MAX_SHAPE_VERTICES];
    Body2d_TransformVertices(entity, footprint, count);
    ExtrudedProfileRing(footprint, count, label_scale, world_vertices);
    for (int wall = 0; wall < count; wall++)
    {
        Vector2d start = world_vertices[wall];
        Vector2d end = world_vertices[(wall + 1) % count];
        Vector2d middle = {(start.x + end.x) * 0.5f, (start.y + end.y) * 0.5f};
        if (projective && MatrixW_3x3_Vector2d(label_mtx, middle) < CAMERA_NEAR_DEPTH_RATIO)
        {
            continue;
        }
        Vector2d pixel = TransformCoordinates(label_mtx, middle);

        char text[4];
        snprintf(text, sizeof text, "%d", wall);
        // The UI's bitmap font, so the labels match the panels. Its run is n glyph advances, less the negative spacing
        // trimmed from the last glyph (the same width DrawTextCustom returns); the plate and text centre on the edge.
        Bitmap_Font label_font = FONT_BASIC_WITH_COLOUR(selection_highlight_colour);
        float text_width = ((float)strlen(text) * (float)BitmapFont_GetGlyphAdvance(&label_font)) -
                           ((float)label_font.scale * label_font.spacing);
        float text_height = (float)BitmapFont_GetRowHeight(&label_font);
        Vector2d text_origin = {floorf(pixel.x - (text_width * 0.5f)), floorf(pixel.y - (text_height * 0.5f))};
        Gfx2d_DrawRect((Vector2d){text_origin.x - WALL_NUMBER_PLATE_MARGIN_PX, text_origin.y - WALL_NUMBER_PLATE_MARGIN_PX},
                     (Vector2d){text_width + (2.0f * WALL_NUMBER_PLATE_MARGIN_PX), text_height + (2.0f * WALL_NUMBER_PLATE_MARGIN_PX)},
                     wall_number_plate_colour);
        DrawTextCustom(text, text_origin, label_font.scale, label_font, selection_highlight_colour);
    }
}

// Draw an axis-aligned box outline (min corner + size) in a given space using the selection
// highlight colour. Shares the four-corner / four-line math with DrawBody2dAABB but is not
// gizmo-gated and takes an explicit colour.
static void DrawSelectionHighlightAABB(Vector2d min_corner, Vector2d size, Matrix3x3 space_to_pixel,
                                       ColourRgba colour)
{
    Vector2d max_corner = VectorSum_2d(min_corner, size);
    Vector2d top_right = (Vector2d){max_corner.x, min_corner.y};
    Vector2d bottom_left = (Vector2d){min_corner.x, max_corner.y};

    DrawTransformedLineV(min_corner, top_right, space_to_pixel, colour);
    DrawTransformedLineV(top_right, max_corner, space_to_pixel, colour);
    DrawTransformedLineV(max_corner, bottom_left, space_to_pixel, colour);
    DrawTransformedLineV(bottom_left, min_corner, space_to_pixel, colour);
}

// Outlines the local rectangle (origin, size) mapped through `local_to_root` at root height `z`, for a world's footprint
// (selection and drop-ghost outlines). z == 0 (the ground, a flat or 2D view, an unraised world) is the existing flat
// outline, unchanged. A raised 3D world is drawn lifted, so its four corners are projected at its floor height z
// (the world's origin z; its z scale only moves the block tops, never the floor) and joined in pixel space. The outline
// is skipped when a corner is behind the camera. `root_to_pixel` is the root-to-pixel matrix of the flat outline.
static void DrawWorldOutline(const Universe *universe, Vector2d origin, Vector2d size, Matrix3x3 local_to_root, float z,
                             Matrix3x3 root_to_pixel, ColourRgba colour)
{
    if (z == 0.0f)
    {
        DrawSelectionHighlightAABB(origin, size, MatrixMultiply_3x3_3x3(root_to_pixel, local_to_root), colour);
        return;
    }
    // The four local corners through the placement, then each projected at height z.
    const Vector2d local_corners[4] = {origin, {origin.x + size.x, origin.y}, {origin.x + size.x, origin.y + size.y},
                                       {origin.x, origin.y + size.y}};
    Vector2d pixels[4];
    for (int i = 0; i < 4; i++)
    {
        const Vector2d root = TransformCoordinates(local_to_root, local_corners[i]);
        bool in_front = false;
        pixels[i] = Camera_ProjectPoint3d(&universe->camera, (Vector3d){root.x, root.y, z},
                                          game_viewport.tunnel.source_to_dest_mtx, &in_front);
        if (!in_front)
        {
            return;
        }
    }
    for (int i = 0; i < 4; i++)
    {
        DrawTransformedLineV(pixels[i], pixels[(i + 1) % 4], IDENTITY_MATRIX_3x3, colour);
    }
}
// The sun gizmo, in screen pixels so it keeps its size at any zoom: the arrow from the ground to the sun's disc, the disc's
// radius and its rays, and the colour (a warm sun yellow, not the selection cyan, so it is not mistaken for a handle).
#define SUN_GIZMO_LENGTH_PX 90.0f
#define SUN_GIZMO_DISC_PX 8.0f
#define SUN_GIZMO_RAY_INNER_PX 11.0f
#define SUN_GIZMO_RAY_OUTER_PX 16.0f
#define SUN_GIZMO_RAYS 8
// Under a flat (top-down) camera the elevation cannot be seen as a tilt, so it shortens the arrow instead: overhead is
// this fraction of the full length, and a sun on the horizon the whole of it.
#define SUN_GIZMO_FLAT_MIN_FRACTION 0.35f
static const ColourRgba sun_gizmo_colour = {255, 214, 92, 255};

// Whether the sun gizmo of `world` is shown: it is the world in focus. That is a world that is itself selected, or the
// root world (the context) while nothing at all is selected; not while an entity or a cell is, so it does not clutter
// editing them.
static bool SunGizmoIsShown(const World *world)
{
    const int selected = SelectionSet_Count();
    if (selected == 0)
    {
        return true;
    }
    for (int i = 0; i < selected; i++)
    {
        TargetRef ref;
        if (SelectionSet_Get(i, &ref) && ref.kind == TARGET_KIND_WORLD && ref.as.world_id == world->grid_space.object.id)
        {
            return true;
        }
    }
    return false;
}

// Draw the sun of the world in focus (see SunGizmoIsShown) as a sun: a disc with rays at the end of a line that runs from
// the middle of the world's grid toward the sun, labelled SUN. The line points along the heading in the world's own
// space (the space the shading uses), and has a constant length on screen. In the tilted 3D view the sun sits up in the
// air at its elevation, so the line leans up from the floor by it (and a raised 3D world's gizmo stands on its drawn
// floor); in a flat view the elevation shortens the line instead. Nothing when that world has no Sun of its own.
static void DrawSunGizmo(const Universe *universe)
{
    World *world = UIState_GetContextWorld();
    const SunComponent *sun = world ? EntityRegistry_GetSun(world->grid_space.object.id) : NULL;
    if (!sun || !SunGizmoIsShown(world))
    {
        return;
    }
    // Where the line starts: the middle of the world's grid (grid_origin plus half the columns and rows along the basis
    // vectors, so a skewed basis is handled), in the world's own space.
    const Space2d *space = &world->grid_space.space;
    const Basis2d basis = space->frame.basis;
    const float half_columns = 0.5f * (float)space->columns;
    const float half_rows = 0.5f * (float)space->rows;
    const Vector2d start = {space->grid_origin.x + (half_columns * basis.u.x) + (half_rows * basis.v.x),
                            space->grid_origin.y + (half_columns * basis.u.y) + (half_rows * basis.v.y)};
    const Vector2d toward = {cosf(sun->heading), sinf(sun->heading)};
    const float floor_z = ResolveWorldFloorHeight(world, &universe->camera);
    Vector2d base_pixel;
    Vector2d direction_pixel; // The line's direction on screen (not yet unit length)
    float length_px = SUN_GIZMO_LENGTH_PX;
    if (Camera_IsTilted3dView(&universe->camera))
    {
        // Through the world's placement to root space; the direction there also carries any rotation or scale of the
        // world. The sun is `reach` units away along its own direction (up by its elevation too); only its screen
        // direction is kept, the length on screen being fixed.
        const Matrix3x3 to_root = world->tunnel.source_to_dest_mtx;
        const Vector2d root_start = TransformCoordinates(to_root, start);
        const Vector2d root_toward_point = TransformCoordinates(to_root, (Vector2d){start.x + toward.x, start.y + toward.y});
        Vector2d flat = {root_toward_point.x - root_start.x, root_toward_point.y - root_start.y};
        const float flat_length = VectorMagnitude_2d(flat);
        if (flat_length < 1e-6f)
        {
            return;
        }
        flat = (Vector2d){flat.x / flat_length, flat.y / flat_length};
        const float reach = 4.0f;
        const Vector3d tip_root = {root_start.x + (flat.x * cosf(sun->elevation) * reach),
                                   root_start.y + (flat.y * cosf(sun->elevation) * reach),
                                   floor_z + (sinf(sun->elevation) * reach)};
        bool base_front = false;
        bool tip_front = false;
        base_pixel = Camera_ProjectPoint3d(&universe->camera, (Vector3d){root_start.x, root_start.y, floor_z},
                                           game_viewport.tunnel.source_to_dest_mtx, &base_front);
        const Vector2d tip_pixel = Camera_ProjectPoint3d(&universe->camera, tip_root,
                                                         game_viewport.tunnel.source_to_dest_mtx, &tip_front);
        if (!base_front || !tip_front)
        {
            return;
        }
        direction_pixel = (Vector2d){tip_pixel.x - base_pixel.x, tip_pixel.y - base_pixel.y};
    }
    else
    {
        // Flat or 2D view: the ground matrix. The line's screen direction is the heading's; the elevation shortens it.
        const Matrix3x3 world_to_pixel = ResolveWorldToPixelMatrix(world, &universe->camera);
        base_pixel = TransformCoordinates(world_to_pixel, start);
        const Vector2d toward_pixel = TransformCoordinates(world_to_pixel, (Vector2d){start.x + toward.x, start.y + toward.y});
        direction_pixel = (Vector2d){toward_pixel.x - base_pixel.x, toward_pixel.y - base_pixel.y};
        length_px *= SUN_GIZMO_FLAT_MIN_FRACTION + ((1.0f - SUN_GIZMO_FLAT_MIN_FRACTION) * cosf(sun->elevation));
    }
    const float direction_length = VectorMagnitude_2d(direction_pixel);
    if (direction_length < 1e-3f)
    {
        return; // Pointing straight at or away from the camera: nothing to draw a line along
    }
    const Vector2d tip = {base_pixel.x + (direction_pixel.x / direction_length * length_px),
                          base_pixel.y + (direction_pixel.y / direction_length * length_px)};
    // The line with a dot where it stands on the floor, then the sun at its end: a disc ringed by short rays.
    Gfx2d_DrawLine(base_pixel, tip, 2.0f, sun_gizmo_colour);
    Gfx2d_DrawCircle(base_pixel, 3.0f, sun_gizmo_colour);
    Gfx2d_DrawCircle(tip, SUN_GIZMO_DISC_PX, sun_gizmo_colour);
    for (int i = 0; i < SUN_GIZMO_RAYS; i++)
    {
        const float angle = (2.0f * PI) * (float)i / (float)SUN_GIZMO_RAYS;
        const Vector2d ray = {cosf(angle), sinf(angle)};
        Gfx2d_DrawLine((Vector2d){tip.x + (ray.x * SUN_GIZMO_RAY_INNER_PX), tip.y + (ray.y * SUN_GIZMO_RAY_INNER_PX)},
                     (Vector2d){tip.x + (ray.x * SUN_GIZMO_RAY_OUTER_PX), tip.y + (ray.y * SUN_GIZMO_RAY_OUTER_PX)}, 2.0f,
                     sun_gizmo_colour);
    }
    // The label, in the UI's own bitmap font, to the right of the rays.
    Bitmap_Font label_font = FONT_BASIC_WITH_COLOUR(sun_gizmo_colour);
    const float text_height = (float)BitmapFont_GetRowHeight(&label_font);
    const Vector2d text_origin = {floorf(tip.x + SUN_GIZMO_RAY_OUTER_PX + 4.0f), floorf(tip.y - (text_height * 0.5f))};
    DrawTextCustom("SUN", text_origin, label_font.scale, label_font, sun_gizmo_colour);
}
// Outline every member of the central selection set. ENTITY members are outlined from their
// AABB in their owning world's space; WORLD members from their cached universe-space bounds.
// CELL members are skipped in Stage 1 (documented limitation) as the draw path does not already
// expose cell geometry; cells still participate in the set and the info-strip count. Unresolved
// members (deleted entity, invalid world, or invalid bounds) are skipped silently. A selected entity
// with a Launcher also gets its aim line (see DrawLauncherAimIndicator), and one with a Material its wall numbers.
// Outline every collider piece of a 2D body (what COLLIDES, apart from the outline you SEE) in the collider colour
// (world/collider_view.h); the piece being edited with the COLLIDER tab open (Collider2dFields_ActivePiece) in its
// brighter shade. Used for the selection and, in the collider view's BOTH and COLLIDER modes, for every entity.
static void DrawColliderPieceOutlines(const Body2d *entity, Matrix3x3 space_to_pixel)
{
    const int active = Collider2dFields_ActivePiece(entity);
    Vector2d corners[COLLIDER2D_MAX_PIECE_POINTS];
    for (int piece = 0; piece < entity->collider.piece_count; piece++)
    {
        const int count = Collider2d_WorldPiece(entity, piece, corners, COLLIDER2D_MAX_PIECE_POINTS);
        const ColourRgba colour = (piece == active) ? COLLIDER_ACTIVE_COLOUR : COLLIDER_COLOUR;
        for (int i = 0; i < count; i++)
        {
            DrawTransformedLineV(corners[i], corners[(i + 1) % count], space_to_pixel, colour);
        }
    }
}

// The world in focus gets its Sun drawn once, as a sun on a line (see DrawSunGizmo for when).
void WorldRenderer_DrawSelectionHighlights(Universe *universe)
{
    if (!universe)
    {
        return;
    }

    TargetRef *ref = NULL;
    LArray_ForEach(&G_UIState.selection_set, TargetRef*, ref)
    {
        switch (ref->kind)
        {
            case TARGET_KIND_ENTITY:
            {
                EntityId owning_world_id = INVALID_ENTITY_ID;
                Body2d *entity = Universe_GetBody2d(universe, ref->as.entity, &owning_world_id);
                if (!entity)
                {
                    break;
                }
                World *owning_world = Universe_GetWorldById(universe, owning_world_id);
                if (!owning_world)
                {
                    break;
                }
                Matrix3x3 space_to_pixel = ResolveWorldToPixelMatrix(owning_world, &universe->camera);
                DrawSelectionHighlightAABB(entity->bounds_origin, entity->bounds_size,
                                           space_to_pixel, selection_highlight_colour);
                DrawColliderPieceOutlines(entity, space_to_pixel);
                DrawLauncherAimIndicator(entity, owning_world, space_to_pixel);
                DrawMaterialWallNumbers(entity, owning_world, &universe->camera, space_to_pixel);
                break;
            }
            case TARGET_KIND_WORLD:
            {
                World *world = Universe_GetWorldById(universe, ref->as.world_id);
                if (!world || !world->bounds_valid)
                {
                    break;
                }
                // bounds.col1 is the universe-space min corner, col2 the max corner.
                Vector2d min_corner = world->bounds.col1;
                Vector2d size = VectorDiff_2d(world->bounds.col2, world->bounds.col1);
                Matrix3x3 universe_to_pixel = ResolveWorldToPixelMatrix(&universe->root_world.base,
                                                                        &universe->camera);
                // A raised 3D world is outlined at its elevated floor, where it is drawn.
                DrawWorldOutline(universe, min_corner, size, IDENTITY_MATRIX_3x3,
                                 ResolveWorldFloorHeight(world, &universe->camera), universe_to_pixel,
                                 selection_highlight_colour);
                break;
            }
            case TARGET_KIND_CELL:
            case TARGET_KIND_NONE:
            default:
                // Cells skipped in Stage 1; NONE never stored.
                break;
        }
    }
    DrawSunGizmo(universe);
}

// Draw the drop preview of a world drag. It calls Universe_ResolveWorldDrop with exactly the release's arguments, so
// the preview cannot disagree with the drop. A hosted world (never moved during the drag) gets a follow outline at the
// pointer. Over a nested host the landing footprint is outlined in the ACTIVE colour, or the host in the DANGER colour
// when no valid position exists. Drawn only past the drag threshold with the pointer in the game viewport (the release
// does nothing elsewhere). Changes no state.
void WorldRenderer_DrawWorldDropGhost(Universe *universe)
{
    DragInteractionState *ctx = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
    if (!universe || !ctx || !ctx->has_capture || ctx->target_kind != DRAG_TARGET_WORLD_CONTAINER ||
        !DragInteraction_IsDragActive(ctx, INPUT_DRAG_THRESHOLD_PIXELS) ||
        !ViewportRegion_ContainsPixel(&game_viewport, ctx->pointer_state.current_pos))
    {
        return;
    }
    EntityId world_id = *(const EntityId *)ctx->target;
    World *world = Universe_GetWorldById(universe, world_id);
    if (!world || world == &universe->root_world.base)
    {
        return;
    }

    // Same pointer and delta expressions as the release handler.
    // Both read on the dragged world's own floor plane, as the live move and the release do.
    Vector2d initial_root = ResolvePixelToRootOnWorldPlane(world, ctx->pointer_state.initial_pos);
    Vector2d current_root = ResolvePixelToRootOnWorldPlane(world, ctx->pointer_state.current_pos);
    Vector2d delta = VectorDiff_2d(current_root, initial_root);
    EntityId parent_id;
    Matrix3x3 world_to_root;
    bool valid = Universe_ResolveWorldDrop(universe, world_id, current_root, delta, &parent_id, &world_to_root);

    Matrix3x3 root_to_pixel = ResolveWorldToPixelMatrix(&universe->root_world.base, &universe->camera);
    const Space2d *space = &world->grid_space.space;
    Vector2d grid_size = {(float)space->columns, (float)space->rows};

    // 1. Hosted world: outline its grid where the pointer has carried it.
    if (!Universe_IsRootWorldId(universe, world->grid_space.object.parent_id))
    {
        Matrix3x3 follow = world->tunnel.source_to_dest_mtx;
        follow.col3.x += delta.x;
        follow.col3.y += delta.y;
        DrawWorldOutline(universe, space->grid_origin, grid_size, follow, ResolveWorldFloorHeight(world, &universe->camera),
                         root_to_pixel, selection_highlight_colour);
    }

    // 2. Root target: nothing more (the live world, or the follow outline, already shows where it lands).
    World *host = Universe_IsRootWorldId(universe, parent_id) ? NULL : Universe_GetWorldById(universe, parent_id);
    if (!host)
    {
        return;
    }

    // 3. Nested host: landing footprint when valid, otherwise the whole host grid in the danger colour.
    if (valid)
    {
        DrawWorldOutline(universe, space->grid_origin, grid_size, world_to_root,
                         ResolveWorldFloorHeight(world, &universe->camera), root_to_pixel,
                         UIPalette_GetRoleColours(NULL, UI_ROLE_ACTIVE).fill);
    }
    else
    {
        const Space2d *host_space = &host->grid_space.space;
        // The host is outlined at its own floor height (it may be raised where the dragged world is not).
        DrawWorldOutline(universe, host_space->grid_origin,
                         (Vector2d){(float)host_space->columns, (float)host_space->rows}, host->tunnel.source_to_dest_mtx,
                         ResolveWorldFloorHeight(host, &universe->camera), root_to_pixel,
                         UIPalette_GetRoleColours(NULL, UI_ROLE_DANGER).fill);
    }
}

// Draw the live marquee selection box while an empty-space box drag is in progress. The rectangle
// is taken straight from the game drag context's screen-pixel start/current points (no coordinate
// conversion), normalised to a top-left origin with positive size so it draws correctly when the
// user drags in any direction. A no-op unless a DRAG_TARGET_MARQUEE capture is currently active.
void WorldRenderer_DrawMarquee(void)
{
    DragInteractionState *ctx = DragInteraction_GetContext(DRAG_CONTEXT_GAME);
    if (!ctx || !ctx->has_capture || ctx->target_kind != DRAG_TARGET_MARQUEE)
    {
        return;
    }

    Vector2d a = ctx->pointer_state.initial_pos;
    Vector2d b = ctx->pointer_state.current_pos;

    // Normalise the two corners into a top-left origin plus a positive width/height.
    float x = fminf(a.x, b.x);
    float y = fminf(a.y, b.y);
    float w = fabsf(a.x - b.x);
    float h = fabsf(a.y - b.y);

    Gfx2d_DrawRect((Vector2d){x, y}, (Vector2d){w, h}, marquee_fill_colour);
    Gfx2d_DrawRectOutline((Vector2d){x, y}, (Vector2d){w, h}, 1.0f, marquee_line_colour);
}

// Fill a simple polygon with ear-clipped triangles (Polygon_Triangulate) so concave outlines remain inside their
// authored boundary instead of relying on a crossing fan. A malformed outline fills only the triangles found before
// the failure. Each triangle is submitted reversed (a, c, b), exactly as the fill always has, which keeps the
// polygon's triangles front-facing on screen.
static void DrawPolygonFill(Vector2d *vertices, int vertices_count, Matrix3x3 space_to_pixel_mtx, ColourRgba fill)
{
    if (!vertices || vertices_count < 3)
    {
        return;
    }
    if (vertices_count > MAX_SHAPE_VERTICES)
    {
        vertices_count = MAX_SHAPE_VERTICES;
    }

    int triangles[3 * (MAX_SHAPE_VERTICES - 2)];
    int triangle_count = Polygon_Triangulate(vertices, vertices_count, triangles);
    for (int i = 0; i < triangle_count; i++)
    {
        // Transformed (and, under a tilted camera, clipped to the near plane) on the way to pixel space.
        DrawTransformedTriangleFill(vertices[triangles[(i * 3) + 0]], vertices[triangles[(i * 3) + 2]],
                                    vertices[triangles[(i * 3) + 1]], space_to_pixel_mtx, fill);
    }
}

// Draw a polygon (world-local vertices): the ear-clipped fill, then the closed outline (line_width pixels) over it,
// rim-lit by `light`'s point lights when given (`height` is the polygon's height above the ground; see
// DrawPolygonOutline).
static void DrawBodyVertices(Vector2d *vertices, int vertices_count, Matrix3x3 space_to_pixel_mtx,
                               ColourRgba line_colour, ColourRgba fill_colour, float line_width,
                               const SceneLight *light, float height)
{
    if (vertices == NULL || vertices_count < 2)
    {
        return;
    }
    DrawPolygonFill(vertices, vertices_count, space_to_pixel_mtx, fill_colour);
    DrawPolygonOutline(vertices, vertices_count, space_to_pixel_mtx, height, light, line_colour, line_width);
}
// Draw a polygon given in an object's local basis (axis_x, axis_y) about `offset`: filled, outlined line_width pixels
// (rim-lit by `light` when given, as DrawBodyVertices).
static void DrawRotatedBodyVertices(Vector2d *local_vertices, int vertices_count, Vector2d offset,
                               Vector2d axis_x, Vector2d axis_y,
                               Matrix3x3 space_to_pixel_mtx, ColourRgba line_colour,
                               ColourRgba fill_colour, float line_width, const SceneLight *light, float height)
{
    if (local_vertices == NULL || vertices_count < 2)
    {
        return;
    }

    // Rebuild the vertex list in world space using the object's current basis.
    Vector2d world_vertices[MAX_SHAPE_VERTICES];
    if (vertices_count > MAX_SHAPE_VERTICES)
    {
        vertices_count = MAX_SHAPE_VERTICES;
    }

    for (int i = 0; i < vertices_count; i++)
    {
        // Map the local vertex through the object's basis into world space.
        Vector2d local_vertex = local_vertices[i];
        world_vertices[i].x = (local_vertex.x * axis_x.x) + (local_vertex.y * axis_y.x) + offset.x;
        world_vertices[i].y = (local_vertex.x * axis_x.y) + (local_vertex.y * axis_y.y) + offset.y;
    }

    DrawBodyVertices(world_vertices, vertices_count, space_to_pixel_mtx, line_colour, fill_colour, line_width, light,
                       height);
}

static void DrawBody2dAxes(const Body2d *body, Matrix3x3 space_to_pixel_mtx)
{
    if (!body || !IsGizmoEnabled(GIZMO_AXES))
    {
        return;
    }

    // Scale each local basis arrow from its corresponding local AABB dimension.
    float x_axis_length = fmaxf(body->bounds_size.x * 0.75f, 0.5f);
    float y_axis_length = fmaxf(body->bounds_size.y * 0.75f, 0.5f);

    Vector2d center = body->anchor_position;
    Vector2d x_axis_end = VectorSum_2d(center, VectorScale_2d(body->local_axis_x, x_axis_length));
    Vector2d y_axis_end = VectorSum_2d(center, VectorScale_2d(body->local_axis_y, y_axis_length));

    DrawTransformedArrowV(center, x_axis_end, space_to_pixel_mtx, COLOUR_GAME_AXIS_X_RGBA);
    DrawTransformedArrowV(center, y_axis_end, space_to_pixel_mtx, COLOUR_GAME_AXIS_Y_RGBA);
}

// The collision markers of a world while the gizmo is on (not in play mode): a cross at each touch that began and a line
// along its normal, fading as the marker ages. Drawn flat on the ground, where the other 2D gizmos sit (the 3D view draws
// the same markers as lines in space).
void DrawCollisionMarkers2d(const World *world, Matrix3x3 space_to_pixel_mtx)
{
    if (!IsGizmoEnabled(GIZMO_COLLISIONS) || PlayerSystem_HidesGizmos())
    {
        return;
    }
    int marker_count = 0;
    const CollisionMarker *markers = Gizmo_CollisionMarkers(&marker_count);
    for (int i = 0; i < marker_count; i++)
    {
        if (markers[i].world_id != world->grid_space.object.id)
        {
            continue;
        }
        const ColourRgba colour = Gizmo_CollisionMarkerColour(&markers[i]);
        const Vector2d p = {markers[i].point.x, markers[i].point.y};
        DrawTransformedLineV((Vector2d){p.x - GIZMO_MARKER_ARM, p.y}, (Vector2d){p.x + GIZMO_MARKER_ARM, p.y},
                             space_to_pixel_mtx, colour);
        DrawTransformedLineV((Vector2d){p.x, p.y - GIZMO_MARKER_ARM}, (Vector2d){p.x, p.y + GIZMO_MARKER_ARM},
                             space_to_pixel_mtx, colour);
        DrawTransformedLineV(p, (Vector2d){p.x + (markers[i].normal.x * GIZMO_MARKER_NORMAL),
                                           p.y + (markers[i].normal.y * GIZMO_MARKER_NORMAL)},
                             space_to_pixel_mtx, colour);
    }
}
void DrawWorldGround(World *world, Camera2d *universe_camera)
{
    PROFILE_BEGIN(PROF_WORLDREGION);
    DrawGridSpace(&world->grid_space, ResolveWorldToPixelMatrix(world, universe_camera));
    PROFILE_END(PROF_WORLDREGION);
}


// The cells gizmo of one 2D body (nothing without a MatterComponent): the outline of each of its matter cells, on the
// ground, turned with the entity (world/matter_body2d.h: cell (x, y) spans origin + (x, y) * cell_size in its axes).
static void DrawMatterCells2d(const Body2d *entity, Matrix3x3 space_to_pixel)
{
    const MatterComponent *matter = EntityRegistry_GetMatter(entity->id);
    const MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid || grid->dim_z != 1)
    {
        return;
    }
    const float size = grid->cell_size;
    for (int y = 0; y < grid->dim_y; y++)
    {
        for (int x = 0; x < grid->dim_x; x++)
        {
            const int material = MatterGrid_MaterialAt(grid, x, y, 0);
            if (material == MATTER_NO_MATERIAL)
            {
                continue;
            }
            const ColourRgba colour = Gizmo_MatterCellColour(material); // Tells painted materials apart
            Vector2d corners[4];
            const float lx[4] = {(float)x, (float)x + 1.0f, (float)x + 1.0f, (float)x};
            const float ly[4] = {(float)y, (float)y, (float)y + 1.0f, (float)y + 1.0f};
            for (int k = 0; k < 4; k++)
            {
                const Vector2d local = {grid->origin.x + (lx[k] * size), grid->origin.y + (ly[k] * size)};
                corners[k] = VectorSum_2d(entity->anchor_position,
                                          VectorSum_2d(VectorScale_2d(entity->local_axis_x, local.x),
                                                       VectorScale_2d(entity->local_axis_y, local.y)));
            }
            for (int k = 0; k < 4; k++)
            {
                DrawTransformedLineV(corners[k], corners[(k + 1) % 4], space_to_pixel, colour);
            }
        }
    }
}

// The 2D view's matter cell shader (matter_cells2d.fs: the per-cell variety), loaded on first use; id 0 when it could not
// be (the looks are then drawn without variety).
static Shader s_matter_cells_shader = {0};
static bool s_matter_cells_shader_tried = false;
static int s_matter_cells_variety_loc = -1;

// Whether any of the palette's materials has a look of its own (a texture, a colour or variety). Without one the entity
// is drawn as before, by its outline's fill alone.
static bool PaletteHasLooks(const MatterPalette *palette)
{
    for (int i = 0; i < palette->count; i++)
    {
        const MatterLook *look = &palette->looks[i];
        if (look->texture_id != INVALID_TEXTURE_ID || look->colour.a > 0 || look->variety > 0.0f)
        {
            return true;
        }
    }
    return false;
}

// A 2D matter entity's TOP, drawn from its cells (`mtx`: the matrix its top is drawn through, raised to the roof for an
// extruded one): the grid's top faces (MatterGrid_UpdateQuads, direction +z, merged per material) as quads tiled with
// each material's look texture once per cell (a plain white cell for a look without one), in its colour (the entity's
// fill colour when it has none), with the per-cell variety from the 2D cell shader. As the 3D view draws a matter body,
// one material at a time. Drawn from the cells rather than the outline's fill, so the holes show (the entity collides by
// its cells too). Returns whether it drew (false for an entity that is not 2D matter, which keeps its outline's fill).
static bool DrawMatterLook2d(const Body2d *entity, Matrix3x3 mtx)
{
    const MatterComponent *matter = EntityRegistry_GetMatter(entity->id);
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid || grid->dim_z != 1)
    {
        return false;
    }
    if (!s_matter_cells_shader_tried)
    {
        s_matter_cells_shader_tried = true;
        s_matter_cells_shader = LoadShader(NULL, SHADER_PATH("matter_cells2d.fs"));
        s_matter_cells_variety_loc =
            s_matter_cells_shader.id ? GetShaderLocation(s_matter_cells_shader, "uCellVariety") : -1;
    }
    MatterGrid_UpdateQuads(grid);
    const float s = grid->cell_size;
    const TextureId plain = TextureRegistry_LoadOrGet("@cell:plain");
    for (int material = 1; material <= matter->palette.count; material++)
    {
        const MatterLook *look = &matter->palette.looks[material - 1];
        const TextureId texture = (look->texture_id != INVALID_TEXTURE_ID) ? look->texture_id : plain;
        const ColourRgba colour = (look->colour.a > 0) ? look->colour : entity->fill_colour;
        TextureRegistry_EnableMipmaps(texture);
        const bool varied = look->variety > 0.0f && s_matter_cells_shader.id != 0;
        if (varied)
        {
            BeginShaderMode(s_matter_cells_shader);
            SetShaderValue(s_matter_cells_shader, s_matter_cells_variety_loc, &look->variety, SHADER_UNIFORM_FLOAT);
        }
        for (int c = 0; c < MatterGrid_ChunkCount(grid); c++)
        {
            int quad_count = 0;
            const MatterQuad *quads = MatterGrid_ChunkQuads(grid, c, &quad_count);
            for (int q = 0; q < quad_count; q++)
            {
                const MatterQuad *quad = &quads[q];
                const int own = (quad->material >= 1 && quad->material <= matter->palette.count) ? quad->material : 1;
                if (quad->direction != 4 || own != material)
                {
                    continue; // Only the top faces (+z), of this material
                }
                // The quad's corners in the entity's axes (size_u along x, size_v along y for a +z face), then in the
                // world; its texture coordinates are its cells.
                const float x0 = grid->origin.x + ((float)quad->x * s), y0 = grid->origin.y + ((float)quad->y * s);
                const float x1 = x0 + ((float)quad->size_u * s), y1 = y0 + ((float)quad->size_v * s);
                const Vector2d local[3] = {{x0, y0}, {x1, y0}, {x0, y1}};
                Vector2d world[3];
                for (int k = 0; k < 3; k++)
                {
                    world[k] = VectorSum_2d(entity->anchor_position,
                                            VectorSum_2d(VectorScale_2d(entity->local_axis_x, local[k].x),
                                                         VectorScale_2d(entity->local_axis_y, local[k].y)));
                }
                DrawTiledQuadInWorld(texture, world[0], world[1], world[2], (Vector2d){(float)quad->x, (float)quad->y},
                                     (Vector2d){(float)(quad->x + quad->size_u), (float)(quad->y + quad->size_v)}, mtx,
                                     colour);
            }
        }
        if (varied)
        {
            EndShaderMode();
        }
    }
    return true;
}

// An entity's outline alone (no fill), through `mtx`, `line_width` pixels wide, rim-lit by `light` at `height` (as
// DrawEntityTop draws it over the fill): for a 2D matter entity, whose top is its cells (DrawMatterLook2d).
static void DrawEntityOutline(const Body2d *entity, Matrix3x3 mtx, float line_width, const SceneLight *light,
                              float height)
{
    int vertices_count = (int)entity->surface.surface_vectors.count;
    if (vertices_count < 3)
    {
        return;
    }
    vertices_count = (vertices_count > MAX_SHAPE_VERTICES) ? MAX_SHAPE_VERTICES : vertices_count;
    Vector2d world_vertices[MAX_SHAPE_VERTICES];
    Body2d_TransformVertices(entity, world_vertices, vertices_count);
    DrawPolygonOutline(world_vertices, vertices_count, mtx, height, light, entity->line_colour, line_width);
}
// The material of the cells along the outline edge `a` -> `b` (in the entity's own axes, as the grid): the edge is
// sampled once per cell along its length, half a cell to each side of it, and the material the most samples land in
// wins (MatterGrid_MajorityMaterial); material 1 when none land in matter (a hull edge clear of the cells).
static int WallMaterial(const MatterGrid *grid, Vector2d a, Vector2d b)
{
    const float s = grid->cell_size;
    const Vector2d d = {b.x - a.x, b.y - a.y};
    const float length = VectorMagnitude_2d(d);
    if (!(length > 0.0f))
    {
        return 1;
    }
    const Vector2d normal = {-d.y / length, d.x / length};
    const int steps = (int)fmaxf(1.0f, roundf(length / s));
    float amount[MATTER_GRID_MAX_MATERIAL + 1] = {0.0f}; // Indexed by a cell's material (MatterGrid_MajorityMaterial)
    for (int k = 0; k < steps; k++)
    {
        const float t = ((float)k + 0.5f) / (float)steps;
        const Vector2d at = {a.x + (d.x * t), a.y + (d.y * t)};
        for (int side = -1; side <= 1; side += 2)
        {
            // The cell half a cell off the edge on this side (one side is inside, the other out).
            const int x = (int)floorf((at.x + (normal.x * (float)side * 0.5f * s) - grid->origin.x) / s);
            const int y = (int)floorf((at.y + (normal.y * (float)side * 0.5f * s) - grid->origin.y) / s);
            const int material = MatterGrid_IsSolid(grid, x, y, 0) ? MatterGrid_MaterialAt(grid, x, y, 0) : 0;
            if (material != MATTER_NO_MATERIAL)
            {
                amount[material] += 1.0f;
                break;
            }
        }
    }
    const int best = MatterGrid_MajorityMaterial(amount);
    return (best != MATTER_NO_MATERIAL) ? best : 1;
}

// The wall faces of a 2D matter entity with cell looks (nothing, false, without): wall i (outline edge i -> i + 1) takes
// the look of the cells along it (WallMaterial), TILE-mapped one cell to a tile so its texture repeats once per cell
// along the wall and up it (the cells are cubes), in the look's colour (the entity's fill when it has none; a plain white
// cell when it has no texture, so the variety still has cells to vary), with the look's variety. `faces` holds `count`.
static bool MatterWallFaces(const Body2d *entity, int count, ExtrusionFace *faces)
{
    const MatterComponent *matter = EntityRegistry_GetMatter(entity->id);
    const MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid || grid->dim_z != 1 || !PaletteHasLooks(&matter->palette) ||
        (int)entity->surface.surface_vectors.count < count)
    {
        return false;
    }
    const Vector2d *local = (const Vector2d *)entity->surface.surface_vectors.items; // The outline in the entity's axes
    const TextureId plain = TextureRegistry_LoadOrGet("@cell:plain");
    for (int wall = 0; wall < count; wall++)
    {
        const MatterLook *look =
            MatterPalette_Look(&matter->palette, WallMaterial(grid, local[wall], local[(wall + 1) % count]));
        const TextureId texture = (look->texture_id != INVALID_TEXTURE_ID) ? look->texture_id : plain;
        const ColourRgba colour = (look->colour.a > 0) ? look->colour : entity->fill_colour;
        TextureRegistry_EnableMipmaps(texture);
        faces[wall] = (ExtrusionFace){.texture_id = texture,
                                      .tint = colour,
                                      .mapping = EXTRUSION_TEXTURE_TILE,
                                      .tile_size = grid->cell_size,
                                      .colour = colour,
                                      .cell_variety = look->variety};
    }
    return true;
}
// The debris particles of a 2D world's matter entities (World2d.matter2d): each a small square of its cell's size in the
// entity's fill colour, raised to its height (under a tilted camera), fading out at the end of its life.
static void DrawMatterParticles2d(const World *world, Matrix3x3 space_to_pixel, Vector3d height_column)
{
    const World2d *world_2d = World_AsConst2d(world);
    const MatterDebrisStore *matter = world_2d ? world_2d->matter2d : NULL;
    if (!matter || matter->particle_count == 0 || PlayerSystem_IsActive())
    {
        return;
    }
    const Vector3d column = HeightColumnForDrawing(space_to_pixel, height_column);
    for (int i = 0; i < matter->particle_count; i++)
    {
        const MatterParticle *particle = MatterDebris_ParticleAt(matter, i);
        ColourRgba colour = particle->colour;
        colour.a = (unsigned char)((float)colour.a * MatterDebris_Alpha(particle));
        const float h = particle->half_size;
        const Vector2d at = {particle->position.x, particle->position.y};
        Vector2d square[4] = {{at.x - h, at.y - h}, {at.x + h, at.y - h}, {at.x + h, at.y + h}, {at.x - h, at.y + h}};
        DrawPolygonFill(square, 4, MatrixRaise_3x3(space_to_pixel, column, particle->position.z), colour);
    }
}

// A nested world's axes while the axes gizmo is on (not in play mode), showing its extents as the 3D view's do: along x
// and y from the grid's first to its last cell line through the world's origin, and for a 3D world up from the origin
// to its height (its layers; under a tilted camera only, as a flat one has no up). The heads are sized in pixels. The
// root world's axes are the universe axes.
static void DrawWorldAxes2d(const World *world, Matrix3x3 space_to_pixel, Vector3d height_column)
{
    if (!IsGizmoEnabled(GIZMO_AXES) || PlayerSystem_HidesGizmos() ||
        Universe_IsRootWorldId(world->universe, world->grid_space.object.id))
    {
        return;
    }
    const Space2d *space = &world->grid_space.space;
    const Vector2d low = space->grid_origin;
    const Vector2d high = {low.x + (float)space->columns, low.y + (float)space->rows};
    DrawTransformedArrowV((Vector2d){low.x, 0.0f}, (Vector2d){high.x, 0.0f}, space_to_pixel, COLOUR_GAME_AXIS_X_RGBA);
    DrawTransformedArrowV((Vector2d){0.0f, low.y}, (Vector2d){0.0f, high.y}, space_to_pixel, COLOUR_GAME_AXIS_Y_RGBA);
    const World3d *world_3d = World_AsConst3d(world);
    if (!world_3d)
    {
        return;
    }
    // The height: the origin on the ground and raised to the top, both in front of the camera, joined in pixels.
    const Matrix3x3 raised = MatrixRaise_3x3(space_to_pixel, HeightColumnForDrawing(space_to_pixel, height_column),
                                             (float)world_3d->layers);
    if (MatrixW_3x3_Vector2d(space_to_pixel, ZERO_VECTOR_2D) < CAMERA_NEAR_DEPTH_RATIO ||
        MatrixW_3x3_Vector2d(raised, ZERO_VECTOR_2D) < CAMERA_NEAR_DEPTH_RATIO)
    {
        return;
    }
    const Vector2d base = TransformCoordinates(space_to_pixel, ZERO_VECTOR_2D);
    const Vector2d top = TransformCoordinates(raised, ZERO_VECTOR_2D);
    if (VectorMagnitude_2d(VectorDiff_2d(top, base)) >= 1.0f)
    {
        DrawTransformedArrowV(base, top, IDENTITY_MATRIX_3x3, COLOUR_GAME_AXIS_Z_RGBA);
    }
}

void DrawWorldEntities(World *world, Camera2d *universe_camera)
{
    PROFILE_BEGIN(PROF_WORLDREGION);
    Matrix3x3 world_to_pixel_mtx = ResolveWorldToPixelMatrix(world, universe_camera);
    SceneLight world_light = Lighting_ResolveForWorld(world->universe, world);
    world_light.shade_bands = PostFX_ActiveCelBands(); // Cel shading effect (0 = smooth)
    ColliderView_DimLight(&world_light);               // The collider view's COLLIDER mode draws looks dimmed
    const Vector3d height_column = ResolveWorldHeightColumn(world, universe_camera);
    DrawBodies2d((LArray *)World_Entities2d(world), world_to_pixel_mtx, height_column, &world_light);
    DrawWorldAxes2d(world, world_to_pixel_mtx, height_column);
    DrawCollisionMarkers2d(world, world_to_pixel_mtx);
    DrawMatterParticles2d(world, world_to_pixel_mtx, height_column);
    GeometryEditor_DrawHandles(world, universe_camera);
    PROFILE_END(PROF_WORLDREGION);
}

// Grid on-screen size thresholds, in pixels per cell (the smaller of the two cell axes).
// Below LINE_MIN the whole grid-line pass is skipped (lines would be noise); raise to hide sooner.
// Below LABEL_MIN the per-cell debug labels are skipped (they would not fit inside the cell).
#define WORLD_GRID_LINE_MIN_CELL_PX 4.0f
#define WORLD_GRID_LABEL_MIN_CELL_PX 40.0f
// Bold world-border line width in pixels (grid lines are 1 px). The border is NOT gated by
// LINE_MIN: it must stay visible when zoomed far out, which is when it is most useful.
#define WORLD_GRID_BORDER_WIDTH_PX 3.0f

// GRID-RUN-HELPERS-BEGIN (pure helpers; the scratch unit test extracts everything up to the END marker)

// Presence query: is the cell at (col, row) really there? Must read out-of-range as absent.
typedef bool (*GridPresenceQuery)(const void *ctx, int col, int row);

// How a cell is drawn by the fill pass.
typedef enum GridFillKind
{
    GRID_FILL_ABSENT = 0, // No cell: nothing to fill.
    GRID_FILL_TEXTURED,   // Draws its own texture quad; never merged into a colour run.
    GRID_FILL_COLOUR      // Plain colour fill; mergeable with neighbours of the same tile_type.
} GridFillKind;

// Fill query: classify the cell at (col, row); for GRID_FILL_COLOUR also reports its tile_type.
typedef GridFillKind (*GridFillQuery)(const void *ctx, int col, int row, int *tile_type);

// Length of the run of colour-filled cells that starts at (col, row), extends along the row and
// stops at col_end (exclusive), the first absent/textured cell, or the first tile_type change.
// The cell at (col, row) must itself be GRID_FILL_COLOUR with tile_type `tile_type`.
static int GridFillRunLength(GridFillQuery query, const void *ctx, int row, int col, int col_end,
                             int tile_type)
{
    int length = 1; // The starting cell is already known to qualify.
    while (col + length < col_end)
    {
        int next_tile = 0;
        if (query(ctx, col + length, row, &next_tile) != GRID_FILL_COLOUR || next_tile != tile_type)
        {
            break;
        }
        length++;
    }
    return length;
}

// Does the grid edge at position `pos` along grid line `line` exist? An edge exists when either
// cell it separates is present. Horizontal: the edge at row boundary y=line spanning column `pos`
// separates cells (pos, line-1) and (pos, line). Vertical: the edge at column boundary x=line
// spanning row `pos` separates cells (line-1, pos) and (line, pos).
static bool GridEdgeExists(GridPresenceQuery present, const void *ctx, bool horizontal, int line,
                           int pos)
{
    if (horizontal)
    {
        return present(ctx, pos, line - 1) || present(ctx, pos, line);
    }
    return present(ctx, line - 1, pos) || present(ctx, line, pos);
}

// Find the next run of consecutive existing edges along one grid line, scanning positions
// [from, to). On success returns true with the run as [*run_start, *run_end) (end exclusive); a
// missing edge (hole) ends the run, so the next call from *run_end starts a new segment.
static bool GridNextEdgeRun(GridPresenceQuery present, const void *ctx, bool horizontal, int line,
                            int from, int to, int *run_start, int *run_end)
{
    int pos = from;
    while (pos < to && !GridEdgeExists(present, ctx, horizontal, line, pos))
    {
        pos++; // Skip missing edges until one exists.
    }
    if (pos >= to)
    {
        return false;
    }
    *run_start = pos;
    while (pos < to && GridEdgeExists(present, ctx, horizontal, line, pos))
    {
        pos++; // Extend while edges keep existing.
    }
    *run_end = pos;
    return true;
}

// Does the grid edge at position `pos` along grid line `line` lie on the WORLD BORDER? It does when
// exactly ONE of the two cells it separates is present, i.e. the outline of the present cells:
// the outside of the grid, the sides of carved holes and any ragged edge. Uses the same edge
// geometry as GridEdgeExists (horizontal: cells (pos, line-1) / (pos, line); vertical: cells
// (line-1, pos) / (line, pos)); out-of-range cells read as absent through the presence query.
static bool GridBorderEdgeExists(GridPresenceQuery present, const void *ctx, bool horizontal,
                                 int line, int pos)
{
    bool before = horizontal ? present(ctx, pos, line - 1) : present(ctx, line - 1, pos);
    bool after = horizontal ? present(ctx, pos, line) : present(ctx, line, pos);
    return before != after;
}

// As GridNextEdgeRun, but over BORDER edges only: finds the next run of consecutive border edges
// along one grid line, scanning positions [from, to). Returns true with the run as
// [*run_start, *run_end) (end exclusive); a non-border edge ends the run.
static bool GridNextBorderRun(GridPresenceQuery present, const void *ctx, bool horizontal, int line,
                              int from, int to, int *run_start, int *run_end)
{
    int pos = from;
    while (pos < to && !GridBorderEdgeExists(present, ctx, horizontal, line, pos))
    {
        pos++; // Skip non-border edges until one exists.
    }
    if (pos >= to)
    {
        return false;
    }
    *run_start = pos;
    while (pos < to && GridBorderEdgeExists(present, ctx, horizontal, line, pos))
    {
        pos++; // Extend while border edges keep existing.
    }
    *run_end = pos;
    return true;
}

// GRID-RUN-HELPERS-END

// Context for the production presence/fill queries below: one grid space and its dimensions.
typedef struct GridQueryContext
{
    const GridSpace2d *grid_space;
    int columns;
    int rows;
} GridQueryContext;

// Production presence query: bounds-checked Cell_IsPresent on the (col, row) cell.
static bool GridCellPresentQuery(const void *ctx, int col, int row)
{
    const GridQueryContext *grid = (const GridQueryContext *)ctx;
    if (col < 0 || row < 0 || col >= grid->columns || row >= grid->rows)
    {
        return false; // Out of range reads as absent.
    }
    return Cell_IsPresent(&grid->grid_space->space, (row * grid->columns) + col);
}

// Production fill query: absent / textured / colour (with its tile_type) for the (col, row) cell.
static GridFillKind GridCellFillQuery(const void *ctx, int col, int row, int *tile_type)
{
    const GridQueryContext *grid = (const GridQueryContext *)ctx;
    int k = (row * grid->columns) + col; // Linear cell index within the full grid.
    if (!GridCellPresentQuery(ctx, col, row))
    {
        return GRID_FILL_ABSENT;
    }
    const Cell *cell = (const Cell *)((const char *)grid->grid_space->space.cells.items +
                                      ((size_t)k * grid->grid_space->space.cells.elem_bytes));
    *tile_type = cell->tile_type;
    return (TilePalette_TextureForType(cell->tile_type) != INVALID_TEXTURE_ID) ? GRID_FILL_TEXTURED
                                                                              : GRID_FILL_COLOUR;
}

// Draw the bold world border: every border edge (see GridBorderEdgeExists) over the visible block,
// merged into runs and drawn through the viewport-clipped helper so it never bleeds into panels.
// Each run is lengthened by `cap_local` at both ends so two thick segments meeting at a convex
// corner overlap and leave no notch (butt caps would otherwise leave a missing corner square).
//
//   grid_query    : presence context for the grid being drawn.
//   mtx           : world-local to pixel transform.
//   colour        : border colour (the grid's own line colour, drawn thicker).
//   col/row_min/max : inclusive visible cell block.
//   gox, goy      : grid origin added to every local coordinate.
//   cap_local     : run end extension in local units (half the line width in cells).
static void DrawGridBorder(const GridQueryContext *grid_query, Matrix3x3 mtx, ColourRgba colour,
                           int col_min, int col_max, int row_min, int row_max,
                           float gox, float goy, float cap_local)
{
    int run_start = 0;
    int run_end = 0;

    // Horizontal border edges: one grid line per row boundary, positions running along columns.
    for (int line = row_min; line <= row_max + 1; line++)
    {
        int from = col_min;
        while (GridNextBorderRun(GridCellPresentQuery, grid_query, true, line, from,
                                 col_max + 1, &run_start, &run_end))
        {
            DrawTransformedLineClippedEx((Vector2d){(float)run_start + gox - cap_local, (float)line + goy},
                                         (Vector2d){(float)run_end + gox + cap_local, (float)line + goy},
                                         mtx, WORLD_GRID_BORDER_WIDTH_PX, colour,
                                         game_viewport.pixel_origin, game_viewport.pixel_end);
            from = run_end;
        }
    }

    // Vertical border edges: one grid line per column boundary, positions running along rows.
    for (int line = col_min; line <= col_max + 1; line++)
    {
        int from = row_min;
        while (GridNextBorderRun(GridCellPresentQuery, grid_query, false, line, from,
                                 row_max + 1, &run_start, &run_end))
        {
            DrawTransformedLineClippedEx((Vector2d){(float)line + gox, (float)run_start + goy - cap_local},
                                         (Vector2d){(float)line + gox, (float)run_end + goy + cap_local},
                                         mtx, WORLD_GRID_BORDER_WIDTH_PX, colour,
                                         game_viewport.pixel_origin, game_viewport.pixel_end);
            from = run_end;
        }
    }
}

// The single resolve point for a cell's fill colour. Today it is the tile palette's colour for the
// cell's tile_type, falling back to the grid's default fill (the palette's world_cell_fill, stored on
// the grid at creation). A per-cell colour or tile added later overrides the default here, and
// nowhere else, so the fill pass needs no change.
static ColourRgba CellFillColour(int tile_type, ColourRgba default_fill)
{
    return TilePalette_ColourForType(tile_type, default_fill);
}

// Draw a grid space. Each PRESENT cell resolves its tile_type through the data-driven tile palette
// (tile_catalogue.c): if the tile_type carries a texture, the cell draws one textured quad into its
// world cell via DrawTextureInWorld; otherwise it falls back to the FILL colour from
// TilePalette_ColourForType(cell->tile_type, grid_space->colour_fill) — a tile_type of 0 resolves
// to the grid's own colour_fill (pixel-identical to before this change), while non-zero types read
// the palette. The grid LINES (grid_space->colour_line via the viewport-clipped
// DrawTransformedLineClippedV path) and the debug labels are unchanged, and absent cells are still
// skipped — only the per-cell fill source changed.
static void DrawGridSpace(GridSpace2d *grid_space, Matrix3x3 world_to_pixel_mtx)
{
    if (grid_space->space.cells.capacity < 1)
    {
        return;
    }

    // Grid geometry is authored in world-local coordinates; the world basis and
    // placement are applied once by world_to_pixel_mtx.

    int columns = grid_space->space.columns;
    int rows = grid_space->space.rows;

    // Cell (column j, row i) occupies local space [j + go.x, j + go.x + 1] x [i + go.y, i + go.y + 1].
    // grid_origin is a whole-number local coordinate that shifts when the world grows on the left/top,
    // so EVERY local coordinate fed to the transform below adds it. (Nested worlds used to have a zero
    // origin, which is why bare (j, i) used to work.)
    const float gox = grid_space->space.grid_origin.x;
    const float goy = grid_space->space.grid_origin.y;

    // View culling: restrict every pass below to the block of cells the game viewport can reach.
    // Cell (j, i) spans [j, j+1] x [i, i+1] in this world's local units, so the visible block is
    // the floor of the local view box clamped to the grid. The floats are clamped BEFORE the int
    // conversion so a hugely zoomed-out view cannot overflow. An unknown view draws the full grid.
    int col_min = 0;
    int col_max = columns - 1;
    int row_min = 0;
    int row_max = rows - 1;
    LocalViewBounds view = ResolveLocalViewBounds(world_to_pixel_mtx);
    if (view.valid)
    {
        // The view box is in local space; subtract grid_origin to get index space before clamping.
        col_min = (int)floorf(ClampFloat(view.min.x - gox, 0.0f, (float)columns));
        col_max = (int)floorf(ClampFloat(view.max.x - gox, -1.0f, (float)columns));
        row_min = (int)floorf(ClampFloat(view.min.y - goy, 0.0f, (float)rows));
        row_max = (int)floorf(ClampFloat(view.max.y - goy, -1.0f, (float)rows));
        if (col_max > columns - 1) col_max = columns - 1;
        if (row_max > rows - 1) row_max = rows - 1;
    }
    if (col_min > col_max || row_min > row_max)
    {
        return; // The whole grid lies outside the viewport: nothing to fill, outline or label.
    }

    // Flattened iteration over the visible block (row-major), so each pass keeps a single loop.
    int visible_columns = col_max - col_min + 1;
    int visible_count = visible_columns * (row_max - row_min + 1);

    // Pixels per cell: the shorter of the two basis-column lengths of the world-to-pixel matrix
    // (so a squashed axis hides detail sooner). Computed once and shared by the line and label gates.
    float cell_px = fminf(sqrtf((world_to_pixel_mtx.col1.x * world_to_pixel_mtx.col1.x) +
                                (world_to_pixel_mtx.col1.y * world_to_pixel_mtx.col1.y)),
                          sqrtf((world_to_pixel_mtx.col2.x * world_to_pixel_mtx.col2.x) +
                                (world_to_pixel_mtx.col2.y * world_to_pixel_mtx.col2.y)));
    PROFILE_SET_CELL_PX(cell_px);

    // Presence/fill queries read cells straight from the full grid (out-of-range reads as absent).
    GridQueryContext grid_query = {grid_space, columns, rows};
    // Base/fallback fill colour for the grid. It is now passed into TilePalette_ColourForType as
    // the default (used for tile_type 0 and any out-of-range index) rather than drawn directly; the
    // raylib Color is computed per present cell from the resolved per-cell colour.
    ColourRgba colour_fill = grid_space->colour_fill;

    PROFILE_BEGIN(PROF_GRIDFILL);
    // FILL: walk each visible row and merge runs of consecutive PRESENT, untextured cells of the
    // same tile_type into ONE parallelogram (two triangles). Any affine world/camera transform maps
    // an axis-aligned local rectangle to a parallelogram, so merging is valid under rotation and
    // shear. Textured cells still draw one quad each via DrawTextureInWorld and break runs; absent
    // cells are skipped, so carved shapes stay non-rectangular.
    for (int i = row_min; i <= row_max; i++)
    {
        int j = col_min;
        while (j <= col_max)
        {
            int tile_type = 0;
            GridFillKind kind = GridCellFillQuery(&grid_query, j, i, &tile_type);
            if (kind == GRID_FILL_ABSENT)
            {
                j++;
                continue;
            }

            // Textured path: one textured quad into the cell's unit quad [j, j+1] x [i, i+1] (centre
            // (j + 0.5, i + 0.5), size 1x1), same world_to_pixel_mtx as the colour quads, rotation 0
            // and opaque white tint. No UV tiling or warp_basis distortion (explicitly deferred).
            if (kind == GRID_FILL_TEXTURED)
            {
                DrawTextureInWorld(TilePalette_TextureForType(tile_type),
                                   (Vector2d){(float)j + gox + 0.5f, (float)i + goy + 0.5f},
                                   (Vector2d){1.0f, 1.0f}, world_to_pixel_mtx,
                                   (ColourRgba){255, 255, 255, 255}, 0.0f);
                j++;
                continue;
            }

            // Colour path: extend the run, then resolve the colour once for the whole run.
            // tile_type 0 resolves to the grid's own colour_fill, so existing worlds are unchanged.
            int run_length = GridFillRunLength(GridCellFillQuery, &grid_query, i, j, col_max + 1,
                                               tile_type);
            ColourRgba fill = CellFillColour(tile_type, colour_fill);

            // The run's four local corners. DrawTransformedQuadFill carries them to pixels through the
            // world basis/placement (clipping to the near plane under a tilted camera) and keeps the
            // vertex order/winding of the per-cell version (the rasteriser culls reversed quads).
            Vector2d cp0 = {(float)j + gox, (float)i + goy};
            Vector2d cp1 = {(float)(j + run_length) + gox, (float)i + goy};
            Vector2d cp2 = {(float)(j + run_length) + gox, (float)(i + 1) + goy};
            Vector2d cp3 = {(float)j + gox, (float)(i + 1) + goy};
            DrawTransformedQuadFill(cp0, cp1, cp2, cp3, world_to_pixel_mtx, fill);
            j += run_length;
        }
    }
    PROFILE_END(PROF_GRIDFILL);

    // The world grid toggle cycles FULL (lines + border) -> BORDER (border only) -> OFF. OFF draws
    // neither; the cell fills above are unaffected.
    if (world_grid_mode == WORLD_GRID_MODE_OFF)
    {
        return;
    }

    PROFILE_BEGIN(PROF_GRIDLINES);

    // LINES (FULL mode only): skipped entirely when cells are too small on screen for a 1 px line
    // to read. Otherwise every grid edge is drawn exactly ONCE (shared interior edges are no longer
    // doubled). An edge exists when either cell it separates is present, so a carved shape keeps
    // its outline and a hole splits runs. Consecutive existing edges merge into one segment,
    // drawn through the viewport-clipped helper so lines never bleed into panels.
    if (world_grid_mode == WORLD_GRID_MODE_FULL && cell_px >= WORLD_GRID_LINE_MIN_CELL_PX)
    {
        ColourRgba colour = grid_space->colour_line;
        int run_start = 0;
        int run_end = 0;

        // Horizontal lines: one per row boundary y = line, with positions running along columns.
        for (int line = row_min; line <= row_max + 1; line++)
        {
            int from = col_min;
            while (GridNextEdgeRun(GridCellPresentQuery, &grid_query, true, line, from,
                                   col_max + 1, &run_start, &run_end))
            {
                DrawTransformedLineClippedV((Vector2d){(float)run_start + gox, (float)line + goy},
                                            (Vector2d){(float)run_end + gox, (float)line + goy},
                                            world_to_pixel_mtx, colour,
                                            game_viewport.pixel_origin, game_viewport.pixel_end);
                from = run_end;
            }
        }

        // Vertical lines: one per column boundary x = line, with positions running along rows.
        for (int line = col_min; line <= col_max + 1; line++)
        {
            int from = row_min;
            while (GridNextEdgeRun(GridCellPresentQuery, &grid_query, false, line, from,
                                   row_max + 1, &run_start, &run_end))
            {
                DrawTransformedLineClippedV((Vector2d){(float)line + gox, (float)run_start + goy},
                                            (Vector2d){(float)line + gox, (float)run_end + goy},
                                            world_to_pixel_mtx, colour,
                                            game_viewport.pixel_origin, game_viewport.pixel_end);
                from = run_end;
            }
        }
    }

    // BORDER (FULL and BORDER modes): the bold outline of the present cells, drawn after the thin
    // lines so it sits on top of them. Not gated by cell size, so the world outline stays visible
    // when zoomed out. Run ends overshoot by half the line width (capped at half a cell) so
    // corners join cleanly; cell_px is the shorter cell axis, so this is slightly generous on the
    // longer one, which only ever hides inside the neighbouring thick segment.
    float cap_local = (cell_px > 0.0f) ? fminf(0.5f * WORLD_GRID_BORDER_WIDTH_PX / cell_px, 0.5f) : 0.0f;
    DrawGridBorder(&grid_query, world_to_pixel_mtx, grid_space->colour_line,
                   col_min, col_max, row_min, row_max, gox, goy, cap_local);
    PROFILE_END(PROF_GRIDLINES);

    // Debug labels only make sense alongside the full grid.
    if (world_grid_mode != WORLD_GRID_MODE_FULL)
    {
        return;
    }

    // Debug label ink: the palette's default cell fill (light ink, as the parchment was before).
    ColourRgba text_colour = UIPalette_GetWorldColours(NULL).cell_fill;

    if (!world_grid_debug_labels_enabled)
    {
        return;
    }

    PROFILE_BEGIN(PROF_GRIDLABELS);
    if (cell_px < WORLD_GRID_LABEL_MIN_CELL_PX)
    {
        PROFILE_END(PROF_GRIDLABELS);
        return;
    }

    for (int n = 0; n < visible_count; n++)
    {
        int i = row_min + (n / visible_columns);
        int j = col_min + (n % visible_columns);
        int k = (i * columns) + j; // Linear cell index within the full grid.
        if (!Cell_IsPresent(&grid_space->space, k))
        {
            continue; // Absent (carved) cells carry no label.
        }
        // Label anchor = the cell's top-left corner (j + go.x, i + go.y) in local space. A derived per-cell origin (Space_CellLocalOrigin)
        // is NOT used: it already contains the basis (grid_origin + j*u + i*v) which world_to_pixel_mtx
        // would apply a second time under a non-orthonormal basis. The second line shows the absolute
        // lattice coordinate so growth is easy to verify.
        Vector2d cell_coords = {(float)j + gox, (float)i + goy};
        Vector2d cell_pixel_coords = TransformCoordinates(world_to_pixel_mtx, cell_coords);
        const char *displayText = TextFormat("%d(%d,%d)\nL(%d,%d)\n(%.0f,%.0f)\n", k, i, j,
                                             j + (int)gox, i + (int)goy, cell_pixel_coords.x, cell_pixel_coords.y);

        Gfx2d_DrawText(displayText, (Vector2d){cell_pixel_coords.x + 2, cell_pixel_coords.y + 2}, 16, 1, text_colour);
    }
    PROFILE_END(PROF_GRIDLABELS);
}

// Colour of the shadow an airborne body (z > 0) casts: its footprint on the ground, dark and translucent.
static const ColourRgba entity_shadow_colour = {0, 0, 0, 70};



// How an entity's body is drawn.
typedef enum EntityDrawKind
{
    ENTITY_DRAW_POLYGON = 0,     // The filled, outlined footprint polygon
    ENTITY_DRAW_FLAT_SPRITE,     // A texture lying on the ground, turning with the entity
    ENTITY_DRAW_UPRIGHT_SPRITE,  // A texture standing up off the ground (a billboard under a tilted camera)
    ENTITY_DRAW_BUILDING,        // An extruded solid: walls far to near, then the roof (tilted camera only)
    ENTITY_DRAW_TEXTURED_POLYGON // A FILL sprite: the polygon filled with the texture, then its outline
} EntityDrawKind;

// One entity's body, resolved once so it can be drawn at once or queued and drawn later in depth order. Everything
// that can stand in front of something else (standing sprites, buildings and any airborne body) is queued; flat things
// on the ground draw at once, underneath all of them.
typedef struct EntityDrawItem
{
    float depth;                // Matrix w of the item's ground point: larger is further from the camera
    float z;                    // Height above the ground (2.5D): the body is drawn raised by it
    EntityDrawKind kind;
    const Body2d *entity;  // Source of the polygon, colours and rotation
    TextureId texture_id;       // Sprite kinds only
    Vector2d sprite_centre;     // Sprite kinds only: the sprite's ground position (anchor plus rotated offset)
    Vector2d sprite_size;       // Sprite kinds only
    ColourRgba tint;            // Sprite kinds only
    float height;               // Building only: the extrusion height
    const ExtrusionComponent *extrusion; // Building only: its profile (a registry pointer, valid for this call)
    // The entity's MATERIAL (textured polygon and building kinds), or NULL. A pointer into the registry's store: no
    // component is attached or removed while one DrawBodies2d call runs, so it stays valid until the queue is drawn.
    const MaterialComponent *material;
} EntityDrawItem;

// Per-call capacity of the depth queue. An item past the cap is drawn at once (unsorted) rather than dropped.
#define ENTITY_DEPTH_QUEUE_CAPACITY 1024
static EntityDrawItem entity_depth_queue[ENTITY_DEPTH_QUEUE_CAPACITY];

// qsort comparator: furthest (largest depth) first, so nearer items draw over farther ones. Equal depths (always the
// case under a flat top-down camera, where w is 1) fall back to height, so a higher body draws over a lower one.
static int CompareEntityDrawDepth(const void *a, const void *b)
{
    const EntityDrawItem *item_a = (const EntityDrawItem *)a;
    const EntityDrawItem *item_b = (const EntityDrawItem *)b;
    if (item_a->depth != item_b->depth)
    {
        return (item_a->depth < item_b->depth) - (item_a->depth > item_b->depth);
    }
    return (item_a->z > item_b->z) - (item_a->z < item_b->z);
}

// The material slot that changes how a surface looks (a texture or a colour), or NULL when the surface draws in the
// entity's fill colour (no material, no covering slot, or a covering slot with neither).
const MaterialSlot *WorldRenderer_LookSlotForSurface(const MaterialComponent *material, MaterialSurface surface,
                                              int wall_index)
{
    const MaterialSlot *slot = Material_SlotForSurface(material, surface, wall_index);
    return MaterialSlot_HasLook(slot) ? slot : NULL;
}

// Classify one visible entity's body into a draw item. `extrusion` is the entity's ExtrusionComponent (NULL when it has
// none or draws a sprite instead); it only makes a building under a tilted camera, since top-down shows the plain
// footprint. `material` is its MaterialComponent or NULL; a sprite with a texture hides it (the sprite replaces the
// whole body).
static EntityDrawItem ResolveEntityDrawItem(const Body2d *body, const SpriteComponent *sprite,
                                            const ExtrusionComponent *extrusion, const MaterialComponent *material,
                                            Matrix3x3 space_to_pixel_mtx)
{
    EntityDrawItem item = {.z = body->z, .kind = ENTITY_DRAW_POLYGON, .entity = body,
                           .texture_id = INVALID_TEXTURE_ID, .material = material};
    Vector2d ground_point = body->anchor_position;

    if (SpriteComponent_HasTexture(sprite))
    {
        // Sprite centre = anchor + offset rotated into the entity's basis (local_axis_x/y), the SAME basis the polygon
        // uses, so the sprite rides the entity's rotation identically.
        item.kind = sprite->upright ? ENTITY_DRAW_UPRIGHT_SPRITE : ENTITY_DRAW_FLAT_SPRITE;
        item.texture_id = sprite->texture_id;
        item.sprite_centre = VectorSum_2d(body->anchor_position,
                                          VectorSum_2d(VectorScale_2d(body->local_axis_x, sprite->offset.x),
                                                       VectorScale_2d(body->local_axis_y, sprite->offset.y)));
        item.sprite_size = sprite->size;
        item.tint = sprite->tint;
        item.material = NULL;
        ground_point = item.sprite_centre;
    }
    else if (extrusion != NULL && MatrixIsProjective(space_to_pixel_mtx))
    {
        item.kind = ENTITY_DRAW_BUILDING;
        item.height = extrusion->height;
        item.extrusion = extrusion;
    }
    else if (WorldRenderer_LookSlotForSurface(material, MATERIAL_SURFACE_TOP, 0))
    {
        item.kind = ENTITY_DRAW_TEXTURED_POLYGON;
    }

    item.depth = MatrixW_3x3_Vector2d(space_to_pixel_mtx, ground_point);
    return item;
}

// Whether a draw item must wait for the depth pass. Under a tilted camera anything that stands up (standing sprites,
// buildings) or floats (z > 0) can cover things behind it; top-down only airborne bodies, which must draw over the
// ground. Everything else draws at once, in entity order, as before the queue existed.
static bool EntityDrawItemIsDeferred(const EntityDrawItem *item, bool projective)
{
    if (item->z > 0.0f)
    {
        return true;
    }
    return projective && (item->kind == ENTITY_DRAW_UPRIGHT_SPRITE || item->kind == ENTITY_DRAW_BUILDING);
}

// Texture coordinates for a textured TOP surface, from the entity's LOCAL vertices (before rotation and placement), so
// the texture is fixed to the body and moves and turns with it. STRETCH maps the local bounds onto the whole texture
// once; TILE repeats it every tile_size world units from the corner of the local bounds (not the centre, which would
// split the first tile: a 1 x 1 body with 1-unit tiles would show four quarter tiles). u runs along local +x and v
// along local +y, as for a sprite. WRAP has nothing to wrap round on a flat face, so it maps as STRETCH.
void WorldRenderer_TopTextureCoords(const Vector2d *local_vertices, int count, const MaterialSlot *slot,
                                    Vector2d *out_uvs)
{
    Vector2d local_min = local_vertices[0];
    Vector2d local_max = local_vertices[0];
    for (int i = 1; i < count; i++)
    {
        local_min = (Vector2d){fminf(local_min.x, local_vertices[i].x), fminf(local_min.y, local_vertices[i].y)};
        local_max = (Vector2d){fmaxf(local_max.x, local_vertices[i].x), fmaxf(local_max.y, local_vertices[i].y)};
    }
    float width = local_max.x - local_min.x;
    float height = local_max.y - local_min.y;
    bool tile = slot->mapping == MATERIAL_MAPPING_TILE && slot->tile_size > 0.0f;

    for (int i = 0; i < count; i++)
    {
        if (tile)
        {
            out_uvs[i] = (Vector2d){(local_vertices[i].x - local_min.x) / slot->tile_size,
                                    (local_vertices[i].y - local_min.y) / slot->tile_size};
        }
        else
        {
            out_uvs[i] = (Vector2d){width > 0.0f ? (local_vertices[i].x - local_min.x) / width : 0.0f,
                                    height > 0.0f ? (local_vertices[i].y - local_min.y) / height : 0.0f};
        }
    }
}

// Draw an entity's TOP surface (its footprint polygon) through `mtx`: textured from `slot` when it has a texture,
// filled with the slot's colour when it has one of those instead, otherwise with the entity's fill colour; the outline
// goes on top either way, `line_width` pixels wide (EntityLineWidthOnScreen), rim-lit by `light`'s point lights at
// `height` above the ground (DrawPolygonOutline).
static void DrawEntityTop(const Body2d *entity, const MaterialSlot *slot, Matrix3x3 mtx, float line_width,
                          const SceneLight *light, float height)
{
    int vertices_count = (int)entity->surface.surface_vectors.count;
    if (!slot || slot->texture_id == INVALID_TEXTURE_ID || vertices_count < 3)
    {
        ColourRgba fill = (slot && slot->colour.a > 0) ? slot->colour : entity->fill_colour;
        DrawRotatedBodyVertices(entity->surface.surface_vectors.items, entity->surface.surface_vectors.count,
                                  entity->anchor_position, entity->local_axis_x, entity->local_axis_y, mtx,
                                  entity->line_colour, fill, line_width, light, height);
        return;
    }
    if (vertices_count > MAX_SHAPE_VERTICES)
    {
        vertices_count = MAX_SHAPE_VERTICES;
    }

    // The texture fills the polygon (transparent texels show what is beneath), then the outline goes on top.
    const Vector2d *local_vertices = (const Vector2d *)entity->surface.surface_vectors.items;
    Vector2d world_vertices[MAX_SHAPE_VERTICES];
    Vector2d uvs[MAX_SHAPE_VERTICES];
    Body2d_TransformVertices(entity, world_vertices, vertices_count);
    WorldRenderer_TopTextureCoords(local_vertices, vertices_count, slot, uvs);
    DrawTexturedPolygonInWorld(slot->texture_id, world_vertices, uvs, vertices_count, mtx, slot->tint);
    DrawPolygonOutline(world_vertices, vertices_count, mtx, height, light, entity->line_colour, line_width);
}

// Draw a building's roof: the entity's footprint scaled about its centroid by `scale` (the top ring of its profile),
// through the matrix raised to the roof's height. Textured from `slot` when it has one (the texture still covers the
// whole roof: the coordinates come from the unscaled local vertices), else the slot's colour, else the entity's fill
// colour; outlined on top, `line_width` pixels wide, rim-lit by `light`'s point lights at `height` (the roof's height
// above the ground).
static void DrawEntityRoof(const Body2d *entity, const MaterialSlot *slot, float scale, Matrix3x3 roof_mtx,
                           float line_width, const SceneLight *light, float height)
{
    int vertices_count = (int)entity->surface.surface_vectors.count;
    if (vertices_count < 3)
    {
        return;
    }
    if (vertices_count > MAX_SHAPE_VERTICES)
    {
        vertices_count = MAX_SHAPE_VERTICES;
    }
    Vector2d world_vertices[MAX_SHAPE_VERTICES];
    Vector2d roof_vertices[MAX_SHAPE_VERTICES];
    Body2d_TransformVertices(entity, world_vertices, vertices_count);
    ExtrudedProfileRing(world_vertices, vertices_count, scale, roof_vertices);
    if (!slot || slot->texture_id == INVALID_TEXTURE_ID)
    {
        ColourRgba fill = (slot && slot->colour.a > 0) ? slot->colour : entity->fill_colour;
        DrawBodyVertices(roof_vertices, vertices_count, roof_mtx, entity->line_colour, fill, line_width, light,
                           height);
        return;
    }
    Vector2d uvs[MAX_SHAPE_VERTICES];
    WorldRenderer_TopTextureCoords((const Vector2d *)entity->surface.surface_vectors.items, vertices_count, slot, uvs);
    DrawTexturedPolygonInWorld(slot->texture_id, roof_vertices, uvs, vertices_count, roof_mtx, slot->tint);
    DrawPolygonOutline(roof_vertices, vertices_count, roof_mtx, height, light, entity->line_colour, line_width);
}

// The wall-drawing form of a material slot (the same mapping values, in the drawing layer's own type).
ExtrusionFace WorldRenderer_FaceFromSlot(const MaterialSlot *slot)
{
    ExtrusionTextureMapping mapping = EXTRUSION_TEXTURE_STRETCH;
    if (slot->mapping == MATERIAL_MAPPING_TILE)
    {
        mapping = EXTRUSION_TEXTURE_TILE;
    }
    else if (slot->mapping == MATERIAL_MAPPING_WRAP)
    {
        mapping = EXTRUSION_TEXTURE_WRAP;
    }
    return (ExtrusionFace){.texture_id = slot->texture_id, .tint = slot->tint, .mapping = mapping,
                           .tile_size = slot->tile_size, .colour = slot->colour};
}

// How far an outline may grow past its authored width when zoomed in (zoomed out, it never drops below the Min line
// graphics option).
#define LINE_WIDTH_MAX_GROWTH 2.0f

// An entity's outline width on screen. Line Width is authored in pixels at the reference scale (zoom 1, on the ground at
// the camera's focus), and scales with how large the entity is drawn: zooming out or moving away from the camera thins
// the line in step with the object, so it keeps its share of the shape. Clamped so it never grows past
// LINE_WIDTH_MAX_GROWTH times the authored width and never falls below the Min line graphics option (1 px by default),
// which wins over the growth limit when it is the larger.
//
// "How large it is drawn" is ScreenScaleAtPoint at the entity's anchor, the same measure that sizes standing sprites:
// it includes the camera zoom, the world's own scale and, under a tilted camera, the depth, and is taken along the line
// of constant depth, so the foreshortening of the ground along the view direction does not thin the line.
static float EntityLineWidthOnScreen(float authored_width, const Body2d *entity, Matrix3x3 mtx)
{
    if (authored_width <= 0.0f)
    {
        return 0.0f; // No outline
    }
    float stretch = ScreenScaleAtPoint(mtx, entity->anchor_position);

    // The reference: pixels per world unit of the root world at zoom 1.
    float reference = VectorMagnitude_2d(game_viewport.pixel_v);
    if (!isfinite(stretch) || stretch <= 0.0f || reference <= 0.0f)
    {
        return authored_width; // Behind the camera or a degenerate matrix: keep the authored width
    }
    float width = fminf(authored_width * (stretch / reference), authored_width * LINE_WIDTH_MAX_GROWTH);
    return fmaxf(width, GraphicsSettings_Get()->min_line_width);
}

// Keep an emissive entity's drawn footprint (scaled about its centroid by `scale`: 1 for its top, the top ring's scale
// for a roof) out of the darkness at `emissive` brightness, through `mtx`. Nothing when it is not emissive.
static void MaskEmissiveFootprint(const Body2d *entity, float scale, Matrix3x3 mtx, float emissive)
{
    int vertices_count = (int)entity->surface.surface_vectors.count;
    if (emissive <= 0.0f || vertices_count < 3)
    {
        return;
    }
    if (vertices_count > MAX_SHAPE_VERTICES)
    {
        vertices_count = MAX_SHAPE_VERTICES;
    }
    Vector2d world_vertices[MAX_SHAPE_VERTICES];
    Body2d_TransformVertices(entity, world_vertices, vertices_count);
    if (scale != 1.0f)
    {
        Vector2d ring_vertices[MAX_SHAPE_VERTICES];
        ExtrudedProfileRing(world_vertices, vertices_count, scale, ring_vertices);
        AddEmissiveMask(ring_vertices, vertices_count, mtx, emissive);
        return;
    }
    AddEmissiveMask(world_vertices, vertices_count, mtx, emissive);
}

// Draw one entity's body. An airborne body is drawn from a base raised by its height (its shadow is already on the
// ground). A building is its walls far to near, then the roof: the TOP surface drawn with a matrix raised by the
// building's height. Each surface takes its texture from the entity's material (see Material_SlotForSurface).
static void DrawEntityBody(const EntityDrawItem *item, Matrix3x3 space_to_pixel_mtx, Vector3d height_column,
                           const SceneLight *light)
{
    const Body2d *entity = item->entity;
    // An entity carrying a point light is not lit by it: the light sits in or on its body (a lamp post's top), and
    // would light its walls from within.
    SceneLight own_light;
    if (light && EntityRegistry_GetLight(entity->id))
    {
        own_light = SceneLight_WithoutPointLight(light, entity->id);
        light = &own_light;
    }
    // An emissive body gives off its own light: it is drawn in its own colours, unshaded (no sun, darkness or point
    // lights; SceneLight_Unlit), and kept out of the light map's darkness at its brightness (MaskEmissiveFootprint and
    // the walls' masks), so it stays bright in a dark world and bloom spreads it. It still lights nothing: that is a
    // light component's job.
    const float emissive = entity->emissive;
    SceneLight unlit;
    if (emissive > 0.0f && light)
    {
        unlit = SceneLight_Unlit();
        light = &unlit;
    }
    Matrix3x3 body_mtx = space_to_pixel_mtx;
    if (item->z > 0.0f)
    {
        body_mtx = MatrixRaise_3x3(space_to_pixel_mtx, HeightColumnForDrawing(space_to_pixel_mtx, height_column), item->z);
    }
    float line_width = EntityLineWidthOnScreen(entity->line_width, entity, body_mtx);

    switch (item->kind)
    {
    case ENTITY_DRAW_UPRIGHT_SPRITE:
        // Under a flat camera this falls back to the flat draw.
        DrawUprightSpriteInWorld(item->texture_id, item->sprite_centre, item->sprite_size, body_mtx, item->tint,
                                 entity->rotation);
        break;
    case ENTITY_DRAW_FLAT_SPRITE:
        // The entity's own rotation (radians) spins the texture WITH the entity, in the same direction its vertices
        // rotate (both compose entity rotation then the camera matrix).
        DrawTextureInWorld(item->texture_id, item->sprite_centre, item->sprite_size, body_mtx, item->tint,
                           entity->rotation);
        break;
    case ENTITY_DRAW_BUILDING:
    {
        int vertices_count = (int)entity->surface.surface_vectors.count;
        if (vertices_count < 3)
        {
            break;
        }
        if (vertices_count > MAX_SHAPE_VERTICES)
        {
            vertices_count = MAX_SHAPE_VERTICES;
        }
        Vector2d world_vertices[MAX_SHAPE_VERTICES];
        Body2d_TransformVertices(entity, world_vertices, vertices_count);

        // Each wall resolves its own slot; a wall with none (or a slot with no texture) keeps the shaded fill colour.
        ExtrusionFace wall_storage[MAX_SHAPE_VERTICES];
        const ExtrusionFace *wall_faces[MAX_SHAPE_VERTICES];
        bool any_wall_face = false;
        for (int wall = 0; wall < vertices_count; wall++)
        {
            const MaterialSlot *slot = WorldRenderer_LookSlotForSurface(item->material, MATERIAL_SURFACE_WALL, wall);
            wall_faces[wall] = NULL;
            if (slot)
            {
                wall_storage[wall] = WorldRenderer_FaceFromSlot(slot);
                wall_faces[wall] = &wall_storage[wall];
                any_wall_face = true;
            }
        }
        // A matter entity with cell looks shows them on its walls too (each wall the look of the cells along it).
        if (MatterWallFaces(entity, vertices_count, wall_storage))
        {
            for (int wall = 0; wall < vertices_count; wall++)
            {
                wall_faces[wall] = &wall_storage[wall];
            }
            any_wall_face = true;
        }
        // The sides follow the extrusion's profile (box, taper, dome, sphere); the roof is the top ring, when it has
        // any size left (a pyramid, dome or sphere closes to a point and has none).
        ExtrusionRing rings[EXTRUSION_MAX_RINGS];
        int ring_count = Extrusion_BuildRings(item->extrusion, rings, EXTRUSION_MAX_RINGS);
        if (ring_count < 2)
        {
            break;
        }
        const ExtrusionLook look = {.fill = entity->fill_colour,
                                    .line = entity->line_colour,
                                    .line_width = line_width,
                                    .light = light,
                                    .wall_faces = any_wall_face ? wall_faces : NULL,
                                    .emissive = emissive};
        DrawExtrudedProfile(world_vertices, vertices_count, rings, ring_count, body_mtx, height_column, &look);
        const ExtrusionRing *top = &rings[ring_count - 1];
        if (top->scale > 0.0f)
        {
            Matrix3x3 roof_mtx = MatrixRaise_3x3(body_mtx, height_column, top->height);
            // A matter entity's full-size roof is its cells' top (its holes show), outlined; a tapered roof is smaller
            // than the cells, so it stays the footprint, as does any other entity's.
            if (top->scale >= 0.999f && DrawMatterLook2d(entity, roof_mtx))
            {
                DrawEntityOutline(entity, roof_mtx, line_width, light, item->z + top->height);
            }
            else
            {
                DrawEntityRoof(entity, WorldRenderer_LookSlotForSurface(item->material, MATERIAL_SURFACE_TOP, 0),
                               top->scale, roof_mtx, line_width, light, item->z + top->height);
            }
            MaskEmissiveFootprint(entity, top->scale, roof_mtx, emissive);
        }
        // In the geometry editor the selected solid also shows its whole mesh, over the roof so no edge is hidden.
        if (GeometryEditor_ShowsWireframe(entity))
        {
            DrawExtrudedProfileWireframe(world_vertices, vertices_count, rings, ring_count, body_mtx, height_column,
                                         GEOMETRY_EDITOR_WIREFRAME_COLOUR);
        }
        break;
    }
    case ENTITY_DRAW_TEXTURED_POLYGON:
        // A matter entity's top is its cells (its holes show), with its outline over them; any other its footprint.
        if (DrawMatterLook2d(entity, body_mtx))
        {
            DrawEntityOutline(entity, body_mtx, line_width, light, item->z);
        }
        else
        {
            DrawEntityTop(entity, WorldRenderer_LookSlotForSurface(item->material, MATERIAL_SURFACE_TOP, 0), body_mtx,
                          line_width, light, item->z);
        }
        MaskEmissiveFootprint(entity, 1.0f, body_mtx, emissive);
        break;
    case ENTITY_DRAW_POLYGON:
    default:
        if (DrawMatterLook2d(entity, body_mtx))
        {
            DrawEntityOutline(entity, body_mtx, line_width, light, item->z);
        }
        else
        {
            DrawEntityTop(entity, NULL, body_mtx, line_width, light, item->z);
        }
        MaskEmissiveFootprint(entity, 1.0f, body_mtx, emissive);
        break;
    }

}

// Draw the shadow an airborne body casts: its footprint on the ground, under the raised body.
static void DrawEntityShadow(const Body2d *body, Matrix3x3 space_to_pixel_mtx)
{
    DrawRotatedBodyVertices(body->surface.surface_vectors.items, body->surface.surface_vectors.count,
                              body->anchor_position, body->local_axis_x, body->local_axis_y,
                              space_to_pixel_mtx, entity_shadow_colour, entity_shadow_colour, 1.0f, NULL, 0.0f);
}

// Draw an entity's editor marks: the point-light reach of a light entity, and the debug gizmos (hull, AABB, axes). They
// stay on the ground, where physics tests the body, except a raised point light's height line.
static void DrawEntityGizmos(const Body2d *body, Matrix3x3 space_to_pixel_mtx, Vector3d height_column)
{
    // A point light shows how far it reaches on the ground: a circle in its own colour, sqrt(r^2 - h^2)
    // across for a light h up (none when it is too high to reach the ground), and, raised, a line up to the light.
    const LightComponent *entity_light = EntityRegistry_GetLight(body->id);
    if (entity_light)
    {
        const int segments = 48;
        ColourRgba reach_colour = {entity_light->colour.r, entity_light->colour.g, entity_light->colour.b, 160};
        float height = Lighting_PointLightHeight(entity_light, body);
        float ground = (height < entity_light->radius)
                           ? sqrtf((entity_light->radius * entity_light->radius) - (height * height))
                           : 0.0f;
        // A spot light shows only the part of that circle its cone reaches (the rim points within the cone's outer
        // angle), with a line in from the light at each end of it.
        ScenePointLight spot = {0};
        if (LightComponent_IsSpot(entity_light))
        {
            Lighting_SetSpotCone2d(&spot, entity_light, body);
        }
        const float rim_length = sqrtf((ground * ground) + (height * height));
        for (int i = 0; ground > 0.0f && i < segments; i++)
        {
            float a0 = ((2.0f * PI) * (float)i) / (float)segments;
            float a1 = ((2.0f * PI) * (float)(i + 1)) / (float)segments;
            Vector2d p0 = {body->anchor_position.x + (cosf(a0) * ground),
                           body->anchor_position.y + (sinf(a0) * ground)};
            Vector2d p1 = {body->anchor_position.x + (cosf(a1) * ground),
                           body->anchor_position.y + (sinf(a1) * ground)};
            if (spot.spot)
            {
                // Cosine of the angle between the cone's axis and the line from the light to a rim point.
                float cos0 = ((cosf(a0) * ground * spot.direction.x) + (sinf(a0) * ground * spot.direction.y) -
                              (height * spot.direction.z)) / rim_length;
                float cos1 = ((cosf(a1) * ground * spot.direction.x) + (sinf(a1) * ground * spot.direction.y) -
                              (height * spot.direction.z)) / rim_length;
                bool in0 = cos0 >= spot.cone_outer_cos;
                bool in1 = cos1 >= spot.cone_outer_cos;
                if (in0 != in1)
                {
                    DrawTransformedLineV(body->anchor_position, in0 ? p0 : p1, space_to_pixel_mtx, reach_colour);
                }
                if (!(in0 && in1))
                {
                    continue;
                }
            }
            DrawTransformedLineV(p0, p1, space_to_pixel_mtx, reach_colour);
        }
        // The height line: from the ground under the light up to it (nothing under a flat camera, which has no up).
        Matrix3x3 raised = MatrixRaise_3x3(space_to_pixel_mtx, HeightColumnForDrawing(space_to_pixel_mtx, height_column),
                                       height);
        if (height > 0.0f && MatrixW_3x3_Vector2d(raised, body->anchor_position) >= CAMERA_NEAR_DEPTH_RATIO &&
            MatrixW_3x3_Vector2d(space_to_pixel_mtx, body->anchor_position) >= CAMERA_NEAR_DEPTH_RATIO)
        {
            Vector2d top = TransformCoordinates(raised, body->anchor_position);
            Gfx2d_DrawLine(TransformCoordinates(space_to_pixel_mtx, body->anchor_position), top, 1.0f, reach_colour);
            Gfx2d_DrawCircle(top, 3.0f, reach_colour);
        }
    }


    Vector2d world_vertices[MAX_SHAPE_VERTICES];
    int vertices_count = (int)body->surface.surface_vectors.count;
    if (vertices_count > MAX_SHAPE_VERTICES)
    {
        vertices_count = MAX_SHAPE_VERTICES;
    }
    Body2d_TransformVertices(body, world_vertices, vertices_count);
    // (The collider outlines of the collider view are drawn after every body: see DrawBodies2d.)
    DrawBody2dAABB(body, space_to_pixel_mtx);
    DrawBody2dAxes(body, space_to_pixel_mtx);
}

// Draws every entity in two passes. The first walks the entities in order: it culls, draws any shadow, either draws
// the body at once (flat things on the ground) or queues it, then draws the gizmos. The second sorts the queue far to
// near and draws it, so standing sprites, buildings and airborne bodies overlap one another correctly and always sit
// above the ground. Sorting covers ONE call (one world); items in different worlds are not sorted together.
void DrawBodies2d(LArray *bodies, Matrix3x3 space_to_pixel_mtx, Vector3d height_column, const SceneLight *light)
{
    if (!LArray_IsValid(bodies))
    {
        return;
    }

    const bool projective = MatrixIsProjective(space_to_pixel_mtx);
    int queued_count = 0;

    // Resolve the visible region once per call (one matrix inversion), then skip every entity that lies wholly
    // outside it instead of transforming and submitting its geometry.
    LocalViewBounds view = ResolveLocalViewBounds(space_to_pixel_mtx);

    Body2d *body;
    LArray_ForEach(bodies, Body2d*, body)
    {
        // A hidden entity (VISIBLE cleared) draws nothing: no body, shadow or gizmos. It still simulates, and its
        // selection highlight is drawn elsewhere, so a selected hidden entity can still be located.
        if (!(body->status_flags & ENTITY_STATUS_FLAG_VISIBLE))
        {
            continue;
        }

        // A RECT sprite replaces the polygon, so the extrusion only matters for entities drawn as their polygon.
        SpriteComponent *sprite = EntityRegistry_GetSprite(body->id);
        const ExtrusionComponent *extrusion = SpriteComponent_HasTexture(sprite) ? NULL : EntityRegistry_GetExtrusion(body->id);
        const MaterialComponent *material = EntityRegistry_GetMaterial(body->id);

        // View culling, including how far the body reaches up off the ground: its height plus, under a tilted
        // camera, a building's walls.
        float top_height = body->z + ((projective && extrusion != NULL) ? extrusion->height : 0.0f);
        if (!Body2dIsPotentiallyVisible(body, sprite, &view, top_height, space_to_pixel_mtx, height_column))
        {
            continue;
        }

        if (body->z > 0.0f)
        {
            DrawEntityShadow(body, space_to_pixel_mtx); // Before the body, which may be drawn at once
        }

        EntityDrawItem item = ResolveEntityDrawItem(body, sprite, extrusion, material, space_to_pixel_mtx);
        if (EntityDrawItemIsDeferred(&item, projective) && queued_count < ENTITY_DEPTH_QUEUE_CAPACITY)
        {
            entity_depth_queue[queued_count++] = item;
        }
        else
        {
            DrawEntityBody(&item, space_to_pixel_mtx, height_column, light); // On the ground, or the queue is full
        }
        DrawEntityGizmos(body, space_to_pixel_mtx, height_column);
    }

    // Queued items last, furthest first, so nearer ones overlap farther ones.
    if (queued_count > 1)
    {
        qsort(entity_depth_queue, (size_t)queued_count, sizeof(EntityDrawItem), CompareEntityDrawDepth);
    }
    for (int i = 0; i < queued_count; i++)
    {
        DrawEntityBody(&entity_depth_queue[i], space_to_pixel_mtx, height_column, light);
    }

    // The cells gizmo: the matter cells of every SELECTED 2D matter entity, as the 3D view outlines a matter body's.
    if (IsGizmoEnabled(GIZMO_CELLS) && !PlayerSystem_HidesGizmos())
    {
        LArray_ForEach(bodies, Body2d *, body)
        {
            if (SelectionSet_Contains((TargetRef){.kind = TARGET_KIND_ENTITY, .as.entity = body->id}))
            {
                DrawMatterCells2d(body, space_to_pixel_mtx);
            }
        }
    }
    // The collider view (BOTH, COLLIDER): every visible entity's collider pieces, after every body so no look covers
    // them (not in play mode, which shows the scene as the game does).
    if (ColliderView_ShowsAll() && !PlayerSystem_HidesGizmos())
    {
        LArray_ForEach(bodies, Body2d *, body)
        {
            if (body->status_flags & ENTITY_STATUS_FLAG_VISIBLE)
            {
                DrawColliderPieceOutlines(body, space_to_pixel_mtx);
            }
        }
    }
}

void DrawCollisions(LArray *collisions, Matrix3x3 space_to_pixel_mtx)
{
    if (!LArray_IsValid(collisions))
    {
        return;
    }

    Matrix2x2 *collision_box;
    LArray_ForEach(collisions, Matrix2x2*, collision_box)
    {
        Vector2d collision_vertices[4] = {0};
        Vector2d dimensions = {collision_box->col2.x - collision_box->col1.x, collision_box->col2.y - collision_box->col1.y};
        Vector2d anchor_position = CalcGeometricCentre_FromBox(*collision_box);
        CalcBoxVertices(dimensions, anchor_position, collision_vertices);
        DrawBodyVertices(collision_vertices, 4, space_to_pixel_mtx, COLOUR_GAME_INK_RGBA, COLOUR_GAME_OLIVE_RGBA, 1.0f,
                           NULL, 0.0f);
    }
}
