/**********************************************************************************************
*
UNIVERSE RENDERER MODULE
*
**********************************************************************************************/
#include "raylib.h"
#include "common/common.h"
#include "math/cvectors2d.h"
#include "system/debug_overlay_system.h"
#include "system/draw_primitives.h"
#include "system/gfx2d.h"
#include "system/ui_palette.h"
#include "system/viewport_system.h"
#include "ui/cfont.h"
#include "world/universe_renderer.h"
#include "world/world_renderer3d.h"   // The 3D view (UniverseRenderer3d_DrawWorlds)
#include "world/world2d_internal.h"     // ResolveWorldToPixelMatrix, ResolveWorldHeightColumn
#include "world/lighting.h"           // Lighting_ResolveForWorld
#include "editor/geometry_editor.h"   // GeometryEditor_DrawHandles
#include "editor/transform_gizmo.h"  // TransformGizmo_Draw
#include "system/player_system.h"     // Play mode hides the editor's overlays
#include "system/post_process.h"      // PostFX_SelectWorldStyle (per-world render styles), PostFX_ActiveCelBands
#include "system/light_map.h"     // The point-light pass (UniverseRenderer_DrawLighting)
#include "entities/entity_registry.h" // EntityRegistry_GetLightEntities / GetLight / GetEntity / GetEntityWorldId
#include "entities/entity_flags.h"    // ENTITY_STATUS_FLAG_ALIVE

static int universe_grid_cells_x = 500;
static int universe_grid_cells_y = 500;
static float universe_grid_cell_size = 1.0f;

Vector2d UniverseRenderer_GetResolution(void)
{
    if (universe_grid_cell_size <= 0.0f)
    {
        universe_grid_cell_size = 1.0f;
    }

    return (Vector2d){
        (float)universe_grid_cells_x * universe_grid_cell_size,
        (float)universe_grid_cells_y * universe_grid_cell_size};
}

static void DrawUniverseCameraMarker(const Universe *universe, Matrix3x3 camera_to_pixel_mtx)
{
    Vector2d camera_world_pos = universe->camera.source_focus_coords;
    Vector2d pixel_origin = TransformCoordinates(camera_to_pixel_mtx, camera_world_pos);
    // Fixed on-screen size in pixels, independent of the camera zoom.
    const float marker_pixel_size = 5.0f;
    float half_size = marker_pixel_size * 0.5f;

    Vector2d position = {pixel_origin.x - half_size, pixel_origin.y - half_size};
    Vector2d size = {marker_pixel_size, marker_pixel_size};

    // Palette-owned colour (amber accent, already semi-transparent), so it follows palette switches.
    Gfx2d_DrawRect(position, size, UIPalette_GetWorldColours(NULL).camera_marker);
}

// Fill the world viewport rectangle with the world background (the root world's empty space: its own
// fill colour when set, else the palette's). Only the game viewport is filled: the band below it keeps the panel background cleared
// by DrawGameplayScreen, and UI panels draw over this afterwards.
static void DrawWorldBackground(const UIWorldColours *world_colours)
{
    Vector2d origin = game_viewport.pixel_origin;
    Vector2d size = {game_viewport.pixel_end.x - game_viewport.pixel_origin.x,
                     game_viewport.pixel_end.y - game_viewport.pixel_origin.y};
    Gfx2d_DrawRect(origin, size, world_colours->background);
}

