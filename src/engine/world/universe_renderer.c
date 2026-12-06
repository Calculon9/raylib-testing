/**********************************************************************************************
*
UNIVERSE RENDERER MODULE
*
**********************************************************************************************/
#include "raylib.h"
#include "common/common.h"
#include "math/cvectors.h"
#include "system/debug_overlay_system.h"
#include "system/draw_primitives.h"
#include "system/gfx2d.h"
#include "system/ui_palette.h"
#include "system/viewport_system.h"
#include "ui/cfont.h"
#include "world/universe_renderer.h"
#include "world/world_renderer3d.h"   // The 3D view (UniverseRenderer3d_DrawWorlds)
#include "world/world_internal.h"     // ResolveWorldToPixelMatrix, ResolveWorldHeightColumn
#include "world/lighting.h"           // Lighting_ResolveForWorld
#include "editor/geometry_editor.h"   // GeometryEditor_DrawHandles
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
    Gfx_DrawRect(position, size, UIPalette_GetWorldColours(NULL).camera_marker);
}

// Fill the world viewport rectangle with the world background (the root world's empty space: its own
// fill colour when set, else the palette's). Only the game viewport is filled: the band below it keeps the panel background cleared
// by DrawGameplayScreen, and UI panels draw over this afterwards.
static void DrawWorldBackground(const UIWorldColours *world_colours)
{
    Vector2d origin = game_viewport.pixel_origin;
    Vector2d size = {game_viewport.pixel_end.x - game_viewport.pixel_origin.x,
                     game_viewport.pixel_end.y - game_viewport.pixel_origin.y};
    Gfx_DrawRect(origin, size, world_colours->background);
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
            Gfx_DrawText(display_text, (Vector2d){cell_pixel.x + 2, cell_pixel.y + 2}, 18, 1, text_colour);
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
    World2d *worlds[UNIVERSE_MAX_WORLDS];
    int world_count = 0;
    for (int i = 0; i < draw_count; i++)
    {
        World2d *w = Universe_GetWorldById(u, draw_order[i]);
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
    Matrix3x3 universe_to_pixel_mtx = ResolveWorldToPixelMatrix(&u->root_world, &u->camera);
    SceneLight root_light = Lighting_ResolveForWorld(u, &u->root_world);
    root_light.shade_bands = PostFX_ActiveCelBands(); // Cel shading effect (0 = smooth)
    DrawNewtonoids(&u->root_world.objects, universe_to_pixel_mtx, ResolveWorldHeightColumn(&u->root_world, &u->camera), &root_light);
    GeometryEditor_DrawHandles(&u->root_world, &u->camera);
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
#define LIGHT_DISC_INNER 0.45f    // Radius fraction of the inner ring (its level: LightGroundReach there)

// One colour channel scaled by a brightness, saturating at 255.
static unsigned char LightChannel(unsigned char channel, float scale)
{
    float value = ((float)channel * scale) + 0.5f; // Rounded to nearest
    return (unsigned char)(value > 255.0f ? 255.0f : (value < 0.0f ? 0.0f : value));
}

// How much of a light at `height` reaches the ground `distance` from under it: 1 at the light, falling linearly with the
// 3D distance to 0 at its radius (the lit-solid shader's rule for walls), so a raised light's pool is smaller and dimmer.
static float LightGroundReach(float distance, float height, float radius)
{
    float reach = 1.0f - (sqrtf((distance * distance) + (height * height)) / radius);
    return reach > 0.0f ? reach : 0.0f;
}

// Add one point light to the light map: a disc on the ground of its world around `centre` (world-local, under the
// light), drawn through `world_to_pixel`, reaching as far as the light does from `height` (sqrt(r^2 - h^2)). The
// brightness is the light's colour times its intensity times LightGroundReach at the centre and at an inner ring, and
// nothing at the rim, so the falloff is soft without a texture. A light whose disc reaches behind the camera, or that is
// too high to reach the ground, is skipped.
static void DrawPointLight(Matrix3x3 world_to_pixel, Vector2d centre, float height, const LightComponent *light)
{
    float ground = (height < light->radius) ? sqrtf((light->radius * light->radius) - (height * height)) : 0.0f;
    if (ground <= 0.0f)
    {
        return;
    }
    Vector2d inner[LIGHT_DISC_SEGMENTS];
    Vector2d outer[LIGHT_DISC_SEGMENTS];
    for (int i = 0; i < LIGHT_DISC_SEGMENTS; i++)
    {
        float angle = ((2.0f * PI) * (float)i) / (float)LIGHT_DISC_SEGMENTS;
        Vector2d direction = {cosf(angle), sinf(angle)};
        Vector2d inner_point = {centre.x + (direction.x * ground * LIGHT_DISC_INNER),
                                centre.y + (direction.y * ground * LIGHT_DISC_INNER)};
        Vector2d outer_point = {centre.x + (direction.x * ground), centre.y + (direction.y * ground)};
        if (MatrixW_3x3_Vector2d(world_to_pixel, outer_point) < CAMERA_NEAR_DEPTH_RATIO)
        {
            return; // Part of the disc is behind the camera
        }
        inner[i] = TransformCoordinates(world_to_pixel, inner_point);
        outer[i] = TransformCoordinates(world_to_pixel, outer_point);
    }
    Vector2d middle = TransformCoordinates(world_to_pixel, centre);

    // Stored at the light map's half scale (LIGHT_MAP_SCALE), so intensity 1 of white adds normal brightness once more.
    float full_scale = light->intensity * LIGHT_MAP_SCALE * LightGroundReach(0.0f, height, light->radius);
    ColourRgba full = {LightChannel(light->colour.r, full_scale), LightChannel(light->colour.g, full_scale),
                       LightChannel(light->colour.b, full_scale), 255};
    float inner_scale = light->intensity * LIGHT_MAP_SCALE * LightGroundReach(ground * LIGHT_DISC_INNER, height, light->radius);
    ColourRgba ring = {LightChannel(light->colour.r, inner_scale), LightChannel(light->colour.g, inner_scale),
                       LightChannel(light->colour.b, inner_scale), 255};
    const ColourRgba none = {0, 0, 0, 255}; // Adds nothing
    for (int i = 0; i < LIGHT_DISC_SEGMENTS; i++)
    {
        int next = (i + 1) % LIGHT_DISC_SEGMENTS;
        Gfx_DrawTriangleColours(middle, inner[i], inner[next], full, ring, ring);              // Centre fan
        Gfx_DrawTriangleColours(inner[i], outer[i], outer[next], ring, none, none);           // Outer band, half 1
        Gfx_DrawTriangleColours(inner[i], outer[next], inner[next], ring, none, ring);        // Outer band, half 2
    }
}

// ---- Shadows of point lights -------------------------------------------------------------------
// A solid (an entity drawn with an extrusion) blocks a light on the ground. A point of the solid at height H throws its
// shadow along the line from the light (at height h) through it, landing h / (h - H) times as far from under the light
// (H < h). So a solid lower than the light casts a shadow that ends: the ground between where its base and its top
// land. A solid as tall as the light, or taller, shadows out to the edge of the light's reach. A solid whose base is
// above the light casts none on the ground, and nor does one round the light that rises above it.

#define LIGHT_SHADOW_ARC_STEP (PI / 8.0f) // Radians between the points of an unending shadow's far arc
#define LIGHT_SHADOW_MAX_POINTS 16        // A region: 2 points, then 2 more or at most 10 arc points (a sweep up to pi)

// A solid that may cast a shadow: its footprint (world-local) and the heights of its base and top.
typedef struct ShadowCaster
{
    Vector2d footprint[MAX_SHAPE_VERTICES];
    int count;
    float base;
    float top;
} ShadowCaster;

// Fill `out` with `entity` as a shadow caster for a light at `centre`, `height` up, with `radius`. False when it casts
// none: not visible, not drawn as a solid, out of reach, its base above the light, or round the light and rising
// above it.
static bool ShadowCasterOf(const Newtonoid2d *entity, Vector2d centre, float height, float radius, ShadowCaster *out)
{
    const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(entity->id);
    if (!(entity->status_flags & ENTITY_STATUS_FLAG_VISIBLE) || !extrusion ||
        SpriteComponent_HasTexture(EntityRegistry_GetSprite(entity->id)) || entity->z >= height)
    {
        return false;
    }
    // Cheap reach test first: the light against a circle round the footprint's bounding box.
    float reach = radius + (0.5f * (float)VectorMagnitude_2d(entity->bounds_size));
    Vector2d offset = {entity->anchor_position.x - centre.x, entity->anchor_position.y - centre.y};
    int count = (int)entity->surface.surface_vectors.count;
    if (count < 3 || (offset.x * offset.x) + (offset.y * offset.y) > reach * reach)
    {
        return false;
    }
    out->count = count > MAX_SHAPE_VERTICES ? MAX_SHAPE_VERTICES : count;
    out->base = entity->z;
    out->top = entity->z + extrusion->height;
    Newtonoid_TransformVertices(entity, out->footprint, out->count);
    return !(out->top >= height && IsPointInPolygon(centre, out->footprint, ZERO_VECTOR_2D, out->count));
}

// Where the shadow of `point`, `point_height` up, lands for a light at `centre`, `height` up (point_height < height).
static Vector2d ShadowLanding(Vector2d point, float point_height, Vector2d centre, float height)
{
    float scale = height / (height - point_height);
    return (Vector2d){centre.x + ((point.x - centre.x) * scale), centre.y + ((point.y - centre.y) * scale)};
}

// True when some solid in `world` casts a shadow from the light (so it needs the shadowed path).
static bool LightHasShadows(const World2d *world, Vector2d centre, float height, float radius)
{
    ShadowCaster caster;
    Newtonoid2d *entity;
    LArray_ForEach((LArray *)&world->objects, Newtonoid2d *, entity)
    {
        if (ShadowCasterOf(entity, centre, height, radius, &caster))
        {
            return true;
        }
    }
    return false;
}

// Project world-local points through `world_to_pixel` and fill them as a fan (a convex region), stopping at the first
// point behind the camera (the shadow then leaks a little rather than smearing across the view).
static void FillShadowRegion(Matrix3x3 world_to_pixel, const Vector2d *region, int count)
{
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
        Gfx_DrawTriangleColours(pixels[0], pixels[k], pixels[k + 1], black, black, black);
    }
}

// Paint the shadows of the solids in `world` black, for a light at `centre`, `height` up, with `radius`. A caster's
// shadow is everything its footprint sweeps as it is scaled from where its base lands to where its top lands: the
// landed base (filled as triangles, as it may be concave) plus, for each footprint edge, the band between its two
// landings (a trapezoid: the landed edges are parallel). When the top does not land within twice the radius (a solid
// as tall as the light, or nearly), each band runs instead from the landed base edge out to an arc at twice the radius
// (convex: inside the wedge from the light, beyond the edge, within the circle).
static void DrawLightShadows(const World2d *world, Matrix3x3 world_to_pixel, Vector2d centre, float height, float radius)
{
    const float far = 2.0f * radius;
    ShadowCaster caster;
    Newtonoid2d *entity;
    LArray_ForEach((LArray *)&world->objects, Newtonoid2d *, entity)
    {
        if (!ShadowCasterOf(entity, centre, height, radius, &caster))
        {
            continue;
        }
        const int count = caster.count;
        Vector2d base[MAX_SHAPE_VERTICES];
        Vector2d top[MAX_SHAPE_VERTICES];
        bool ends = caster.top < height; // The top lands somewhere ...
        for (int i = 0; i < count; i++)
        {
            base[i] = ShadowLanding(caster.footprint[i], caster.base, centre, height);
            if (ends)
            {
                top[i] = ShadowLanding(caster.footprint[i], caster.top, centre, height);
                float dx = top[i].x - centre.x;
                float dy = top[i].y - centre.y;
                ends = (dx * dx) + (dy * dy) <= far * far; // ... and within the drawn reach
            }
        }

        // The landed base.
        int triangles[3 * (MAX_SHAPE_VERTICES - 2)];
        int triangle_count = Polygon_Triangulate(base, count, triangles);
        for (int k = 0; k < triangle_count; k++)
        {
            Vector2d triangle[3] = {base[triangles[k * 3]], base[triangles[(k * 3) + 1]], base[triangles[(k * 3) + 2]]};
            FillShadowRegion(world_to_pixel, triangle, 3);
        }

        // Each edge's band.
        for (int i = 0; i < count; i++)
        {
            int next = (i + 1) % count;
            Vector2d region[LIGHT_SHADOW_MAX_POINTS];
            int points = 0;
            region[points++] = base[i];
            region[points++] = base[next];
            if (ends)
            {
                region[points++] = top[next];
                region[points++] = top[i];
            }
            else
            {
                // The far arc from the next corner's direction round to this one's, the short way.
                float angle_a = atan2f(base[i].y - centre.y, base[i].x - centre.x);
                float angle_b = atan2f(base[next].y - centre.y, base[next].x - centre.x);
                float sweep = remainderf(angle_a - angle_b, (2.0f * PI));
                int steps = 1 + (int)(fabsf(sweep) / LIGHT_SHADOW_ARC_STEP);
                for (int s = 0; s <= steps; s++)
                {
                    float angle = angle_b + (sweep * (float)s / (float)steps);
                    region[points++] = (Vector2d){centre.x + (far * cosf(angle)), centre.y + (far * sinf(angle))};
                }
            }
            FillShadowRegion(world_to_pixel, region, points);
        }
    }
}
// The ambience of a drawn world, or NULL when it has none (or is not drawn).
static const AmbienceComponent *DrawnWorldAmbience(Universe *u, World2d *world)
{
    if (!world || (world != &u->root_world && !Universe_IsWorldVisible(u, world)))
    {
        return NULL;
    }
    return EntityRegistry_GetAmbience(world->grid_space.object.id);
}

// Lay a world's ambient light over its grid area in the light map (it replaces what is below: the light map is not yet
// in its additive phase). The area is the world's grid extent, drawn through its own matrix, so it follows the world's
// placement, rotation, shear and the tilted camera.
static void DrawWorldAmbience(Universe *u, World2d *world, const AmbienceComponent *ambience)
{
    Matrix3x3 world_to_pixel = ResolveWorldToPixelMatrix(world, &u->camera);
    Vector2d low = world->grid_space.space.frame.local_min;
    Vector2d high = world->grid_space.space.frame.local_max;
    DrawTransformedQuadFill(low, (Vector2d){high.x, low.y}, high, (Vector2d){low.x, high.y}, world_to_pixel,
                            LightMap_Encode(AmbienceComponent_AmbientLight(ambience)));
}

void UniverseRenderer_DrawLighting(Universe *u)
{
    // The 3D view lights every surface per pixel in its shader (ambience included), so the 2D view's screen-space
    // light map is not laid over it.
    if (!u || u->camera.view_3d)
    {
        return;
    }
    EntityId draw_order[UNIVERSE_MAX_WORLDS];
    int draw_count = Universe_GetDrawOrder(u, draw_order, UNIVERSE_MAX_WORLDS);

    // Nothing to do unless some drawn world is dark (a fully lit scene skips the light map altogether).
    const AmbienceComponent *root_ambience = DrawnWorldAmbience(u, &u->root_world);
    bool any_dark = root_ambience && root_ambience->darkness > 0.0f;
    for (int i = 0; !any_dark && i < draw_count; i++)
    {
        const AmbienceComponent *ambience = DrawnWorldAmbience(u, Universe_GetWorldById(u, draw_order[i]));
        any_dark = ambience && ambience->darkness > 0.0f;
    }

    // The point lights to draw: live POINT lights with some intensity in a drawn world, kept in place at the front of
    // light_ids. A light carried by a world itself is that world's global light (a SUN), so it is not drawn here.
    EntityId light_ids[LIGHTING_MAX_LIGHTS];
    int light_count = EntityRegistry_GetLightEntities(light_ids, LIGHTING_MAX_LIGHTS);
    light_count = light_count > LIGHTING_MAX_LIGHTS ? LIGHTING_MAX_LIGHTS : light_count;
    int drawn_lights = 0;
    for (int i = 0; i < light_count; i++)
    {
        if (!Lighting_IsLivePointLight(light_ids[i], NULL, NULL))
        {
            continue;
        }
        World2d *world = Universe_GetWorldById(u, EntityRegistry_GetEntityWorldId(light_ids[i]));
        if (!world || (world != &u->root_world && !Universe_IsWorldVisible(u, world)))
        {
            continue;
        }
        light_ids[drawn_lights++] = light_ids[i];
    }

    // Lights brighten even a fully lit world (the map can reach 2x), so the pass runs while any world is dark or any
    // point light is drawn; otherwise the map would be "unchanged" everywhere and is skipped.
    if (!any_dark && drawn_lights == 0)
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
        World2d *world = Universe_GetWorldById(u, draw_order[i]);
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
        World2d *world = Universe_GetWorldById(u, EntityRegistry_GetEntityWorldId(light_ids[i]));
        Matrix3x3 world_to_pixel = ResolveWorldToPixelMatrix(world, &u->camera);
        Vector2d centre = EntityRegistry_GetEntity(light_ids[i])->anchor_position;
        const LightComponent *light = EntityRegistry_GetLight(light_ids[i]);
        float height = Lighting_PointLightHeight(light, EntityRegistry_GetEntity(light_ids[i]));
        bool shadowed = LightHasShadows(world, centre, height, light->radius);
        if (shadowed)
        {
            LightMap_BeginShadowedLight();
        }
        DrawPointLight(world_to_pixel, centre, height, light);
        if (shadowed)
        {
            DrawLightShadows(world, world_to_pixel, centre, height, light->radius);
            LightMap_EndShadowedLight();
        }
    }

    LightMap_End();
    LightMap_Apply();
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
    const GridSpace2d *root_grid = &universe->root_world.grid_space;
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
        DrawUniverseCameraMarker(universe, camera_to_pixel_mtx);
        DrawUniverseDebugOverlays();
        return;
    }
    DrawUniverseGrid(universe, camera_view, camera_to_pixel_mtx, &world_colours);
    DrawUniverseWorlds(universe);
    DrawUniverseCameraMarker(universe, camera_to_pixel_mtx);
    DrawUniverseDebugOverlays();
}