// Draw the universe grid lines, axes and optional cell labels, all in palette world colours.
static void DrawUniverseGrid(const Universe *universe, CameraViewBox camera_view, Matrix3x3 camera_to_pixel_mtx,
                             const UIWorldColours *colours)
{
    const UIWorldColours world_colours = *colours;
    float grid_cell_size = universe_grid_cell_size;

    float uni_half_w = universe->resolution.x * 0.5f;
    float uni_half_h = universe->resolution.y * 0.5f;
    float lens_min_x = camera_view.origin.x;
    float lens_max_x = camera_view.origin.x + camera_view.dimensions.x;
    float lens_min_y = camera_view.origin.y;
    float lens_max_y = camera_view.origin.y + camera_view.dimensions.y;

    float world_min_x = fmaxf(lens_min_x, -uni_half_w);
    float world_max_x = fminf(lens_max_x, uni_half_w);
    float world_min_y = fmaxf(lens_min_y, -uni_half_h);
    float world_max_y = fminf(lens_max_y, uni_half_h);
    float start_x = floorf(world_min_x / grid_cell_size) * grid_cell_size;
    float start_y = floorf(world_min_y / grid_cell_size) * grid_cell_size;

    for (float x = start_x; x <= world_max_x; x += grid_cell_size)
    {
        Vector2d line_start = {x, -uni_half_h};
        Vector2d line_end = {x, uni_half_h};
        // Clip to the game viewport pixel rect so grid lines do not bleed into panels.
        DrawTransformedLineClippedV(line_start, line_end, camera_to_pixel_mtx,
                                    world_colours.grid_line,
                                    game_viewport.pixel_origin, game_viewport.pixel_end);
    }

    for (float y = start_y; y <= world_max_y; y += grid_cell_size)
    {
        Vector2d line_start = {-uni_half_w, y};
        Vector2d line_end = {uni_half_w, y};
        // Clip to the game viewport pixel rect so grid lines do not bleed into panels.
        DrawTransformedLineClippedV(line_start, line_end, camera_to_pixel_mtx,
                                    world_colours.grid_line,
                                    game_viewport.pixel_origin, game_viewport.pixel_end);
    }

    DrawTransformedLineEx((Vector2d){world_min_x, 0.0f}, (Vector2d){world_max_x, 0.0f},
                          camera_to_pixel_mtx, 2.5f, world_colours.axis_x);
    DrawTransformedLineEx((Vector2d){0.0f, world_min_y}, (Vector2d){0.0f, world_max_y},
                          camera_to_pixel_mtx, 2.5f, world_colours.axis_y);

    if (!IsDebugEnabled(DEBUG_UNIVERSE_GRID_LABELS))
    {
        return;
    }

    Vector2d p00 = TransformCoordinates(camera_to_pixel_mtx, ZERO_VECTOR_2D);
    Vector2d p10 = TransformCoordinates(camera_to_pixel_mtx, (Vector2d){grid_cell_size, 0.0f});
    float cell_px_w = (float)VectorMagnitude_2d((Vector2d){p10.x - p00.x, p10.y - p00.y});
    if (cell_px_w < 40.0f)
    {
        return;
    }

    // Debug label ink: the default cell fill colour (light on the dark world background).
    ColourRgba text_colour = {
        world_colours.cell_fill.r,
        world_colours.cell_fill.g,
        world_colours.cell_fill.b,
        220};
    for (float y = start_y; y < world_max_y; y += grid_cell_size)
    {
        for (float x = start_x; x < world_max_x; x += grid_cell_size)
        {
            Vector2d cell_origin = {x, y};
            Vector2d cell_pixel = TransformCoordinates(camera_to_pixel_mtx, cell_origin);
            int ix = (int)floorf((x + uni_half_w) / grid_cell_size);
            int iy = (int)floorf((y + uni_half_h) / grid_cell_size);

            if (ix < 0) ix = 0;
            if (ix >= universe_grid_cells_x) ix = universe_grid_cells_x - 1;
            if (iy < 0) iy = 0;
            if (iy >= universe_grid_cells_y) iy = universe_grid_cells_y - 1;

            int cell_index = (iy * universe_grid_cells_x) + ix;
            const char *display_text = TextFormat("%d\n(%.0f,%.0f)", cell_index, cell_origin.x, cell_origin.y);
            Gfx2d_DrawText(display_text, (Vector2d){cell_pixel.x + 2, cell_pixel.y + 2}, 18, 1, text_colour);
        }
    }
}

// Draw every world in two passes: first the ground of each visible nested world, then the root world's entities and
// each nested world's entities. Worlds are flat on the ground and entities stand on it, so drawing all ground first
// means a nested world never covers a solid in front of it. (Entities of different worlds are still not depth-sorted
// against each other: each world's entities are sorted on their own.)
static void DrawUniverseWorlds(Universe *u)
{
    // Depth-first order draws each parent before the worlds it hosts, so a child is never hidden behind its parent
    // regardless of array order. Without hosted worlds this is exactly array order. A hidden world (VISIBLE cleared)
    // and its nested worlds are left out.
    EntityId draw_order[UNIVERSE_MAX_WORLDS];
    int draw_count = Universe_GetDrawOrder(u, draw_order, UNIVERSE_MAX_WORLDS);
    World *worlds[UNIVERSE_MAX_WORLDS];
    int world_count = 0;
    for (int i = 0; i < draw_count; i++)
    {
        World *w = Universe_GetWorldById(u, draw_order[i]);
        if (w && Universe_IsWorldVisible(u, w))
        {
            worlds[world_count++] = w;
        }
    }

    // Pass 1: the ground. A world with its own render style is drawn in its own layer (own pixel size and colour levels).
    for (int i = 0; i < world_count; i++)
    {
        PostFX_SelectWorldStyle(Universe_ResolveWorldStyle(u, worlds[i]));
        DrawWorldGround(worlds[i], &u->camera);
    }

    // Pass 2: the entities, the root world's (in the global style; its local space is universe space) first.
    PostFX_SelectWorldStyle(WORLD_STYLE_INHERIT);
    Matrix3x3 universe_to_pixel_mtx = ResolveWorldToPixelMatrix(&u->root_world.base, &u->camera);
    SceneLight root_light = Lighting_ResolveForWorld(u, &u->root_world.base);
    root_light.shade_bands = PostFX_ActiveCelBands(); // Cel shading effect (0 = smooth)
    DrawBodies2d(&u->root_world.bodies, universe_to_pixel_mtx, ResolveWorldHeightColumn(&u->root_world.base, &u->camera), &root_light);
    DrawCollisionMarkers2d(&u->root_world.base, universe_to_pixel_mtx);
    GeometryEditor_DrawHandles(&u->root_world.base, &u->camera);
    for (int i = 0; i < world_count; i++)
    {
        PostFX_SelectWorldStyle(Universe_ResolveWorldStyle(u, worlds[i]));
        DrawWorldEntities(worlds[i], &u->camera);
    }
    // Back to the global style, so what is drawn next (the camera marker and debug overlays) uses it.
    PostFX_SelectWorldStyle(WORLD_STYLE_INHERIT);
}

// ---- Point lights ----------------------------------------------------------------------------

#define LIGHTING_MAX_LIGHTS 64    // Light entities considered per frame (more are ignored)
#define LIGHT_DISC_SEGMENTS 32    // Edges of a light's disc
#define LIGHT_DISC_MAX_RINGS 4    // Most inner rings a disc has (rings between its centre and its rim)

// Radius fractions of a disc's inner rings, each at its own LightGroundReach level. A straight-line falloff (0) needs
// one ring to be drawn exactly (the lines between centre, ring and rim are straight); a soft curve needs more to follow
// its rounded core and its gentle edge.
static const float s_disc_rings_linear[1] = {0.45f};
static const float s_disc_rings_soft[LIGHT_DISC_MAX_RINGS] = {0.25f, 0.5f, 0.7f, 0.87f};

// One colour channel scaled by a brightness, saturating at 255.
static unsigned char LightChannel(unsigned char channel, float scale)
{
    float value = ((float)channel * scale) + 0.5f; // Rounded to nearest
    return (unsigned char)(value > 255.0f ? 255.0f : (value < 0.0f ? 0.0f : value));
}

// How much of a light at `height` reaches the ground `distance` from under it: 1 at the light, falling with the 3D
// distance to 0 at its radius by the light's falloff (Lighting_FalloffReach, the lit-solid shader's rule for walls), so
// a raised light's pool is smaller and dimmer.
static float LightGroundReach(float distance, float height, float radius, float falloff)
{
    return Lighting_FalloffReach(sqrtf((distance * distance) + (height * height)), radius, falloff);
}

// Add one point light to the light map: a disc on the ground of its world around `centre` (world-local, under the
// light), drawn through `world_to_pixel`, reaching as far as the light does from `height` (sqrt(r^2 - h^2)). The
// brightness is the light's colour times its intensity times LightGroundReach at the centre and at a few inner rings,
// and nothing at the rim, with the colours blended between them, so the falloff is soft without a texture. A straight-
// line falloff needs one ring; a soft curve takes four to follow its rounded core and gentle edge. A light whose disc
// reaches behind the camera, or that is too high to reach the ground, is skipped.
static void DrawPointLight(Matrix3x3 world_to_pixel, Vector2d centre, float height, const LightComponent *light)
{
    float ground = (height < light->radius) ? sqrtf((light->radius * light->radius) - (height * height)) : 0.0f;
    if (ground <= 0.0f)
    {
        return;
    }
    const bool soft = light->falloff > 0.0f;
    const float *fractions = soft ? s_disc_rings_soft : s_disc_rings_linear;
    const int inner_count = soft ? LIGHT_DISC_MAX_RINGS : 1;
    // Ring 0 .. inner_count - 1 are the inner rings, ring `inner_count` the rim (at the full ground radius).
    Vector2d rings[LIGHT_DISC_MAX_RINGS + 1][LIGHT_DISC_SEGMENTS];
    for (int i = 0; i < LIGHT_DISC_SEGMENTS; i++)
    {
        float angle = ((2.0f * PI) * (float)i) / (float)LIGHT_DISC_SEGMENTS;
        Vector2d direction = {cosf(angle), sinf(angle)};
        Vector2d rim_point = {centre.x + (direction.x * ground), centre.y + (direction.y * ground)};
        if (MatrixW_3x3_Vector2d(world_to_pixel, rim_point) < CAMERA_NEAR_DEPTH_RATIO)
        {
            return; // Part of the disc is behind the camera
        }
        for (int r = 0; r < inner_count; r++)
        {
            Vector2d ring_point = {centre.x + (direction.x * ground * fractions[r]),
                                   centre.y + (direction.y * ground * fractions[r])};
            rings[r][i] = TransformCoordinates(world_to_pixel, ring_point);
        }
        rings[inner_count][i] = TransformCoordinates(world_to_pixel, rim_point);
    }
    Vector2d middle = TransformCoordinates(world_to_pixel, centre);

    // Stored at the light map's half scale (LIGHT_MAP_SCALE), so intensity 1 of white adds normal brightness once more.
    float full_scale = light->intensity * LIGHT_MAP_SCALE * LightGroundReach(0.0f, height, light->radius, light->falloff);
    ColourRgba full = {LightChannel(light->colour.r, full_scale), LightChannel(light->colour.g, full_scale),
                       LightChannel(light->colour.b, full_scale), 255};
    ColourRgba levels[LIGHT_DISC_MAX_RINGS + 1]; // The colour at each ring, the rim last (it adds nothing)
    for (int r = 0; r < inner_count; r++)
    {
        float scale = light->intensity * LIGHT_MAP_SCALE *
                      LightGroundReach(ground * fractions[r], height, light->radius, light->falloff);
        levels[r] = (ColourRgba){LightChannel(light->colour.r, scale), LightChannel(light->colour.g, scale),
                                 LightChannel(light->colour.b, scale), 255};
    }
    levels[inner_count] = (ColourRgba){0, 0, 0, 255}; // Adds nothing
    for (int i = 0; i < LIGHT_DISC_SEGMENTS; i++)
    {
        int next = (i + 1) % LIGHT_DISC_SEGMENTS;
        Gfx2d_DrawTriangleColours(middle, rings[0][i], rings[0][next], full, levels[0], levels[0]); // Centre fan
        for (int r = 0; r < inner_count; r++)
        {
            // The band between ring r and the next ring (or the rim), in two triangles.
            Gfx2d_DrawTriangleColours(rings[r][i], rings[r + 1][i], rings[r + 1][next], levels[r], levels[r + 1],
                                    levels[r + 1]);
            Gfx2d_DrawTriangleColours(rings[r][i], rings[r + 1][next], rings[r][next], levels[r], levels[r + 1],
                                    levels[r]);
        }
    }
}

#define SPOT_DISC_SEGMENTS 64 // Edges around a spot light's disc
#define SPOT_DISC_RINGS 16    // Evenly spaced rings from its centre to its rim

// Add one spot light to the light map. It covers the same disc on the ground as a point light (DrawPointLight), but the
// brightness is set per vertex on a polar grid (SPOT_DISC_SEGMENTS by SPOT_DISC_RINGS): LightGroundReach times
// LightCone_Factor of the angle between the light's direction and the line from the light to that vertex, the same
// rule the lit-solid shader applies to walls. The cone edge is only as sharp as the grid, so it reads slightly soft.
// Skipped like a point light when its disc reaches behind the camera or the light is too high to reach the ground.
static void DrawSpotLight(Matrix3x3 world_to_pixel, const ScenePointLight *spot, const LightComponent *light)
{
    const float height = spot->height;
    float ground = (height < light->radius) ? sqrtf((light->radius * light->radius) - (height * height)) : 0.0f;
    if (ground <= 0.0f)
    {
        return;
    }
    Vector2d pixels[SPOT_DISC_RINGS + 1][SPOT_DISC_SEGMENTS];
    ColourRgba colours[SPOT_DISC_RINGS + 1][SPOT_DISC_SEGMENTS];
    for (int r = 0; r <= SPOT_DISC_RINGS; r++)
    {
        const float distance = ground * ((float)r / (float)SPOT_DISC_RINGS);
        const float reach = LightGroundReach(distance, height, light->radius, light->falloff);
        for (int i = 0; i < SPOT_DISC_SEGMENTS; i++)
        {
            float angle = ((2.0f * PI) * (float)i) / (float)SPOT_DISC_SEGMENTS;
            Vector2d offset = {cosf(angle) * distance, sinf(angle) * distance};
            Vector2d point = {spot->position.x + offset.x, spot->position.y + offset.y};
            if (r == SPOT_DISC_RINGS && MatrixW_3x3_Vector2d(world_to_pixel, point) < CAMERA_NEAR_DEPTH_RATIO)
            {
                return; // Part of the disc is behind the camera
            }
            pixels[r][i] = TransformCoordinates(world_to_pixel, point);
            // The ground point sits `height` below the light; cosine of its angle from the cone's axis.
            const float length = sqrtf((distance * distance) + (height * height));
            float cos_angle = 1.0f;
            if (length > 0.0f)
            {
                cos_angle = ((offset.x * spot->direction.x) + (offset.y * spot->direction.y) -
                             (height * spot->direction.z)) / length;
            }
            float scale = light->intensity * LIGHT_MAP_SCALE * reach *
                          LightCone_Factor(spot->cone_outer_cos, spot->cone_inner_cos, cos_angle);
            colours[r][i] = (ColourRgba){LightChannel(light->colour.r, scale), LightChannel(light->colour.g, scale),
                                         LightChannel(light->colour.b, scale), 255};
        }
    }
    for (int r = 0; r < SPOT_DISC_RINGS; r++)
    {
        for (int i = 0; i < SPOT_DISC_SEGMENTS; i++)
        {
            int next = (i + 1) % SPOT_DISC_SEGMENTS;
            Gfx2d_DrawTriangleColours(pixels[r][i], pixels[r + 1][i], pixels[r + 1][next], colours[r][i],
                                      colours[r + 1][i], colours[r + 1][next]);
            Gfx2d_DrawTriangleColours(pixels[r][i], pixels[r + 1][next], pixels[r][next], colours[r][i],
                                      colours[r + 1][next], colours[r][next]);
        }
    }
}

// ---- Shadows of point lights -------------------------------------------------------------------
// The shadow regions come from Lighting_ForEachShadowRegion (the rule shared with the 3D view); here each is painted
// black in the light's scratch image, where overlaps do no harm.

// Project one world-local shadow region through the world-to-pixel matrix (`context`) and fill it as a fan (it is
// convex), stopping at the first point behind the camera (the shadow then leaks a little rather than smearing across
// the view).
static void FillShadowRegion(const Vector2d *region, int count, void *context)
{
    const Matrix3x3 world_to_pixel = *(const Matrix3x3 *)context;
    const ColourRgba black = {0, 0, 0, 255};
    Vector2d pixels[LIGHT_SHADOW_MAX_POINTS];
    int shown = 0;
    while (shown < count && MatrixW_3x3_Vector2d(world_to_pixel, region[shown]) >= CAMERA_NEAR_DEPTH_RATIO)
    {
        pixels[shown] = TransformCoordinates(world_to_pixel, region[shown]);
        shown++;
    }
    for (int k = 1; k + 1 < shown; k++)
    {
        Gfx2d_DrawTriangleColours(pixels[0], pixels[k], pixels[k + 1], black, black, black);
    }
}
// The ambience of a drawn world, or NULL when it has none (or is not drawn).
static const AmbienceComponent *DrawnWorldAmbience(Universe *u, World *world)
{
    if (!world || (world != &u->root_world.base && !Universe_IsWorldVisible(u, world)))
    {
        return NULL;
    }
    return EntityRegistry_GetAmbience(world->grid_space.object.id);
}

// Lay a world's ambient light over its grid area in the light map (it replaces what is below: the light map is not yet
// in its additive phase). The area is the world's grid extent, drawn through its own matrix, so it follows the world's
// placement, rotation, shear and the tilted camera.
static void DrawWorldAmbience(Universe *u, World *world, const AmbienceComponent *ambience)
{
    Matrix3x3 world_to_pixel = ResolveWorldToPixelMatrix(world, &u->camera);
    Vector2d low = world->grid_space.space.frame.local_min;
    Vector2d high = world->grid_space.space.frame.local_max;
    DrawTransformedQuadFill(low, (Vector2d){high.x, low.y}, high, (Vector2d){low.x, high.y}, world_to_pixel,
                            LightMap_Encode(AmbienceComponent_AmbientLight(ambience)));
}

// What the light map pass needs to know about this frame: the draw order, whether a drawn world is dark, and the point
// lights to draw (live POINT lights with some intensity in a drawn world, at the front of `light_ids`; a light carried
// by a world itself is that world's global light, a SUN, so it is not drawn here). Returns whether the pass runs: in the
// 2D view (the 3D view lights every surface per pixel in its shader, ambience included), while any drawn world is dark
// or any point light is drawn (lights brighten even a fully lit world, the map reaching 2x); otherwise the map would be
// "unchanged" everywhere and is skipped.
static bool ScanLighting(Universe *u, EntityId draw_order[UNIVERSE_MAX_WORLDS], int *out_draw_count,
                         EntityId light_ids[LIGHTING_MAX_LIGHTS], int *out_drawn_lights,
                         const AmbienceComponent **out_root_ambience)
{
    *out_draw_count = 0;
    *out_drawn_lights = 0;
    *out_root_ambience = NULL;
    if (!u || u->camera.view_3d)
    {
        return false;
    }
    const int draw_count = Universe_GetDrawOrder(u, draw_order, UNIVERSE_MAX_WORLDS);
    *out_draw_count = draw_count;

    const AmbienceComponent *root_ambience = DrawnWorldAmbience(u, &u->root_world.base);
    *out_root_ambience = root_ambience;
    bool any_dark = root_ambience && root_ambience->darkness > 0.0f;
    for (int i = 0; !any_dark && i < draw_count; i++)
    {
        const AmbienceComponent *ambience = DrawnWorldAmbience(u, Universe_GetWorldById(u, draw_order[i]));
        any_dark = ambience && ambience->darkness > 0.0f;
    }

    int light_count = EntityRegistry_GetLightEntities(light_ids, LIGHTING_MAX_LIGHTS);
    light_count = light_count > LIGHTING_MAX_LIGHTS ? LIGHTING_MAX_LIGHTS : light_count;
    int drawn_lights = 0;
    for (int i = 0; i < light_count; i++)
    {
        if (!Lighting_IsLivePointLight(light_ids[i], NULL, NULL))
        {
            continue;
        }
        World *world = Universe_GetWorldById(u, EntityRegistry_GetEntityWorldId(light_ids[i]));
        if (!world || (world != &u->root_world.base && !Universe_IsWorldVisible(u, world)))
        {
            continue;
        }
        light_ids[drawn_lights++] = light_ids[i];
    }
    *out_drawn_lights = drawn_lights;
    return any_dark || drawn_lights > 0;
}

bool UniverseRenderer_LightingActive(Universe *u)
{
    EntityId draw_order[UNIVERSE_MAX_WORLDS];
    EntityId light_ids[LIGHTING_MAX_LIGHTS];
    int draw_count = 0;
    int drawn_lights = 0;
    const AmbienceComponent *root_ambience = NULL;
    return ScanLighting(u, draw_order, &draw_count, light_ids, &drawn_lights, &root_ambience);
}

void UniverseRenderer_DrawLighting(Universe *u)
{
    EntityId draw_order[UNIVERSE_MAX_WORLDS];
    EntityId light_ids[LIGHTING_MAX_LIGHTS];
    int draw_count = 0;
    int drawn_lights = 0;
    const AmbienceComponent *root_ambience = NULL;
    if (!ScanLighting(u, draw_order, &draw_count, light_ids, &drawn_lights, &root_ambience))
    {
        return;
    }

    Vector2d origin = game_viewport.pixel_origin;
    Vector2d size = {game_viewport.pixel_end.x - game_viewport.pixel_origin.x,
                     game_viewport.pixel_end.y - game_viewport.pixel_origin.y};
    ColourRgba base = root_ambience ? AmbienceComponent_AmbientLight(root_ambience) : (ColourRgba){255, 255, 255, 255};
    if (!LightMap_Begin(origin, size, LightMap_Encode(base)))
    {
        return;
    }

    // Each nested world's own ambience over its area, in draw order (parents before children).
    for (int i = 0; i < draw_count; i++)
    {
        World *world = Universe_GetWorldById(u, draw_order[i]);
        const AmbienceComponent *ambience = DrawnWorldAmbience(u, world);
        if (ambience)
        {
            DrawWorldAmbience(u, world, ambience);
        }
    }

    // Every drawn point light, each through its own world's matrix, added on top. A light with solids in reach is drawn
    // with its shadows on its own first (LightMap_BeginShadowedLight); the others go straight into the map.
    LightMap_BeginLights();
    for (int i = 0; i < drawn_lights; i++)
    {
        World *world = Universe_GetWorldById(u, EntityRegistry_GetEntityWorldId(light_ids[i]));
        Matrix3x3 world_to_pixel = ResolveWorldToPixelMatrix(world, &u->camera);
        Vector2d centre = EntityRegistry_GetEntity(light_ids[i])->anchor_position;
        const LightComponent *light = EntityRegistry_GetLight(light_ids[i]);
        float height = Lighting_PointLightHeight(light, EntityRegistry_GetEntity(light_ids[i]));
        bool shadowed = Lighting_LightCastsShadows(world, centre, height, light->radius);
        if (shadowed)
        {
            LightMap_BeginShadowedLight();
        }
        if (LightComponent_IsSpot(light))
        {
            // A spot light's cone direction comes from its entity, through the same rule as the wall shading.
            ScenePointLight spot = {.position = centre, .height = height};
            Lighting_SetSpotCone2d(&spot, light, EntityRegistry_GetEntity(light_ids[i]));
            DrawSpotLight(world_to_pixel, &spot, light);
        }
        else
        {
            DrawPointLight(world_to_pixel, centre, height, light);
        }
        if (shadowed)
        {
            Lighting_ForEachShadowRegion(world, centre, height, light->radius, FillShadowRegion, &world_to_pixel);
            LightMap_EndShadowedLight();
        }
    }

    LightMap_End();
    // The post-process multiplies the map into the scene itself when it can (before its levels and dither, so lit
    // colours are reduced like the rest); otherwise it is laid over the finished viewport here.
    if (!PostFX_AppliesLightMap())
    {
        LightMap_Apply();
    }
}
void UniverseRenderer_Draw(Universe *universe, CameraViewBox camera_view, Matrix3x3 camera_to_pixel_mtx)
{
    if (!universe)
    {
        return;
    }

    // Resolve the world colours once per frame; background first so everything else draws over it. The root world's
    // LOOK colours, when set (alpha above 0), replace the palette's background and universe grid line, so a scene can
    // carry its own; unset (the default, and every older scene) they follow the UI palette.
    LightMap_ClearMasks(); // The walls drawn below add this frame's masks (UniverseRenderer_DrawLighting uses them)
    UIWorldColours world_colours = UIPalette_GetWorldColours(NULL);
    const GridSpace2d *root_grid = &universe->root_world.base.grid_space;
    if (root_grid->colour_fill.a > 0)
    {
        world_colours.background = root_grid->colour_fill;
        world_colours.background.a = 255; // The background is always opaque (nothing is behind it to show through)
    }
    if (root_grid->colour_line.a > 0)
    {
        world_colours.grid_line = root_grid->colour_line;
    }
    DrawWorldBackground(&world_colours);
    if (universe->camera.view_3d)
    {
        // The 3D view: the same worlds as real 3D geometry with depth (world_renderer3d.c), instead of the grid and
        // the projected shapes below.
        UniverseRenderer3d_DrawWorlds(universe, camera_view, &world_colours, universe_grid_cell_size);
        UniverseRenderer3d_DrawGridLabels(universe, camera_view, &world_colours, universe_grid_cell_size);
        UniverseRenderer3d_DrawNames(universe); // Labelled bodies' names (the Names toggle)
        if (PlayerSystem_IsActive())
        {
            return; // Play mode shows the scene as the game does: none of the editor's handles and markers
        }
        GeometryEditor_DrawBodyHandles(); // The selected body's footprint handles, over everything 3D
        TransformGizmo_Draw();            // The transform tool's handles on the selection
        DrawUniverseCameraMarker(universe, camera_to_pixel_mtx);
        DrawUniverseDebugOverlays();
        return;
    }
    DrawUniverseGrid(universe, camera_view, camera_to_pixel_mtx, &world_colours);
    DrawUniverseWorlds(universe);
    UniverseRenderer3d_DrawBodies(universe); // 3D worlds' blocks and bodies, over their ground
    UniverseRenderer3d_DrawNames(universe);  // Labelled bodies' names (the Names toggle), over the bodies
    GeometryEditor_DrawBodyHandles();        // The selected body's footprint handles, over the bodies
    TransformGizmo_Draw();                   // The transform tool's handles on the selection
    DrawUniverseCameraMarker(universe, camera_to_pixel_mtx);
    DrawUniverseDebugOverlays();
}
