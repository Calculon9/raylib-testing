/**********************************************************************************************
*
WORLD RENDERER 3D MODULE (implementation)
*
The 3D view of the same 2D / 2.5D simulation (see world_renderer3d.h). Geometry is built here in world-local
coordinates with z up and handed to gfx3d.h; the GPU projects and depth-tests it, so no sorting or projection is done
here. The data read is exactly what the 2D renderer reads: footprints (Body2d_TransformVertices), heights (z and
the EXTRUSION's rings), fill colours, emissive, cells and their tile colours.
*
**********************************************************************************************/
#include "world/world_renderer3d.h"

#include <math.h>
#include "camera/camera.h"
#include "combat/launcher.h"          // The 3D launchers' aim arrows
#include "entities/entity_registry.h" // EntityRegistry_GetExtrusion / GetLight
#include "entities/entity_flags.h"    // ENTITY_STATUS_FLAG_VISIBLE
#include "entities/extrusion.h"
#include "entities/fluid_catalogue.h" // A spill's colour
#include "world/fluid_spill.h"        // The spilt liquid drawn
#include "entities/sprite.h"          // SpriteComponent (a sprite replaces the body)
#include "math/affine_space_ops.h"    // Basis_BuildFromRotationScale (the camera's screen-right direction)
#include "entities/label.h"           // Bodies' names (the Names toggle)
#include "math/geometry.h"            // MAX_SHAPE_VERTICES, Polygon_Triangulate, Polygon_AreaCentroid
#include "system/gfx3d.h"
#include "colour/colour.h"             // game_default_palette (the gizmos' colours)
#include "world/entity_gizmos.h"       // IsGizmoEnabled, the 3D collision markers
#include "system/gfx2d.h"              // Gfx2d_DrawText (the grid labels)
#include "system/debug_overlay_system.h" // IsDebugEnabled (the universe grid labels toggle)
#include "system/post_process.h"      // PostFX_ActiveCelBands (cel shading)
#include "system/light_map.h"         // LightMap_AddMask (bodies kept out of the 2D view's light map)
#include "system/viewport_system.h"   // game_viewport
#include "world/lighting.h"
#include "world/world.h"
#include "world/world2d.h"
#include "system/world_system.h"  // WorldGridMode, world_grid_mode, the grid labels setting
#include "world/world_renderer.h" // WorldRenderer_LookSlotForSurface / TopTextureCoords / FaceFromSlot (materials)
#include "world/world3d.h"        // 3D worlds: their bodies and blocks
#include "world/universe.h"       // Universe_IsRootWorldId (the root's axes are the universe's)
#include "world/sun_shadow.h"     // The sun's shadow map: fitting its view and who shares it
#include "world/point_shadow.h"   // The point lights' shadow atlas: face views and culling
#include "system/mesh_registry.h" // RenderMesh bounds (a mesh body's reach, for the shadow map's height)
#include "entities/mesh.h"        // MeshComponent_FileToBody
#include "system/ui_system.h"     // SelectionSet_Contains (selected bodies are outlined)
#include "system/ui/body3d_fields.h" // Body3dFields_ActivePiece (the edited piece's outline)
#include "world/collider_view.h"     // The collider colour and view (colliders outlined, looks dimmed)
#include "physics/collider2d.h"      // Collider2d_WorldPiece (a 2D body's pieces in the collider view)
#include "system/player_system.h" // Play mode: no outlines, and the played body hidden up close

// A flat body is drawn this far (world-local units) above its height, so it is not hidden by the ground it lies on (the
// depth test passes only nearer surfaces). Far too small to see.
#define FLAT_BODY_LIFT 0.01f

// The face of a point light's shadow atlas being drawn (UniverseRenderer3d_RenderPointShadows), for the caster routines
// below, which are the colour pass's own. Inactive (the colour pass and the sun's pass) every test below passes at the cost
// of one bool. File-static as the sun's frame state is.
typedef struct PointCasterFilter
{
    bool active;
    Vector3d light; // The light's world-local position (x, y, height)
    float radius;   // Its reach, the face's far plane
    int face;       // The face being drawn (0 .. 5)
    EntityId skip;  // The entity carrying the light: it casts nothing into its own light's map
} PointCasterFilter;

static PointCasterFilter s_filter;

// Whether the entity or body `id` is the carrier of the light whose map is being drawn (it casts nothing into it: the light
// sits in or on it, so it would shade everything round it, which SceneLight_WithoutPointLight already avoids when lit).
static bool CasterSkipped(EntityId id)
{
    return s_filter.active && id != INVALID_ENTITY_ID && id == s_filter.skip;
}

// Whether the axis-aligned box low..high (world-local) cannot put a triangle into the face being drawn. The test uses the
// sphere round the box's centre that reaches its corners, so it is conservative (never drops a caster that could reach the
// face). Always false when no atlas face is being drawn.
static bool CasterBoundsMissFace(Vector3d low, Vector3d high)
{
    if (!s_filter.active)
    {
        return false;
    }
    const Vector3d centre = VectorScale_3d(VectorSum_3d(low, high), 0.5f);
    const float reach = 0.5f * VectorMagnitude_3d(VectorDiff_3d(high, low));
    return !PointShadow_SphereTouchesFace(s_filter.light, s_filter.radius, s_filter.face, centre, reach);
}

// CasterBoundsMissFace for a footprint (`count` points) drawn flat at height z.
static bool CasterFootprintMissesFace(const Vector2d *points, int count, float z)
{
    if (!s_filter.active)
    {
        return false;
    }
    Vector3d low = {points[0].x, points[0].y, z};
    Vector3d high = low;
    for (int i = 1; i < count; i++)
    {
        low = (Vector3d){fminf(low.x, points[i].x), fminf(low.y, points[i].y), z};
        high = (Vector3d){fmaxf(high.x, points[i].x), fmaxf(high.y, points[i].y), z};
    }
    return CasterBoundsMissFace(low, high);
}

// One flat quad facing up at height z, corners in order (two triangles), textured once across it (a at u, v = 0, 0;
// c at 1, 1) or plain with INVALID_TEXTURE_ID.
static void DrawFlatQuad(Vector2d a, Vector2d b, Vector2d c, Vector2d d, float z, ColourRgba colour, TextureId texture)
{
    const Vector3d up = {0.0f, 0.0f, 1.0f};
    Gfx3dVertex v[4] = {{{a.x, a.y, z}, up, colour, {0.0f, 0.0f}}, {{b.x, b.y, z}, up, colour, {1.0f, 0.0f}},
                        {{c.x, c.y, z}, up, colour, {1.0f, 1.0f}}, {{d.x, d.y, z}, up, colour, {0.0f, 1.0f}}};
    Gfx3d_DrawTriangle(texture, &v[0], &v[1], &v[2]);
    Gfx3d_DrawTriangle(texture, &v[0], &v[2], &v[3]);
}

// A polygon at height z facing up (a roof, or a flat body), triangulated (it may be concave), textured with one
// texture coordinate per point (`uvs`) or plain with INVALID_TEXTURE_ID (`uvs` may then be NULL).
static void DrawFlatPolygon(const Vector2d *points, int count, float z, ColourRgba colour, TextureId texture,
                            const Vector2d *uvs)
{
    int indices[3 * (MAX_SHAPE_VERTICES - 2)];
    int triangles = Polygon_Triangulate(points, count, indices);
    const Vector3d up = {0.0f, 0.0f, 1.0f};
    for (int t = 0; t < triangles; t++)
    {
        Gfx3dVertex v[3];
        for (int k = 0; k < 3; k++)
        {
            int index = indices[(3 * t) + k];
            Vector2d p = points[index];
            v[k] = (Gfx3dVertex){{p.x, p.y, z}, up, colour, uvs ? uvs[index] : (Vector2d){0.0f, 0.0f}};
        }
        Gfx3d_DrawTriangle(texture, &v[0], &v[1], &v[2]);
    }
}

// A nested world's ground: its present cells as flat tiles in their tile colours (the world's fill colour for plain
// cells), each row's runs of equal colour merged into one quad, as the 2D view's ground fill does; a cell whose tile type
// has a texture is its own quad with the texture, untinted, and breaks the run.
static void DrawWorldGround3d(World *world)
{
    const GridSpace2d *grid = &world->grid_space;
    const Space2d *space = &grid->space;
    const float gox = space->grid_origin.x;
    const float goy = space->grid_origin.y;
    for (int row = 0; row < space->rows; row++)
    {
        int run_start = -1;
        ColourRgba run_colour = {0};
        for (int col = 0; col <= space->columns; col++)
        {
            // The colour of this cell (alpha 0 for an absent cell, or past the row's end, which closes the run), or its
            // texture.
            ColourRgba colour = {0};
            TextureId texture = INVALID_TEXTURE_ID;
            if (col < space->columns)
            {
                int index = (row * space->columns) + col;
                if (Cell_IsPresent(space, index))
                {
                    const Cell *cell = (const Cell *)((const char *)space->cells.items +
                                                      ((size_t)index * space->cells.elem_bytes));
                    colour = TilePalette_ColourForType(cell->tile_type, grid->colour_fill);
                    texture = TilePalette_TextureForType(cell->tile_type);
                }
            }
            if (texture != INVALID_TEXTURE_ID)
            {
                colour.a = 0; // Ends the current run below; the textured cell is drawn on its own
            }
            bool same = run_start >= 0 && colour.a > 0 && colour.r == run_colour.r && colour.g == run_colour.g &&
                        colour.b == run_colour.b && colour.a == run_colour.a;
            if (same)
            {
                continue;
            }
            if (run_start >= 0)
            {
                // Close the run [run_start, col) of this row.
                float x0 = gox + (float)run_start;
                float x1 = gox + (float)col;
                float y0 = goy + (float)row;
                float y1 = y0 + 1.0f;
                DrawFlatQuad((Vector2d){x0, y0}, (Vector2d){x1, y0}, (Vector2d){x1, y1}, (Vector2d){x0, y1}, 0.0f,
                             run_colour, INVALID_TEXTURE_ID);
            }
            if (texture != INVALID_TEXTURE_ID)
            {
                float x0 = gox + (float)col;
                float y0 = goy + (float)row;
                DrawFlatQuad((Vector2d){x0, y0}, (Vector2d){x0 + 1.0f, y0}, (Vector2d){x0 + 1.0f, y0 + 1.0f},
                             (Vector2d){x0, y0 + 1.0f}, 0.0f, (ColourRgba){255, 255, 255, 255}, texture);
            }
            run_start = (colour.a > 0) ? col : -1;
            run_colour = colour;
        }
    }
}

// Draws one floor (a world's ground) from `context`, for DrawLitGround3d, which draws it once per lighting pass.
typedef void (*GroundDrawFn)(const void *context);

// DrawWorldGround3d as a GroundDrawFn (`context` is the World).
static void DrawWorldGroundFn(const void *context)
{
    DrawWorldGround3d((World *)context);
}

// The root world's floor: one plain quad over part of the universe, for DrawRootFloorFn.
typedef struct RootFloor
{
    Vector2d min;
    Vector2d max;
    ColourRgba colour;
} RootFloor;

// Draw the root world's floor (`context` is a RootFloor).
static void DrawRootFloorFn(const void *context)
{
    const RootFloor *floor = (const RootFloor *)context;
    DrawFlatQuad(floor->min, (Vector2d){floor->max.x, floor->min.y}, floor->max, (Vector2d){floor->min.x, floor->max.y},
                 0.0f, floor->colour, INVALID_TEXTURE_ID);
}

// Mark one shadow region (a convex fan of ground points, from Lighting_ForEachShadowRegion) on the ground, in the
// current shadow blend (marking or clearing).
static void DrawShadowRegionFn(const Vector2d *region, int count, void *context)
{
    (void)context;
    const Vector3d up = {0.0f, 0.0f, 1.0f};
    const ColourRgba white = {255, 255, 255, 255}; // Opaque: the clear pass writes this alpha back
    Gfx3dVertex first = {{region[0].x, region[0].y, 0.0f}, up, white, {0.0f, 0.0f}};
    for (int k = 1; k + 1 < count; k++)
    {
        Gfx3dVertex b = {{region[k].x, region[k].y, 0.0f}, up, white, {0.0f, 0.0f}};
        Gfx3dVertex c = {{region[k + 1].x, region[k + 1].y, 0.0f}, up, white, {0.0f, 0.0f}};
        Gfx3d_DrawTriangle(INVALID_TEXTURE_ID, &first, &b, &c);
    }
}

// A world's floor in its lighting, with the ground shadows of its point lights. The floor is drawn once lit by
// everything except the point lights that some solid of the world blocks (and that have no shadow map: a mapped light is
// shadowed by the shader, on the floor too); then for each of those lights, its shadow
// regions are marked, the floor is drawn again lit by that light alone (no sun or ambience) and added outside the
// marks, and the marks are cleared (see Gfx3dBlend). So a shadow takes away exactly that light's share of the floor,
// however many solids' shadows overlap there, and leaves the world's ambience and other lights alone.
static void DrawLitGround3d(const World *world, const SceneLight *light, GroundDrawFn draw_ground,
                            const void *ground)
{
    // The lighting of the first pass: the point lights that cast no shadow, and those with a shadow map (the shader shadows
    // them on the floor like every other surface, so their floor-only regions below would shadow the floor twice); the
    // others are drawn on their own below.
    SceneLight base = *light;
    base.point_count = 0;
    int shadowed[SCENE_MAX_POINT_LIGHTS];
    int shadowed_count = 0;
    for (int i = 0; i < light->point_count && i < SCENE_MAX_POINT_LIGHTS; i++)
    {
        const ScenePointLight *point = &light->points[i];
        if (Gfx3d_PointShadowSlot(point->entity_id) < 0 &&
            Lighting_LightCastsShadows(world, point->position, point->height, point->radius))
        {
            shadowed[shadowed_count++] = i;
        }
        else
        {
            base.points[base.point_count++] = *point;
        }
    }
    Gfx3d_SetLight(&base);
    draw_ground(ground);

    for (int s = 0; s < shadowed_count; s++)
    {
        const ScenePointLight *point = &light->points[shadowed[s]];
        SceneLight only = *light;
        only.ambient_red = 0.0f; // No sun or ambience: they were in the first pass
        only.ambient_green = 0.0f;
        only.ambient_blue = 0.0f;
        only.point_count = 1;
        only.points[0] = *point;

        Gfx3d_SetBlend(GFX3D_BLEND_MARK_SHADOW);
        Lighting_ForEachShadowRegion(world, point->position, point->height, point->radius, DrawShadowRegionFn, NULL);
        Gfx3d_SetBlend(GFX3D_BLEND_ADD_UNSHADOWED);
        Gfx3d_SetLight(&only);
        draw_ground(ground);
        Gfx3d_SetBlend(GFX3D_BLEND_CLEAR_SHADOW);
        Lighting_ForEachShadowRegion(world, point->position, point->height, point->radius, DrawShadowRegionFn, NULL);
    }
    Gfx3d_SetBlend(GFX3D_BLEND_NORMAL);
}

// Colour of the shadow an airborne body (z > 0) casts straight down on the ground, as in the 2D view
// (world_renderer.c, entity_shadow_colour): dark and translucent.
static const ColourRgba drop_shadow_colour = {0, 0, 0, 70};

// The shadows airborne bodies of a world cast straight down: each visible body above the ground (z > 0) drawn as its
// footprint on the ground in the shadow colour, unlit, as in the 2D view. A hair above the ground (half a flat body's
// lift), so the depth test keeps it over the floor and under a flat body.
static void DrawDropShadows3d(World *world)
{
    SceneLight unlit = SceneLight_Unlit();
    bool lit = false; // The unlit lighting is set before the first shadow only
    Body2d *entity;
    LArray_ForEach((LArray *)World_Entities2d(world), Body2d *, entity)
    {
        int count = (int)entity->surface.surface_vectors.count;
        if (!(entity->status_flags & ENTITY_STATUS_FLAG_VISIBLE) || entity->z <= 0.0f || count < 3)
        {
            continue;
        }
        if (!lit)
        {
            Gfx3d_SetLight(&unlit);
            lit = true;
        }
        count = (count > MAX_SHAPE_VERTICES) ? MAX_SHAPE_VERTICES : count;
        Vector2d footprint[MAX_SHAPE_VERTICES];
        Body2d_TransformVertices(entity, footprint, count);
        DrawFlatPolygon(footprint, count, FLAT_BODY_LIFT * 0.5f, drop_shadow_colour, INVALID_TEXTURE_ID, NULL);
    }
}

// The universe grid's line widths in window pixels, as the 2D view draws them: its lines and its axes.
#define UNIVERSE_GRID_LINE_WIDTH_PX 1.0f
#define UNIVERSE_AXIS_WIDTH_PX 2.5f

// Grid line widths in window pixels, as the 2D view draws them: cell lines and the bold world border.
#define GRID_LINE_WIDTH_PX 1.0f
#define GRID_BORDER_WIDTH_PX 3.0f

// Whether cell (col, row) of a grid is present (out of range reads as absent).
static bool CellPresentAt(const Space2d *space, int col, int row)
{
    return col >= 0 && row >= 0 && col < space->columns && row < space->rows &&
           Cell_IsPresent(space, (row * space->columns) + col);
}

// One kind of grid edge between two cells: none (both absent), a cell line (both present) or the border (one present).
typedef enum GridEdge
{
    GRID_EDGE_NONE = 0,
    GRID_EDGE_CELL,
    GRID_EDGE_BORDER
} GridEdge;

// The edge between two cells by their presence.
static GridEdge GridEdgeBetween(bool a, bool b)
{
    return (a && b) ? GRID_EDGE_CELL : ((a || b) ? GRID_EDGE_BORDER : GRID_EDGE_NONE);
}

// Draw one run of equal edges from `from` to `to` (world-local, on the ground). The world grid toggle decides what
// shows, as in the 2D view: FULL draws cell lines and the border, BORDER only the border, OFF nothing.
static void DrawGridRun(GridEdge edge, Vector2d from, Vector2d to, ColourRgba colour)
{
    const bool shown = (edge == GRID_EDGE_BORDER && world_grid_mode != WORLD_GRID_MODE_OFF) ||
                       (edge == GRID_EDGE_CELL && world_grid_mode == WORLD_GRID_MODE_FULL);
    if (shown)
    {
        Gfx3d_DrawLine((Vector3d){from.x, from.y, 0.0f}, (Vector3d){to.x, to.y, 0.0f},
                       (edge == GRID_EDGE_BORDER) ? GRID_BORDER_WIDTH_PX : GRID_LINE_WIDTH_PX, colour);
    }
}

// A nested world's grid lines on its ground, in its line colour: a thin line between present cells and the bold border
// round the present cells (carved shapes included), each line's runs of equal edges merged into one line.
static void DrawWorldGridLines3d(World *world)
{
    const Space2d *space = &world->grid_space.space;
    const ColourRgba colour = world->grid_space.colour_line;
    const float gox = space->grid_origin.x;
    const float goy = space->grid_origin.y;
    // Lines along x, one per row boundary: the edge under each column is between the cells above and below it.
    for (int line = 0; line <= space->rows; line++)
    {
        int run_start = 0;
        GridEdge run = GRID_EDGE_NONE;
        for (int col = 0; col <= space->columns; col++)
        {
            GridEdge edge = (col < space->columns) ? GridEdgeBetween(CellPresentAt(space, col, line - 1),
                                                                     CellPresentAt(space, col, line))
                                                   : GRID_EDGE_NONE;
            if (edge != run)
            {
                DrawGridRun(run, (Vector2d){gox + run_start, goy + line}, (Vector2d){gox + col, goy + line}, colour);
                run = edge;
                run_start = col;
            }
        }
    }
    // Lines along y, one per column boundary.
    for (int line = 0; line <= space->columns; line++)
    {
        int run_start = 0;
        GridEdge run = GRID_EDGE_NONE;
        for (int row = 0; row <= space->rows; row++)
        {
            GridEdge edge = (row < space->rows) ? GridEdgeBetween(CellPresentAt(space, line - 1, row),
                                                                  CellPresentAt(space, line, row))
                                                : GRID_EDGE_NONE;
            if (edge != run)
            {
                DrawGridRun(run, (Vector2d){gox + line, goy + run_start}, (Vector2d){gox + line, goy + row}, colour);
                run = edge;
                run_start = row;
            }
        }
    }
}

// A footprint vertex is a corner (an edge of the solid runs up it) where the outline turns by more than this.
#define CORNER_MIN_TURN_COS 0.906f // cos(25 degrees)

// Whether vertex i of a footprint is a real corner rather than one step round a curve: the directions of its two edges
// differ by more than 25 degrees.
static bool IsFootprintCorner(const Vector2d *points, int count, int i)
{
    Vector2d previous = points[(i + count - 1) % count];
    Vector2d next = points[(i + 1) % count];
    Vector2d in = VectorNormalize_2d(VectorDiff_2d(points[i], previous));
    Vector2d out = VectorNormalize_2d(VectorDiff_2d(next, points[i]));
    return VectorDot_2d(in, out) < CORNER_MIN_TURN_COS;
}

// A closed loop of points at height z as outline lines.
static void DrawOutlineLoop(const Vector2d *points, int count, float z, float width, ColourRgba colour)
{
    for (int i = 0; i < count; i++)
    {
        const Vector2d a = points[i];
        const Vector2d b = points[(i + 1) % count];
        Gfx3d_DrawLine((Vector3d){a.x, a.y, z}, (Vector3d){b.x, b.y, z}, width, colour);
    }
}

// How a surface is painted: its slot's texture tinted, or its slot's colour, else the entity's fill (no slot).
typedef struct SurfacePaint
{
    TextureId texture; // INVALID_TEXTURE_ID: plain colour
    ColourRgba colour; // The tint when textured
} SurfacePaint;

// The paint of a surface whose look slot is `slot` (WorldRenderer_LookSlotForSurface; NULL for none).
static SurfacePaint PaintForSlot(const MaterialSlot *slot, ColourRgba fill)
{
    if (slot && slot->texture_id != INVALID_TEXTURE_ID)
    {
        return (SurfacePaint){slot->texture_id, slot->tint};
    }
    return (SurfacePaint){INVALID_TEXTURE_ID, (slot && slot->colour.a > 0) ? slot->colour : fill};
}

// An entity's TOP surface (a flat body, or a solid's roof) through the points `top` at height z, painted by its
// material's TOP slot. The texture coordinates come from the LOCAL footprint (WorldRenderer_TopTextureCoords), as in
// the 2D view, so the texture turns with the body and a roof's texture matches its footprint's.
static void DrawEntityTop3d(const Body2d *entity, const MaterialComponent *material, const Vector2d *top, int count,
                            float z)
{
    const MaterialSlot *slot = WorldRenderer_LookSlotForSurface(material, MATERIAL_SURFACE_TOP, 0);
    SurfacePaint paint = PaintForSlot(slot, entity->fill_colour);
    Vector2d uvs[MAX_SHAPE_VERTICES];
    if (paint.texture != INVALID_TEXTURE_ID)
    {
        WorldRenderer_TopTextureCoords((const Vector2d *)entity->surface.surface_vectors.items, count, slot, uvs);
    }
    DrawFlatPolygon(top, count, z, paint.colour, paint.texture, (paint.texture != INVALID_TEXTURE_ID) ? uvs : NULL);
}

// A sprite in place of the body, as in the 2D view: centred on the anchor plus its offset in the object's own axes.
// Flat, it lies on the ground at the object's height, turned with it (u along its x axis, v along its y). Upright, it
// stands there as a billboard `size.x` wide and `size.y` tall, its feet on the ground, turned to face along the camera's
// view (`camera_right` is the screen's rightward direction in the world's local space), so it faces the screen however
// the camera orbits. It is lit like a surface facing the camera (upright) or the sky (flat). This is the core, for an
// object at `anchor` (world-local) on the height `z` whose own x and y axes are `axis_x` and `axis_y` (unit, in the floor
// plane); DrawSprite3d and DrawBodySprite3d give it a 2D body's and a 3D body's placement.
static void DrawSpriteAt3d(Vector2d anchor, Vector2d axis_x, Vector2d axis_y, float z, const SpriteComponent *sprite,
                           Vector2d camera_right)
{
    Vector2d centre = VectorSum_2d(anchor, VectorSum_2d(VectorScale_2d(axis_x, sprite->offset.x),
                                                        VectorScale_2d(axis_y, sprite->offset.y)));
    const ColourRgba tint = sprite->tint;
    if (sprite->upright)
    {
        Vector2d half_across = VectorScale_2d(camera_right, sprite->size.x * 0.5f);
        // Facing the camera: horizontal, a quarter turn from the screen's right toward the viewer (z up cross right).
        Vector3d facing = {-camera_right.y, camera_right.x, 0.0f};
        Gfx3dVertex v[4] = {
            {{centre.x - half_across.x, centre.y - half_across.y, z}, facing, tint, {0.0f, 1.0f}},
            {{centre.x + half_across.x, centre.y + half_across.y, z}, facing, tint, {1.0f, 1.0f}},
            {{centre.x + half_across.x, centre.y + half_across.y, z + sprite->size.y}, facing, tint, {1.0f, 0.0f}},
            {{centre.x - half_across.x, centre.y - half_across.y, z + sprite->size.y}, facing, tint, {0.0f, 0.0f}}};
        Gfx3d_DrawTriangle(sprite->texture_id, &v[0], &v[1], &v[2]);
        Gfx3d_DrawTriangle(sprite->texture_id, &v[0], &v[2], &v[3]);
        return;
    }
    Vector2d half_x = VectorScale_2d(axis_x, sprite->size.x * 0.5f);
    Vector2d half_y = VectorScale_2d(axis_y, sprite->size.y * 0.5f);
    const Vector3d up = {0.0f, 0.0f, 1.0f};
    const float lifted = z + FLAT_BODY_LIFT;
    Gfx3dVertex v[4] = {
        {{centre.x - half_x.x - half_y.x, centre.y - half_x.y - half_y.y, lifted}, up, tint, {0.0f, 0.0f}},
        {{centre.x + half_x.x - half_y.x, centre.y + half_x.y - half_y.y, lifted}, up, tint, {1.0f, 0.0f}},
        {{centre.x + half_x.x + half_y.x, centre.y + half_x.y + half_y.y, lifted}, up, tint, {1.0f, 1.0f}},
        {{centre.x - half_x.x + half_y.x, centre.y - half_x.y + half_y.y, lifted}, up, tint, {0.0f, 1.0f}}};
    Gfx3d_DrawTriangle(sprite->texture_id, &v[0], &v[1], &v[2]);
    Gfx3d_DrawTriangle(sprite->texture_id, &v[0], &v[2], &v[3]);
}

// A 2D body's sprite (DrawSpriteAt3d): at its anchor and height, in its own axes.
static void DrawSprite3d(const Body2d *entity, const SpriteComponent *sprite, Vector2d camera_right)
{
    DrawSpriteAt3d(entity->anchor_position, entity->local_axis_x, entity->local_axis_y, entity->z, sprite, camera_right);
}

// A 3D body's sprite (DrawSpriteAt3d), in place of the body as for a 2D body: at its centre seen from above, on the
// height of its lowest point (where a 2D body's sprite stands, its feet on its ground), turned with the body's turn
// about the vertical (its own x axis seen from above; a body tipped with x straight up keeps the world's axes).
static void DrawBodySprite3d(const Body3d *body, const SpriteComponent *sprite, Vector2d camera_right)
{
    const Vector3d x_axis = Quaternion_RotateVector(body->orientation, (Vector3d){1.0f, 0.0f, 0.0f});
    Vector2d axis_x = VectorNormalize_2d((Vector2d){x_axis.x, x_axis.y});
    if (VectorMagnitude_2d(axis_x) < 0.5f)
    {
        axis_x = (Vector2d){1.0f, 0.0f};
    }
    const Vector2d axis_y = {-axis_x.y, axis_x.x};
    Vector2d outline[BODY3D_MAX_OUTLINE_POINTS];
    float base = body->position.z;
    float top = base;
    Body3d_OutlineFromAbove(body, outline, &base, &top);
    DrawSpriteAt3d((Vector2d){body->position.x, body->position.y}, axis_x, axis_y, base, sprite, camera_right);
}

// An extruded entity as a solid: each ring is the footprint scaled about its centre and lifted (from the body's own
// height `base`); each wall band joins two rings, with its normal pointing away from the solid's centre line, and the top
// ring (when it has any size) is the roof. The outline (when `line_width` > 0) is the bottom and top rings and the line up
// each real footprint corner through the rings (IsFootprintCorner), so a box shows its edges and a cylinder its rims.
static void DrawSolid(const Body2d *entity, const Vector2d *footprint, int count,
                      const ExtrusionComponent *extrusion, const MaterialComponent *material, float base)
{
    const ColourRgba colour = entity->fill_colour;
    const float line_width = entity->line_width;
    const ColourRgba line_colour = entity->line_colour;
    ExtrusionRing rings[EXTRUSION_MAX_RINGS];
    int ring_count = Extrusion_BuildRings(extrusion, rings, EXTRUSION_MAX_RINGS);
    if (ring_count < 2)
    {
        return;
    }
    Vector2d centre = Polygon_AreaCentroid(footprint, count);
    Vector2d ring_points[EXTRUSION_MAX_RINGS][MAX_SHAPE_VERTICES];
    // The box of every point about to be drawn (for a point light's atlas face, which skips what cannot reach it). It is
    // gathered from the exact ring points and heights, so a ring scaled past 1 or an offset footprint is inside it.
    Vector3d box_low = {INFINITY, INFINITY, INFINITY};
    Vector3d box_high = {-INFINITY, -INFINITY, -INFINITY};
    for (int r = 0; r < ring_count; r++)
    {
        for (int i = 0; i < count; i++)
        {
            ring_points[r][i] = (Vector2d){centre.x + ((footprint[i].x - centre.x) * rings[r].scale),
                                           centre.y + ((footprint[i].y - centre.y) * rings[r].scale)};
            if (s_filter.active)
            {
                const float z = base + rings[r].height;
                box_low = (Vector3d){fminf(box_low.x, ring_points[r][i].x), fminf(box_low.y, ring_points[r][i].y),
                                     fminf(box_low.z, z)};
                box_high = (Vector3d){fmaxf(box_high.x, ring_points[r][i].x), fmaxf(box_high.y, ring_points[r][i].y),
                                      fmaxf(box_high.z, z)};
            }
        }
    }
    if (CasterBoundsMissFace(box_low, box_high))
    {
        return; // Nothing of this solid can fall in the face being drawn
    }
    // How textures lie on the walls (the 2D view's rule, ExtrusionTexCoords_*), and each wall's paint.
    ExtrusionTexCoords tex_coords;
    ExtrusionTexCoords_Measure(footprint, count, rings, ring_count, &tex_coords);
    for (int r = 0; r + 1 < ring_count; r++)
    {
        float z0 = base + rings[r].height;
        float z1 = base + rings[r + 1].height;
        for (int i = 0; i < count; i++)
        {
            int j = (i + 1) % count;
            Vector3d p00 = {ring_points[r][i].x, ring_points[r][i].y, z0};
            Vector3d p01 = {ring_points[r][j].x, ring_points[r][j].y, z0};
            Vector3d p10 = {ring_points[r + 1][i].x, ring_points[r + 1][i].y, z1};
            Vector3d p11 = {ring_points[r + 1][j].x, ring_points[r + 1][j].y, z1};
            // The face normal from its edges (the lower edge, or the upper one where the lower ring is a point), turned
            // to face away from the centre line.
            Vector3d along = VectorDiff_3d(p01, p00);
            if (VectorDot_3d(along, along) < 1e-12f)
            {
                along = VectorDiff_3d(p11, p10);
            }
            Vector3d up = VectorDiff_3d((VectorDot_3d(VectorDiff_3d(p10, p00), VectorDiff_3d(p10, p00)) > 1e-12f) ? p10 : p11,
                                        p00);
            Vector3d normal = VectorNormalize_3d(VectorCross_3d(along, up));
            Vector3d middle = VectorScale_3d(VectorSum_3d(VectorSum_3d(p00, p01), VectorSum_3d(p10, p11)), 0.25f);
            Vector3d outward = {middle.x - centre.x, middle.y - centre.y, 0.0f};
            if (VectorDot_3d(normal, outward) < 0.0f)
            {
                normal = VectorScale_3d(normal, -1.0f);
            }
            // The wall's slot: its texture (tinted) with the 2D view's coordinates, or its colour, else the fill.
            const MaterialSlot *slot = WorldRenderer_LookSlotForSurface(material, MATERIAL_SURFACE_WALL, i);
            SurfacePaint paint = PaintForSlot(slot, colour);
            Vector2d uv[4] = {{0.0f, 0.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}};
            if (paint.texture != INVALID_TEXTURE_ID)
            {
                ExtrusionFace face = WorldRenderer_FaceFromSlot(slot);
                ExtrusionTexCoords_Face(&tex_coords, &face, r, i, uv);
            }
            Gfx3dVertex a = {p00, normal, paint.colour, uv[0]};
            Gfx3dVertex b = {p01, normal, paint.colour, uv[1]};
            Gfx3dVertex c = {p11, normal, paint.colour, uv[2]};
            Gfx3dVertex d = {p10, normal, paint.colour, uv[3]};
            Gfx3d_DrawTriangle(paint.texture, &a, &b, &c);
            Gfx3d_DrawTriangle(paint.texture, &a, &c, &d);
        }
    }
    if (rings[ring_count - 1].scale > 0.0f)
    {
        DrawEntityTop3d(entity, material, ring_points[ring_count - 1], count, base + rings[ring_count - 1].height);
    }
    if (line_width > 0.0f)
    {
        DrawOutlineLoop(ring_points[0], count, base + rings[0].height, line_width, line_colour);
        DrawOutlineLoop(ring_points[ring_count - 1], count, base + rings[ring_count - 1].height, line_width, line_colour);
        for (int r = 0; r + 1 < ring_count; r++)
        {
            for (int i = 0; i < count; i++)
            {
                if (!IsFootprintCorner(footprint, count, i))
                {
                    continue; // A round footprint's vertices are not edges: no stripes up a cylinder or dome
                }
                Gfx3d_DrawLine((Vector3d){ring_points[r][i].x, ring_points[r][i].y, base + rings[r].height},
                               (Vector3d){ring_points[r + 1][i].x, ring_points[r + 1][i].y, base + rings[r + 1].height},
                               line_width, line_colour);
            }
        }
    }
}

// Every visible entity of a world, in its own lighting: an entity carrying a point light is not lit by it (it sits in
// or on the body), and an emissive one is unlit (drawn in its own colours), as in the 2D view.
static void DrawWorldEntities3d(World *world, const SceneLight *world_light, Vector2d camera_right)
{
    const SceneLight *current = NULL; // The lighting last handed to gfx3d (it flushes on a change)
    SceneLight own = {0};
    SceneLight unlit = SceneLight_Unlit();
    // Rendering a shadow map (the sun's, or a face of a point light's): only what casts a shadow is drawn
    const bool sun_pass = Gfx3d_InShadowPass();
    Body2d *entity;
    LArray_ForEach((LArray *)World_Entities2d(world), Body2d *, entity)
    {
        if (!(entity->status_flags & ENTITY_STATUS_FLAG_VISIBLE) || CasterSkipped(entity->id) || PlayerSystem_HidesBody(entity->id))
        {
            continue;
        }
        int count = (int)entity->surface.surface_vectors.count;
        if (count < 3)
        {
            continue;
        }
        count = (count > MAX_SHAPE_VERTICES) ? MAX_SHAPE_VERTICES : count;

        // The lighting this entity takes.
        const SceneLight *light = world_light;
        if (entity->emissive > 0.0f)
        {
            light = &unlit;
        }
        else if (EntityRegistry_GetLight(entity->id))
        {
            own = SceneLight_WithoutPointLight(world_light, entity->id);
            light = &own;
        }
        if (light != current || light == &own)
        {
            Gfx3d_SetLight(light);
            current = light;
        }

        // A sprite with a texture replaces the whole body (its polygon, extrusion and material), as in the 2D view.
        const SpriteComponent *sprite = EntityRegistry_GetSprite(entity->id);
        if (SpriteComponent_HasTexture(sprite))
        {
            if (sun_pass)
            {
                // In the sun's map a billboard casts nothing; an airborne sprite entity casts its footprint at its
                // height (what the old drop shadow showed). One on the ground has no height to cast.
                if (entity->z > 0.0f)
                {
                    Vector2d shadow_footprint[MAX_SHAPE_VERTICES];
                    Body2d_TransformVertices(entity, shadow_footprint, count);
                    if (!CasterFootprintMissesFace(shadow_footprint, count, entity->z + FLAT_BODY_LIFT))
                    {
                        DrawFlatPolygon(shadow_footprint, count, entity->z + FLAT_BODY_LIFT, drop_shadow_colour,
                                        INVALID_TEXTURE_ID, NULL);
                    }
                }
                continue;
            }
            DrawSprite3d(entity, sprite, camera_right);
            continue;
        }

        const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(entity->id);
        if (sun_pass && !extrusion && entity->z <= 0.0f)
        {
            continue; // A flat body on the ground casts nothing (and would only shade the ground it lies on)
        }
        Vector2d footprint[MAX_SHAPE_VERTICES];
        Body2d_TransformVertices(entity, footprint, count);
        const MaterialComponent *material = EntityRegistry_GetMaterial(entity->id);
        if (extrusion)
        {
            DrawSolid(entity, footprint, count, extrusion, material, entity->z);
        }
        else if (!CasterFootprintMissesFace(footprint, count, entity->z + FLAT_BODY_LIFT))
        {
            DrawEntityTop3d(entity, material, footprint, count, entity->z + FLAT_BODY_LIFT);
            DrawOutlineLoop(footprint, count, entity->z + FLAT_BODY_LIFT, entity->line_width, entity->line_colour);
        }
    }
}

// The screen's rightward direction in a world's local space (unit length), for upright sprites: the camera's view x axis
// in source space (the first row of its rotation), taken through the inverse of the world's local-to-root 2D matrix.
static Vector2d CameraRightInWorld(const Camera2d *camera, const World *world)
{
    Basis2d basis = Basis_BuildFromRotationScale(camera->rotation, (Vector2d){1.0f, 1.0f});
    Vector2d right = {basis.u.x, basis.v.x};
    const Matrix3x3 *m = &world->tunnel.source_to_dest_mtx;
    float determinant = (m->col1.x * m->col2.y) - (m->col2.x * m->col1.y);
    if (fabsf(determinant) > 1e-8f)
    {
        right = (Vector2d){((m->col2.y * right.x) - (m->col2.x * right.y)) / determinant,
                           ((-m->col1.y * right.x) + (m->col1.x * right.y)) / determinant};
    }
    return VectorNormalize_2d(right);
}

// ---- 3D worlds: blocks and bodies ----------------------------------------------------------------------------------

// Line width (window pixels) of the bodies' edges and the blocks' top edges.
#define BODY3D_LINE_WIDTH_PX 1.0f
// A sphere is drawn as this many bands round (longitude) and from pole to pole (latitude).
#define SPHERE_SEGMENTS 16
#define SPHERE_RINGS 10

static void DrawWorldVolume3d(World *world); // Defined with the matter bodies' drawing, whose quads it shares
// A 3D world's blocks (world3d.h): the cells of its volume (World3d_Volume), drawn from the volume's merged quads.
static void DrawWorldBlocks3d(World *world)
{
    DrawWorldVolume3d(world);
}
// The point of a unit sphere at latitude ring `ring` (0 = the bottom pole) and longitude `segment`, in the body's own
// axes; it is also the outward normal there.
static Vector3d SpherePoint(int ring, int segment)
{
    float latitude = PI * (((float)ring / (float)SPHERE_RINGS) - 0.5f);
    float longitude = (2.0f * PI) * ((float)segment / (float)SPHERE_SEGMENTS);
    return (Vector3d){cosf(latitude) * cosf(longitude), cosf(latitude) * sinf(longitude), sinf(latitude)};
}

// A sphere piece `pose` of `body`: bands of quads between latitude rings, with smooth normals (each vertex's own
// direction), turned with the piece so the body's spin shows through the lighting of its facets.
static void DrawSphereBody3d(const Body3d *body, const Body3dPiecePose *pose)
{
    const float radius = pose->half_extents.x;
    // Painted by its MATERIAL's TOP slot as a prism's caps are (a ball has one surface): the slot's colour, or its
    // texture wrapped round like a globe (u round the equator by segment, v pole to pole by ring), else the fill.
    const MaterialComponent *material = (body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetMaterial(body->id) : NULL;
    const SurfacePaint paint =
        PaintForSlot(WorldRenderer_LookSlotForSurface(material, MATERIAL_SURFACE_TOP, 0), body->fill_colour);
    for (int ring = 0; ring < SPHERE_RINGS; ring++)
    {
        for (int segment = 0; segment < SPHERE_SEGMENTS; segment++)
        {
            // The quad's corners as (ring, segment) pairs, in the order they are drawn.
            const int corner_ring[4] = {ring, ring, ring + 1, ring + 1};
            const int corner_segment[4] = {segment, segment + 1, segment + 1, segment};
            Gfx3dVertex v[4];
            for (int i = 0; i < 4; i++)
            {
                Vector3d normal =
                    Quaternion_RotateVector(pose->orientation, SpherePoint(corner_ring[i], corner_segment[i]));
                Vector2d uv = {(float)corner_segment[i] / (float)SPHERE_SEGMENTS,
                               (float)corner_ring[i] / (float)SPHERE_RINGS};
                v[i] = (Gfx3dVertex){VectorSum_3d(pose->position, VectorScale_3d(normal, radius)), normal,
                                     paint.colour, uv};
            }
            Gfx3d_DrawTriangle(paint.texture, &v[0], &v[1], &v[2]);
            Gfx3d_DrawTriangle(paint.texture, &v[0], &v[2], &v[3]);
        }
    }
}

// A box or hull piece `pose` of `body` as the prism it is (a box is a four-sided one): its footprint in its own axes
// (counter-clockwise),
// two caps and a side per footprint edge, painted by its MATERIAL as a 2D solid is (WorldRenderer_LookSlotForSurface:
// the TOP slot on both caps, the WALL slots on the sides; textures laid by the 2D view's rules, the caps by
// WorldRenderer_TopTextureCoords and the sides by ExtrusionTexCoords_*), else its fill colour. Its edges are both cap
// outlines and an upright at each real corner (IsFootprintCorner), so a box shows all twelve and a 16-sided disc its
// rims only.
// A placed box or hull piece's footprint (its own x, y: the hull's corners or the box's four) into `footprint` and its
// corners (world-local) into `corners`: the bottom ring, then the top ring. Returns the footprint's corner count.
static int PrismCorners(const Body3dPiecePose *pose, Vector2d footprint[BODY3D_MAX_HULL_POINTS],
                        Vector3d corners[2 * BODY3D_MAX_HULL_POINTS])
{
    int n = 0;
    if (pose->shape == BODY3D_SHAPE_BOX)
    {
        const Vector3d h = pose->half_extents;
        const Vector2d square[4] = {{-h.x, -h.y}, {h.x, -h.y}, {h.x, h.y}, {-h.x, h.y}};
        for (n = 0; n < 4; n++)
        {
            footprint[n] = square[n];
        }
    }
    else
    {
        for (n = 0; n < pose->hull_count; n++)
        {
            footprint[n] = pose->hull_points[n];
        }
    }
    const Basis3d axes = Quaternion_ToBasis(pose->orientation);
    const Vector3d up = VectorScale_3d(axes.basis_w, pose->half_extents.z);
    for (int i = 0; i < n; i++)
    {
        Vector3d across = VectorSum_3d(VectorScale_3d(axes.basis_u, footprint[i].x), VectorScale_3d(axes.basis_v, footprint[i].y));
        Vector3d middle = VectorSum_3d(pose->position, across);
        corners[i] = VectorDiff_3d(middle, up);
        corners[n + i] = VectorSum_3d(middle, up);
    }
    return n;
}

// A placed box's or hull's edges: both cap outlines and an upright at each real corner (IsFootprintCorner). Also the
// selection outline of a body drawn as a mesh, which shows the pieces it collides as.
static void DrawPrismOutline3d(const Body3dPiecePose *pose, float line_width, ColourRgba line_colour)
{
    Vector2d footprint[BODY3D_MAX_HULL_POINTS];
    Vector3d corners[2 * BODY3D_MAX_HULL_POINTS];
    const int n = PrismCorners(pose, footprint, corners);
    for (int i = 0; i < n; i++)
    {
        int j = (i + 1) % n;
        Gfx3d_DrawLine(corners[i], corners[j], line_width, line_colour);
        Gfx3d_DrawLine(corners[n + i], corners[n + j], line_width, line_colour);
        if (IsFootprintCorner(footprint, n, i))
        {
            Gfx3d_DrawLine(corners[i], corners[n + i], line_width, line_colour);
        }
    }
}

static void DrawPrismBody3d(const Body3d *body, const Body3dPiecePose *pose, float line_width, ColourRgba line_colour)
{
    Vector2d footprint[BODY3D_MAX_HULL_POINTS];
    Vector3d corners[2 * BODY3D_MAX_HULL_POINTS];
    const int n = PrismCorners(pose, footprint, corners);
    const float half_height = pose->half_extents.z;
    const Basis3d axes = Quaternion_ToBasis(pose->orientation);
    const Vector3d up = axes.basis_w;
    const Vector3d down = VectorScale_3d(up, -1.0f);
    const MaterialComponent *material = (body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetMaterial(body->id) : NULL;

    // The caps: the TOP slot on both, laid by the footprint as a 2D roof is.
    const MaterialSlot *top_slot = WorldRenderer_LookSlotForSurface(material, MATERIAL_SURFACE_TOP, 0);
    SurfacePaint top_paint = PaintForSlot(top_slot, body->fill_colour);
    Vector2d cap_uv[BODY3D_MAX_HULL_POINTS] = {{0.0f, 0.0f}};
    if (top_paint.texture != INVALID_TEXTURE_ID)
    {
        WorldRenderer_TopTextureCoords(footprint, n, top_slot, cap_uv);
    }
    for (int i = 1; i + 1 < n; i++)
    {
        Gfx3dVertex top[3] = {{corners[n], up, top_paint.colour, cap_uv[0]},
                              {corners[n + i], up, top_paint.colour, cap_uv[i]},
                              {corners[n + i + 1], up, top_paint.colour, cap_uv[i + 1]}};
        Gfx3dVertex bottom[3] = {{corners[0], down, top_paint.colour, cap_uv[0]},
                                 {corners[i], down, top_paint.colour, cap_uv[i]},
                                 {corners[i + 1], down, top_paint.colour, cap_uv[i + 1]}};
        Gfx3d_DrawTriangle(top_paint.texture, &top[0], &top[1], &top[2]);
        Gfx3d_DrawTriangle(top_paint.texture, &bottom[0], &bottom[1], &bottom[2]);
    }

    // The sides: each footprint edge's WALL slot, laid as a 2D solid's walls (two rings: the bottom and the top).
    const ExtrusionRing rings[2] = {{.height = 0.0f, .scale = 1.0f}, {.height = 2.0f * half_height, .scale = 1.0f}};
    ExtrusionTexCoords tex_coords;
    ExtrusionTexCoords_Measure(footprint, n, rings, 2, &tex_coords);
    for (int i = 0; i < n; i++)
    {
        int j = (i + 1) % n;
        // The side's outward normal: to the right of the counter-clockwise footprint edge, in the body's axes.
        Vector2d edge = VectorNormalize_2d(VectorDiff_2d(footprint[j], footprint[i]));
        Vector3d normal = VectorSum_3d(VectorScale_3d(axes.basis_u, edge.y), VectorScale_3d(axes.basis_v, -edge.x));
        const MaterialSlot *slot = WorldRenderer_LookSlotForSurface(material, MATERIAL_SURFACE_WALL, i);
        SurfacePaint paint = PaintForSlot(slot, body->fill_colour);
        Vector2d uv[4] = {{0.0f, 0.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}};
        if (paint.texture != INVALID_TEXTURE_ID)
        {
            ExtrusionFace face = WorldRenderer_FaceFromSlot(slot);
            ExtrusionTexCoords_Face(&tex_coords, &face, 0, i, uv);
        }
        Gfx3dVertex a = {corners[i], normal, paint.colour, uv[0]};
        Gfx3dVertex b = {corners[j], normal, paint.colour, uv[1]};
        Gfx3dVertex c = {corners[n + j], normal, paint.colour, uv[2]};
        Gfx3dVertex d = {corners[n + i], normal, paint.colour, uv[3]};
        Gfx3d_DrawTriangle(paint.texture, &a, &b, &c);
        Gfx3d_DrawTriangle(paint.texture, &a, &c, &d);
    }
    DrawPrismOutline3d(pose, line_width, line_colour);
}
// A placed sphere piece's selection outline: its three great circles (about its own axes), as its silhouette is round
// from every side and a sphere has no edges to light up.
static void DrawSphereOutline3d(const Body3dPiecePose *body, float line_width, ColourRgba line_colour)
{
    const float radius = body->half_extents.x;
    Basis3d axes = Quaternion_ToBasis(body->orientation);
    const Vector3d planes[3][2] = {{axes.basis_u, axes.basis_v}, {axes.basis_v, axes.basis_w}, {axes.basis_w, axes.basis_u}};
    for (int p = 0; p < 3; p++)
    {
        for (int s = 0; s < SPHERE_SEGMENTS; s++)
        {
            float a0 = (2.0f * PI) * (float)s / (float)SPHERE_SEGMENTS;
            float a1 = (2.0f * PI) * (float)(s + 1) / (float)SPHERE_SEGMENTS;
            Vector3d p0 = VectorSum_3d(VectorScale_3d(planes[p][0], cosf(a0) * radius), VectorScale_3d(planes[p][1], sinf(a0) * radius));
            Vector3d p1 = VectorSum_3d(VectorScale_3d(planes[p][0], cosf(a1) * radius), VectorScale_3d(planes[p][1], sinf(a1) * radius));
            Gfx3d_DrawLine(VectorSum_3d(body->position, p0), VectorSum_3d(body->position, p1), line_width, line_colour);
        }
    }
}

// A placed convex piece's edges (every edge of its solid), as a prism's outline.
static void DrawConvexOutline3d(const Body3dPiecePose *pose, float line_width, ColourRgba line_colour)
{
    Vector3d corners[2 * BODY3D_MAX_HULL_POINTS];
    Body3d_PoseCorners(pose, corners);
    for (int e = 0; e < pose->convex->edge_count; e++)
    {
        Gfx3d_DrawLine(corners[pose->convex->edge_v0[e]], corners[pose->convex->edge_v1[e]], line_width, line_colour);
    }
}

// A convex piece `pose` of `body` as its solid: each face a fan of triangles with its own flat normal, painted by the
// body's MATERIAL TOP slot as a ball is (a convex solid has no caps and walls to tell apart): the slot's colour, or
// its texture laid flat across each face (one texture square per world unit along the face's own two directions),
// else the fill colour. Its edges are outlined in `line_colour`.
static void DrawConvexBody3d(const Body3d *body, const Body3dPiecePose *pose, float line_width, ColourRgba line_colour)
{
    const Body3dConvex *convex = pose->convex;
    const MaterialComponent *material = (body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetMaterial(body->id) : NULL;
    const SurfacePaint paint =
        PaintForSlot(WorldRenderer_LookSlotForSurface(material, MATERIAL_SURFACE_TOP, 0), body->fill_colour);
    const Basis3d axes = Quaternion_ToBasis(pose->orientation);
    Vector3d corners[2 * BODY3D_MAX_HULL_POINTS];
    Body3d_PoseCorners(pose, corners);
    for (int f = 0; f < convex->face_count; f++)
    {
        const Vector3d normal = Basis3d_MultiplyVector(axes, Body3d_ConvexFaceNormal(convex, f));
        // The face's own two directions, for its texture: u across it (square to the normal), v = normal x u.
        const Vector3d helper = (fabsf(normal.z) < 0.9f) ? (Vector3d){0.0f, 0.0f, 1.0f} : (Vector3d){1.0f, 0.0f, 0.0f};
        const Vector3d u = VectorNormalize_3d(VectorCross_3d(helper, normal));
        const Vector3d v = VectorCross_3d(normal, u);
        const int first = convex->face_first[f];
        const int count = convex->face_first[f + 1] - first;
        Gfx3dVertex fan[BODY3D_MAX_CONVEX_POINTS];
        for (int k = 0; k < count; k++)
        {
            const Vector3d p = corners[convex->face_index[first + k]];
            fan[k] = (Gfx3dVertex){p, normal, paint.colour, {VectorDot_3d(p, u), VectorDot_3d(p, v)}};
        }
        for (int k = 1; k + 1 < count; k++)
        {
            Gfx3d_DrawTriangle(paint.texture, &fan[0], &fan[k], &fan[k + 1]);
        }
    }
    DrawConvexOutline3d(pose, line_width, line_colour);
}

// The selection outline colour and width, as the 2D view's selection highlight (world_renderer.c).
static const ColourRgba body_selection_colour = {64, 224, 255, 255};
#define BODY3D_SELECTED_LINE_WIDTH_PX 2.5f

// One piece's outline by its shape (a sphere's rings, a convex solid's edges, a prism's edges).
static void DrawPieceOutline3d(const Body3dPiecePose *pose, float line_width, ColourRgba colour)
{
    if (pose->shape == BODY3D_SHAPE_SPHERE)
    {
        DrawSphereOutline3d(pose, line_width, colour);
    }
    else if (pose->shape == BODY3D_SHAPE_CONVEX)
    {
        DrawConvexOutline3d(pose, line_width, colour);
    }
    else
    {
        DrawPrismOutline3d(pose, line_width, colour);
    }
}

// Colour `a` multiplied by colour `b`, channel by channel (white leaves the other as it is).
static ColourRgba MultiplyColours(ColourRgba a, ColourRgba b)
{
    return (ColourRgba){(unsigned char)((a.r * b.r) / 255), (unsigned char)((a.g * b.g) / 255),
                        (unsigned char)((a.b * b.b) / 255), (unsigned char)((a.a * b.a) / 255)};
}

// A body drawn as its render mesh (MeshComponent) in place of its shape: every triangle of `loaded` posed by its
// segment in the component's clip (RenderMesh_Pose), turned from the file's axes into the body's, scaled and offset by
// the component, then placed with the body's orientation and position. Each part is drawn in its material's texture (or none) and colour, times the component's tint, lit by the
// current lighting. Normals are scaled by the inverse of the scale (the rule that keeps them square to a surface that
// is stretched unevenly) before they are turned and made unit length again.
static void DrawMeshBody3d(const Body3d *body, const MeshComponent *mesh, const RenderMesh *loaded)
{
    const Basis3d axes = Quaternion_ToBasis(body->orientation);
    const Vector3d scale = mesh->scale;
    // Its segments' pose in the current clip (all at rest without one), in the file's axes.
    MeshSegmentPose poses[MESH_MAX_SEGMENTS];
    RenderMesh_Pose(loaded, mesh->clip, mesh->time, poses);
    for (int p = 0; p < loaded->part_count; p++)
    {
        const MeshPart *part = &loaded->parts[p];
        const ColourRgba colour = MultiplyColours(part->colour, mesh->tint);
        const MeshSegmentPose *pose = &poses[part->segment];
        for (int v = part->first_vertex; v + 2 < part->first_vertex + part->vertex_count; v += 3)
        {
            Gfx3dVertex corners[3];
            for (int k = 0; k < 3; k++)
            {
                const MeshVertex *source = &loaded->vertices[v + k];
                // The segment's pose first (file axes: turned about its pivot, moved, then its parents'), then into the
                // body-local point: the file's axes turned to the body's, scaled, then offset.
                Vector3d posed = VectorSum_3d(Quaternion_RotateVector(pose->rotation, source->position), pose->translation);
                Vector3d local = MeshComponent_FileToBody(mesh, posed);
                local = (Vector3d){(local.x * scale.x) + mesh->offset.x, (local.y * scale.y) + mesh->offset.y,
                                   (local.z * scale.z) + mesh->offset.z};
                Vector3d normal = MeshComponent_FileToBody(mesh, Quaternion_RotateVector(pose->rotation, source->normal));
                normal = (Vector3d){normal.x / scale.x, normal.y / scale.y, normal.z / scale.z};
                // Into the world: the body's own axes (columns of its rotation) times the local coordinates.
                Vector3d world_point = VectorSum_3d(body->position, Basis3d_MultiplyVector(axes, local));
                Vector3d world_normal = VectorNormalize_3d(Basis3d_MultiplyVector(axes, normal));
                corners[k] = (Gfx3dVertex){world_point, world_normal, colour, source->uv};
            }
            Gfx3d_DrawTriangle(part->texture, &corners[0], &corners[1], &corners[2]);
        }
    }
}

// A matter body drawn from its cells (MatterGrid): its exposed surface (interior faces are never emitted) as merged
// quads in the body's fill colour, lit by the current lighting. Each corner is a point in the body's axes (grid origin
// plus the corner's cell position times the cell size) placed with the body's orientation (`axes`, its rotation) and
// position, in order round the rectangle, and the normal is turned by the orientation. Shared by the body's drawing
// (quads) and the cells gizmo (single faces).
// The face's corners in turn, as (u, v) offsets on the face's two in-plane axes (scaled by a quad's size in cells).
static const int kMatterCornerU[4] = {0, 1, 1, 0};
static const int kMatterCornerV[4] = {0, 0, 1, 1};
// The corners of a rectangle of exposed faces looking along `direction`, starting at `cell` and spanning size_u x size_v
// cells on the direction's in-plane axes (one cell face for 1 x 1, a merged MatterQuad otherwise). See MatterFaceCorners.
static void MatterRectCorners(Vector3d position, const MatterGrid *grid, const Basis3d *axes, int direction,
                              const int cell[3], int size_u, int size_v, Vector3d out_corners[4], Vector3d *out_normal)
{
    const int *corner_u = kMatterCornerU;
    const int *corner_v = kMatterCornerV;
    // Direction d faces along axis d / 2 (0 x, 1 y, 2 z), positive when d is even; u and v are the other two axes.
    const int axis = direction / 2;
    const float sign = (direction % 2 == 0) ? 1.0f : -1.0f;
    const int axis_u = (axis + 1) % 3;
    const int axis_v = (axis + 2) % 3;
    const float origin[3] = {grid->origin.x, grid->origin.y, grid->origin.z};
    // The normal in the body's axes, then in the world's.
    float local_normal[3] = {0.0f, 0.0f, 0.0f};
    local_normal[axis] = sign;
    *out_normal = Basis3d_MultiplyVector(*axes, (Vector3d){local_normal[0], local_normal[1], local_normal[2]});
    for (int k = 0; k < 4; k++)
    {
        // The corner in cell units: on the face's plane along its axis, at the quad's corner along the others.
        float point[3];
        point[axis] = (float)cell[axis] + (sign > 0.0f ? 1.0f : 0.0f);
        point[axis_u] = (float)(cell[axis_u] + (corner_u[k] * size_u));
        point[axis_v] = (float)(cell[axis_v] + (corner_v[k] * size_v));
        const Vector3d local = {origin[0] + (point[0] * grid->cell_size), origin[1] + (point[1] * grid->cell_size),
                                origin[2] + (point[2] * grid->cell_size)};
        out_corners[k] = VectorSum_3d(position, Basis3d_MultiplyVector(*axes, local));
    }
}
// The four corners of one exposed cell face (a 1 x 1 rectangle), for the cells gizmo.
static void MatterFaceCorners(const Body3d *body, const MatterGrid *grid, const Basis3d *axes, const MatterFace *face,
                              Vector3d out_corners[4], Vector3d *out_normal)
{
    const int cell[3] = {face->x, face->y, face->z};
    MatterRectCorners(body->position, grid, axes, face->direction, cell, 1, 1, out_corners, out_normal);
}
// The body is drawn from the grid's merged quads (MatterGrid_UpdateQuads remeshes only the chunks changed since the last
// frame), each two triangles, one material at a time so each material's look (MatterLook: texture, colour, variety) is
// set once. The texture coordinates are the quad's cell coordinates on its two in-plane axes (a quad from cell 37 three
// cells wide runs 37 .. 40), so a one-cell texture repeats once per cell and the shader can tell the cells apart for the
// variety. A look without a colour (alpha 0) uses the body's fill colour.
static void DrawMatterBody3d(const Body3d *body, MatterGrid *grid)
{
    const MatterComponent *matter = EntityRegistry_GetMatter(body->id);
    MatterGrid_UpdateQuads(grid);
    const Basis3d axes = Quaternion_ToBasis(body->orientation);
    const int chunk_count = MatterGrid_ChunkCount(grid);
    const int material_count = matter ? matter->palette.count : 1;
    for (int material = 1; material <= material_count; material++)
    {
        const MatterLook *look = matter ? MatterPalette_Look(&matter->palette, material) : NULL;
        const TextureId texture = look ? look->texture_id : INVALID_TEXTURE_ID;
        const ColourRgba colour = (look && look->colour.a > 0) ? look->colour : body->fill_colour;
        TextureRegistry_EnableMipmaps(texture); // Once per texture: a far surface of tiny cells does not shimmer
        Gfx3d_SetCellVariety(look ? look->variety : 0.0f);
        for (int c = 0; c < chunk_count; c++)
        {
            int quad_count = 0;
            const MatterQuad *quads = MatterGrid_ChunkQuads(grid, c, &quad_count);
            for (int q = 0; q < quad_count; q++)
            {
                const MatterQuad *quad = &quads[q];
                // A material past the palette (never in a valid grid) draws as material 1.
                const int own = (quad->material >= 1 && quad->material <= material_count) ? quad->material : 1;
                if (own != material)
                {
                    continue;
                }
                const int cell[3] = {quad->x, quad->y, quad->z};
                const int axis = quad->direction / 2;
                const int axis_u = (axis + 1) % 3, axis_v = (axis + 2) % 3;
                Vector3d points[4];
                Vector3d normal;
                MatterRectCorners(body->position, grid, &axes, quad->direction, cell, quad->size_u, quad->size_v, points,
                                  &normal);
                // A quad, split into two triangles.
                Gfx3dVertex corners[4];
                for (int k = 0; k < 4; k++)
                {
                    const Vector2d uv = {(float)(cell[axis_u] + (kMatterCornerU[k] * quad->size_u)),
                                         (float)(cell[axis_v] + (kMatterCornerV[k] * quad->size_v))};
                    corners[k] = (Gfx3dVertex){points[k], normal, colour, uv};
                }
                Gfx3d_DrawTriangle(texture, &corners[0], &corners[1], &corners[2]);
                Gfx3d_DrawTriangle(texture, &corners[0], &corners[2], &corners[3]);
            }
        }
    }
    Gfx3d_SetCellVariety(0.0f); // Whatever draws next is not matter
}
// A 3D world's volume (world/world3d.h): its merged quads (MatterGrid_UpdateQuads remeshes only the chunks changed since
// the last frame), each in the look of its material's tile (World3d_TileOfMaterial: its texture, once per cell as the
// texture coordinates run in cells, or its colour; the world's fill colour for a tile without one), with each cell's top
// edges in the grid line colour, as the blocks were drawn. Faces on the floor (a layer 0 quad looking down) are left
// out, as nothing can see them. Drawing a point light's atlas face, only the quads within the light's reach are drawn.
static void DrawWorldVolume3d(World *world)
{
    MatterGrid *grid = World3d_Volume(World_As3d(world));
    if (!grid || grid->solid_count == 0)
    {
        return;
    }
    MatterGrid_UpdateQuads(grid);
    const GridSpace2d *space = &world->grid_space;
    const Basis3d axes = {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}};
    for (int c = 0; c < MatterGrid_ChunkCount(grid); c++)
    {
        int quad_count = 0;
        const MatterQuad *quads = MatterGrid_ChunkQuads(grid, c, &quad_count);
        for (int q = 0; q < quad_count; q++)
        {
            const MatterQuad *quad = &quads[q];
            if (quad->direction == 5 && quad->z == 0)
            {
                continue; // On the floor, looking down
            }
            const int cell[3] = {quad->x, quad->y, quad->z};
            Vector3d points[4];
            Vector3d normal;
            MatterRectCorners(ZERO_VECTOR_3D, grid, &axes, quad->direction, cell, quad->size_u, quad->size_v, points,
                              &normal);
            Vector3d low = points[0], high = points[0];
            for (int k = 1; k < 4; k++)
            {
                low = VectorMin_3d(low, points[k]);
                high = VectorMax_3d(high, points[k]);
            }
            if (CasterBoundsMissFace(low, high))
            {
                continue;
            }
            const int tile = World3d_TileOfMaterial(quad->material);
            const TextureId texture = TilePalette_TextureForType(tile);
            const ColourRgba colour = (texture != INVALID_TEXTURE_ID) ? (ColourRgba){255, 255, 255, 255}
                                                                      : TilePalette_ColourForType(tile, space->colour_fill);
            const int axis = quad->direction / 2;
            const int axis_u = (axis + 1) % 3, axis_v = (axis + 2) % 3;
            Gfx3dVertex corners[4];
            for (int k = 0; k < 4; k++)
            {
                const Vector2d uv = {(float)(cell[axis_u] + (kMatterCornerU[k] * quad->size_u)),
                                     (float)(cell[axis_v] + (kMatterCornerV[k] * quad->size_v))};
                corners[k] = (Gfx3dVertex){points[k], normal, colour, uv};
            }
            Gfx3d_DrawTriangle(texture, &corners[0], &corners[1], &corners[2]);
            Gfx3d_DrawTriangle(texture, &corners[0], &corners[2], &corners[3]);
            if (quad->direction != 4)
            {
                continue;
            }
            // A top: each of its cells' edges, as a block's top edges were drawn.
            const float top = grid->origin.z + (float)(quad->z + 1);
            for (int v = 0; v < quad->size_v; v++)
            {
                for (int u = 0; u < quad->size_u; u++)
                {
                    // Direction 4 looks along z, so u is x and v is y.
                    const float x0 = grid->origin.x + (float)(quad->x + u);
                    const float y0 = grid->origin.y + (float)(quad->y + v);
                    DrawOutlineLoop((const Vector2d[4]){{x0, y0}, {x0 + 1.0f, y0}, {x0 + 1.0f, y0 + 1.0f}, {x0, y0 + 1.0f}},
                                    4, top, BODY3D_LINE_WIDTH_PX, space->colour_line);
                }
            }
        }
    }
}
static float BodyReach3d(const Body3d *body); // Defined with the sun's map code below
// An axis-aligned box from `low` to `high` in `colour` (lit by the light already set), drawing only the faces whose bit is
// set in `faces`: bit 2 * axis for the +axis face, bit 2 * axis + 1 for the -axis face (axis 0 x, 1 y, 2 z).
static void DrawLitBox3d(const float low[3], const float high[3], ColourRgba colour, unsigned int faces)
{
    for (int face = 0; face < 6; face++)
    {
        if (!(faces & (1u << face)))
        {
            continue;
        }
        const int axis = face / 2;
        const float sign = (face % 2 == 0) ? 1.0f : -1.0f;
        const int axis_u = (axis + 1) % 3;
        const int axis_v = (axis + 2) % 3;
        float normal_axis[3] = {0.0f, 0.0f, 0.0f};
        normal_axis[axis] = sign;
        const Vector3d normal = {normal_axis[0], normal_axis[1], normal_axis[2]};
        // The quad's corners in turn (a rectangle on the face's plane), then two triangles.
        static const int corner_u[4] = {0, 1, 1, 0};
        static const int corner_v[4] = {0, 0, 1, 1};
        Gfx3dVertex corners[4];
        for (int k = 0; k < 4; k++)
        {
            float point[3];
            point[axis] = (sign > 0.0f) ? high[axis] : low[axis];
            point[axis_u] = corner_u[k] ? high[axis_u] : low[axis_u];
            point[axis_v] = corner_v[k] ? high[axis_v] : low[axis_v];
            corners[k] = (Gfx3dVertex){{point[0], point[1], point[2]}, normal, colour, {0.0f, 0.0f}};
        }
        Gfx3d_DrawTriangle(INVALID_TEXTURE_ID, &corners[0], &corners[1], &corners[2]);
        Gfx3d_DrawTriangle(INVALID_TEXTURE_ID, &corners[0], &corners[2], &corners[3]);
    }
}
// The debris particles of a 3D world (matter knocked off destructible bodies): each a small axis-aligned cube in the body's
// fill colour, lit by `light`, fading out over the last part of its life (MatterDebris_Alpha). Particles cast no shadow, so
// a shadow pass draws none.
static void DrawMatterParticles3d(const MatterDebrisStore *matter, const SceneLight *light)
{
    if (!matter || matter->particle_count == 0 || Gfx3d_InShadowPass())
    {
        return;
    }
    Gfx3d_SetLight(light);
    for (int i = 0; i < matter->particle_count; i++)
    {
        const MatterParticle *particle = MatterDebris_ParticleAt(matter, i);
        ColourRgba colour = particle->colour;
        colour.a = (unsigned char)((float)colour.a * MatterDebris_Alpha(particle));
        const float h = particle->half_size;
        const float low[3] = {particle->position.x - h, particle->position.y - h, particle->position.z - h};
        const float high[3] = {particle->position.x + h, particle->position.y + h, particle->position.z + h};
        DrawLitBox3d(low, high, colour, 0x3Fu);
    }
}
// Draw one wet cell of a spill (FluidSpill_ForEachWet's visit; `context` is the world): a box in its fluid's colour from
// the cell's floor up to its fill, with its top when the cell above is dry and each side whose neighbour holds less.
static void DrawSpillCell3d(void *context, int x, int y, int z, float fill, int fluid_type)
{
    const World3d *world = (const World3d *)context;
    const MatterGrid *volume = World3d_Volume(world);
    const FluidType *type = FluidCatalogue_Get(fluid_type);
    if (!volume || !type)
    {
        return;
    }
    const float level = fminf(fill, 1.0f);
    unsigned int faces = (FluidSpill_Fill(world, x, y, z + 1, NULL) > 0.0f) ? 0u : (1u << 4);
    static const int sides[4][3] = {{1, 0, 0}, {-1, 0, 1}, {0, 1, 2}, {0, -1, 3}}; // dx, dy, face
    for (int k = 0; k < 4; k++)
    {
        if (FluidSpill_Fill(world, x + sides[k][0], y + sides[k][1], z, NULL) < level)
        {
            faces |= 1u << sides[k][2];
        }
    }
    const float low[3] = {volume->origin.x + (float)x, volume->origin.y + (float)y, volume->origin.z + (float)z};
    const float high[3] = {low[0] + 1.0f, low[1] + 1.0f, low[2] + level};
    DrawLitBox3d(low, high, type->colour, faces);
}
// The foot of body `body`: below its centre, at the bottom of its bounds as it stands (a pipe's end).
static Vector3d BodyFoot3d(const Body3d *body)
{
    Vector3d corners[8];
    Body3d_BoundsCorners(body, corners);
    float low = corners[0].z;
    for (int k = 1; k < 8; k++)
    {
        low = fminf(low, corners[k].z);
    }
    return (Vector3d){body->position.x, body->position.y, low};
}
// The pipes between a 3D world's containers (a FLUID's pipe_to, entities/fluid.h): a line from foot to foot, in the
// liquid's colour while its valve is open, grey when shut. Unlit; no shadow.
static void DrawPipes3d(const World3d *world)
{
    if (Gfx3d_InShadowPass())
    {
        return;
    }
    for (int i = 0; i < World3d_BodyCount(world); i++)
    {
        const Body3d *body = &World3d_Bodies(world)[i];
        const FluidComponent *fluid = (body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetFluid(body->id) : NULL;
        World3d *other_world = NULL;
        const Body3d *other = (fluid && fluid->pipe_area > 0.0f && fluid->pipe_to != INVALID_ENTITY_ID)
                                  ? World3d_GetBody(fluid->pipe_to, &other_world)
                                  : NULL;
        if (!other || other_world != world)
        {
            continue;
        }
        const FluidType *type = FluidCatalogue_Get(fluid->fluid_type);
        ColourRgba colour = (fluid->valve > 0.0f && type) ? type->colour : (ColourRgba){128, 128, 128, 255};
        colour.a = 255;
        Gfx3d_DrawLine(BodyFoot3d(body), BodyFoot3d(other), 4.0f, colour);
    }
}
// The liquid spilt in a 3D world (world/fluid_spill.h), lit by `light`, after the bodies (it is see-through). No shadow.
static void DrawSpills3d(const World3d *world, const SceneLight *light)
{
    if (!world->spills || Gfx3d_InShadowPass())
    {
        return;
    }
    Gfx3d_SetLight(light);
    FluidSpill_ForEachWet(world, DrawSpillCell3d, (void *)world);
}

// Every body of a 3D world, in the world's lighting; a selected one (in the selection set) is outlined in the
// selection colour.
static void DrawWorldBodies3d(const World3d *world3d, const SceneLight *light, Vector2d camera_right)
{
    const SceneLight *current = NULL; // The lighting last handed to gfx3d (it flushes on a change)
    SceneLight own = {0};
    SceneLight unlit = SceneLight_Unlit();
    for (int i = 0; i < World3d_BodyCount(world3d); i++)
    {
        const Body3d *body = &World3d_Bodies(world3d)[i];
        // Its lighting, as a 2D body's: an emissive body is unlit (its own colours), and one carrying a point light
        // is not lit by it (the light sits inside it).
        const SceneLight *body_light = light;
        if (body->emissive > 0.0f)
        {
            body_light = &unlit;
        }
        else if (body->id != INVALID_ENTITY_ID && EntityRegistry_GetLight(body->id))
        {
            own = SceneLight_WithoutPointLight(light, body->id);
            body_light = &own;
        }
        if (body_light != current || body_light == &own)
        {
            Gfx3d_SetLight(body_light);
            current = body_light;
        }
        // A hidden body (VISIBLE cleared) draws nothing, as a hidden 2D body; it still simulates and can be picked. Nor
        // does the played body while the camera is inside or right behind its head (play mode).
        if (!(body->flags.status_flags & ENTITY_STATUS_FLAG_VISIBLE) || PlayerSystem_HidesBody(body->id))
        {
            continue;
        }
        // Drawing a point light's atlas face: the light's own carrier and sensors (touch volumes, not solids) cast nothing,
        // and a body whose reach does not touch the face is skipped (BodyReach3d is its farthest point from its centre).
        if (s_filter.active &&
            (CasterSkipped(body->id) || body->sensor ||
             !PointShadow_SphereTouchesFace(s_filter.light, s_filter.radius, s_filter.face, body->position,
                                            BodyReach3d(body))))
        {
            continue;
        }
        // A sprite with a texture replaces the whole body, as it does a 2D body's.
        const SpriteComponent *sprite = (body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetSprite(body->id) : NULL;
        if (SpriteComponent_HasTexture(sprite))
        {
            if (!Gfx3d_InShadowPass()) // A sprite body casts no shadow into a shadow map
            {
                DrawBodySprite3d(body, sprite, camera_right);
            }
            continue;
        }
        // (Play mode shows the scene as the game does: no selection outlines.)
        bool selected = body->id != INVALID_ENTITY_ID && !PlayerSystem_IsActive() &&
                        SelectionSet_Contains((TargetRef){.kind = TARGET_KIND_ENTITY, .as.entity = body->id});
        // Its own outline width, as a 2D body's; a selected one is at least the selection width.
        float width = selected ? fmaxf(body->line_width, BODY3D_SELECTED_LINE_WIDTH_PX) : body->line_width;
        const ColourRgba body_colour = selected ? body_selection_colour : body->line_colour;
        // A render mesh replaces the pieces' look (the pieces still collide). Selected, the pieces it collides as are
        // outlined over it, so their fit to the mesh can be seen.
        const MeshComponent *mesh = (body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetMesh(body->id) : NULL;
        RenderMesh loaded;
        const bool meshed = MeshComponent_HasMesh(mesh) && MeshRegistry_Get(mesh->mesh_id, &loaded);
        if (meshed)
        {
            DrawMeshBody3d(body, mesh, &loaded);
        }
        // A matter body is drawn from its cells in the same way: they replace the pieces' look (the collider derived
        // from them), which are outlined over them when selected.
        const MatterComponent *matter = (body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(body->id) : NULL;
        MatterGrid *matter_grid = matter ? MatterGrid_Get(matter->grid) : NULL;
        if (matter_grid)
        {
            DrawMatterBody3d(body, matter_grid);
        }
        const bool replaced = meshed || matter_grid != NULL; // Its pieces are not drawn as solids
        // The piece being edited on its own (COLLIDER tab open), outlined in its own colour; -1 for none.
        const int active_piece = selected ? Body3dFields_ActivePiece(body) : -1;
        // Each piece: drawn as its solid (without a mesh or cells), or only its outline when the body is selected.
        // LOOK vs COLLIDER (world/collider_view.h): with a mesh or cells the pieces are only the collider, so a selected
        // body's piece outlines are in the collider colour; without, the pieces ARE the look, so their edges keep the
        // selection colour. Either way the piece being edited is in the bright collider colour.
        for (int p = 0; p < body->piece_count; p++)
        {
            const Body3dPiecePose pose = Body3d_PiecePose(body, p);
            // In the collider view's BOTH and COLLIDER modes every piece edge is the collider's, so it is green too (an
            // outline drawn over the solid's own edges, at the same depth, would lose the depth test to them).
            const ColourRgba colour = (p == active_piece)                              ? COLLIDER_ACTIVE_COLOUR
                                      : ((replaced && selected) || ColliderView_ShowsAll()) ? COLLIDER_COLOUR
                                                                                       : body_colour;
            const bool sphere = pose.shape == BODY3D_SHAPE_SPHERE;
            if (pose.shape == BODY3D_SHAPE_CONVEX)
            {
                if (!replaced)
                {
                    DrawConvexBody3d(body, &pose, width, colour); // Its edges come with it
                }
                else if (selected)
                {
                    DrawConvexOutline3d(&pose, width, colour);
                }
                continue;
            }
            if (!replaced && !sphere)
            {
                DrawPrismBody3d(body, &pose, width, colour); // Its edges come with it
                continue;
            }
            if (!replaced)
            {
                DrawSphereBody3d(body, &pose);
            }
            if (selected)
            {
                if (sphere)
                {
                    DrawSphereOutline3d(&pose, width, colour);
                }
                else
                {
                    DrawPrismOutline3d(&pose, width, colour);
                }
            }
        }
    }
    DrawMatterParticles3d(world3d->matter, light); // After the bodies, in the world's own lighting
    DrawSpills3d(world3d, light);                  // Its spilt liquid, see-through, after the bodies too
    DrawPipes3d(world3d);                          // The pipes between its containers
}

// ---- Object gizmos (the toolbar's axes, hull, AABB and collision toggles, entity_gizmos.h) ---------------------------

// Line widths (window pixels) of the gizmos: the outlines and the axis arrows.
#define GIZMO_LINE_WIDTH_PX 1.0f
#define GIZMO_AXIS_WIDTH_PX 2.0f

// An axis arrow's head: its length as a fraction of the arrow, and its barbs' spread.
#define GIZMO_ARROW_HEAD_FRACTION 0.2f

// An arrow from `from` to `to` whose head is at most `max_head` long (world-local units): the shaft and two barbs back
// from the tip, in the plane of the shaft and the world z axis (the world x axis for a shaft that runs along z). The
// head is a fifth of the arrow up to that cap, so a long arrow keeps a head of a readable size.
static void DrawGizmoArrowCapped3d(Vector3d from, Vector3d to, float max_head, ColourRgba colour)
{
    Gfx3d_DrawLine(from, to, GIZMO_AXIS_WIDTH_PX, colour);
    const Vector3d shaft = VectorDiff_3d(to, from);
    const float length = VectorMagnitude_3d(shaft);
    if (length < 1e-5f)
    {
        return;
    }
    const Vector3d direction = VectorScale_3d(shaft, 1.0f / length);
    const Vector3d reference = (fabsf(direction.z) > 0.9f) ? (Vector3d){1.0f, 0.0f, 0.0f} : (Vector3d){0.0f, 0.0f, 1.0f};
    // The barb direction: at right angles to the shaft, in the plane the reference spans with it.
    const Vector3d side = VectorNormalize_3d(VectorCross_3d(VectorCross_3d(direction, reference), direction));
    const float head = fminf(length * GIZMO_ARROW_HEAD_FRACTION, max_head);
    const Vector3d back = VectorDiff_3d(to, VectorScale_3d(direction, head));
    Gfx3d_DrawLine(to, VectorSum_3d(back, VectorScale_3d(side, head * 0.5f)), GIZMO_AXIS_WIDTH_PX, colour);
    Gfx3d_DrawLine(to, VectorDiff_3d(back, VectorScale_3d(side, head * 0.5f)), GIZMO_AXIS_WIDTH_PX, colour);
}

// An arrow from `from` to `to` with a head a fifth of its length (an object's axes).
static void DrawGizmoArrow3d(Vector3d from, Vector3d to, ColourRgba colour)
{
    DrawGizmoArrowCapped3d(from, to, INFINITY, colour);
}

// The longest head a world's axis arrow has (world-local units: half a cell).
#define WORLD_AXIS_HEAD_MAX 0.5f
// A nested world's axes, showing its extents: along x and y from the grid's first to its last cell line through the
// world's origin, and for a 3D world up z from the floor to its height (its layers), each with its head at the far end.
// The root world's axes are the universe axes, drawn with the universe grid.
static void DrawWorldAxes3d(const World *world)
{
    if (Universe_IsRootWorldId(world->universe, world->grid_space.object.id))
    {
        return;
    }
    const Space2d *space = &world->grid_space.space;
    const Vector2d low = space->grid_origin;
    const Vector2d high = {low.x + (float)space->columns, low.y + (float)space->rows};
    DrawGizmoArrowCapped3d((Vector3d){low.x, 0.0f, 0.0f}, (Vector3d){high.x, 0.0f, 0.0f}, WORLD_AXIS_HEAD_MAX,
                           COLOUR_GAME_AXIS_X_RGBA);
    DrawGizmoArrowCapped3d((Vector3d){0.0f, low.y, 0.0f}, (Vector3d){0.0f, high.y, 0.0f}, WORLD_AXIS_HEAD_MAX,
                           COLOUR_GAME_AXIS_Y_RGBA);
    const World3d *world_3d = World_AsConst3d(world);
    if (world_3d)
    {
        DrawGizmoArrowCapped3d(ZERO_VECTOR_3D, (Vector3d){0.0f, 0.0f, (float)world_3d->layers}, WORLD_AXIS_HEAD_MAX,
                               COLOUR_GAME_AXIS_Z_RGBA);
    }
}

// The twelve edges of the axis-aligned box `min` .. `max`.
static void DrawGizmoBox3d(Vector3d min, Vector3d max, ColourRgba colour)
{
    Vector3d c[8];
    for (int i = 0; i < 8; i++)
    {
        c[i] = (Vector3d){(i & 1) ? max.x : min.x, (i & 2) ? max.y : min.y, (i & 4) ? max.z : min.z};
    }
    // Corner i and corner i with one bit set differ along one axis: that pair is an edge (when the bit was clear).
    for (int i = 0; i < 8; i++)
    {
        for (int bit = 1; bit <= 4; bit <<= 1)
        {
            if (!(i & bit))
            {
                Gfx3d_DrawLine(c[i], c[i | bit], GIZMO_LINE_WIDTH_PX, colour);
            }
        }
    }
}

// The world-local axis-aligned bounds of every piece of a body (a sphere's radius round its centre, the rest by their corners).
static void BodyWorldBounds3d(const Body3d *body, Vector3d *out_min, Vector3d *out_max)
{
    Vector3d min = {1e30f, 1e30f, 1e30f};
    Vector3d max = {-1e30f, -1e30f, -1e30f};
    for (int p = 0; p < body->piece_count; p++)
    {
        const Body3dPiecePose pose = Body3d_PiecePose(body, p);
        Vector3d corners[2 * BODY3D_MAX_HULL_POINTS];
        int count = Body3d_PoseCorners(&pose, corners);
        if (pose.shape == BODY3D_SHAPE_SPHERE)
        {
            const float radius = pose.half_extents.x;
            corners[0] = VectorDiff_3d(pose.position, (Vector3d){radius, radius, radius});
            corners[1] = VectorSum_3d(pose.position, (Vector3d){radius, radius, radius});
            count = 2;
        }
        for (int i = 0; i < count; i++)
        {
            min = VectorMin_3d(min, corners[i]);
            max = VectorMax_3d(max, corners[i]);
        }
    }
    *out_min = min;
    *out_max = max;
}

// One 3D body's gizmos: its three axes from its centre (long as three quarters of its size along each, at least half a
// unit), the outline of every piece it collides as (its hull), and the box round it that is aligned with the world (its AABB).
static void DrawBodyGizmos3d(const Body3d *body)
{
    if (IsGizmoEnabled(GIZMO_AXES))
    {
        Vector3d local_min;
        Vector3d local_max;
        Body3d_LocalBounds(body, &local_min, &local_max);
        const Basis3d axes = Quaternion_ToBasis(body->orientation);
        const Vector3d size = VectorDiff_3d(local_max, local_min);
        DrawGizmoArrow3d(body->position,
                         VectorSum_3d(body->position, VectorScale_3d(axes.basis_u, fmaxf(size.x * 0.75f, 0.5f))),
                         COLOUR_GAME_AXIS_X_RGBA);
        DrawGizmoArrow3d(body->position,
                         VectorSum_3d(body->position, VectorScale_3d(axes.basis_v, fmaxf(size.y * 0.75f, 0.5f))),
                         COLOUR_GAME_AXIS_Y_RGBA);
        DrawGizmoArrow3d(body->position,
                         VectorSum_3d(body->position, VectorScale_3d(axes.basis_w, fmaxf(size.z * 0.75f, 0.5f))),
                         COLOUR_GAME_AXIS_Z_RGBA);
    }
    if (IsGizmoEnabled(GIZMO_HULL)) // The collider view (BOTH, COLLIDER): every body's pieces in the collider colour
    {
        for (int p = 0; p < body->piece_count; p++)
        {
            const Body3dPiecePose pose = Body3d_PiecePose(body, p);
            DrawPieceOutline3d(&pose, COLLIDER_LINE_WIDTH_PX, COLLIDER_COLOUR);
        }
    }
    if (IsGizmoEnabled(GIZMO_AABB))
    {
        Vector3d min;
        Vector3d max;
        BodyWorldBounds3d(body, &min, &max);
        DrawGizmoBox3d(min, max, game_default_palette.secondary);
    }
}

// One 2D object's gizmos in the 3D view: the same as the 2D view's, drawn flat at the object's height (axes from its
// anchor along its local axes, the convex hull of its footprint, its bounds rectangle).
static void DrawEntityGizmos3d(const Body2d *entity)
{
    const float z = entity->z + FLAT_BODY_LIFT;
    if (IsGizmoEnabled(GIZMO_AXES))
    {
        const Vector2d centre = entity->anchor_position;
        const float x_length = fmaxf(entity->bounds_size.x * 0.75f, 0.5f);
        const float y_length = fmaxf(entity->bounds_size.y * 0.75f, 0.5f);
        const Vector2d x_end = VectorSum_2d(centre, VectorScale_2d(entity->local_axis_x, x_length));
        const Vector2d y_end = VectorSum_2d(centre, VectorScale_2d(entity->local_axis_y, y_length));
        DrawGizmoArrow3d((Vector3d){centre.x, centre.y, z}, (Vector3d){x_end.x, x_end.y, z}, COLOUR_GAME_AXIS_X_RGBA);
        DrawGizmoArrow3d((Vector3d){centre.x, centre.y, z}, (Vector3d){y_end.x, y_end.y, z}, COLOUR_GAME_AXIS_Y_RGBA);
    }
    if (IsGizmoEnabled(GIZMO_HULL)) // The collider view (BOTH, COLLIDER): its collider pieces in the collider colour
    {
        Vector2d corners[COLLIDER2D_MAX_PIECE_POINTS];
        for (int piece = 0; piece < entity->collider.piece_count; piece++)
        {
            const int count = Collider2d_WorldPiece(entity, piece, corners, COLLIDER2D_MAX_PIECE_POINTS);
            if (count >= 2)
            {
                DrawOutlineLoop(corners, count, z, COLLIDER_LINE_WIDTH_PX, COLLIDER_COLOUR);
            }
        }
    }
    if (IsGizmoEnabled(GIZMO_AABB))
    {
        const Vector2d low = entity->bounds_origin;
        const Vector2d high = VectorSum_2d(low, entity->bounds_size);
        DrawOutlineLoop((const Vector2d[4]){{low.x, low.y}, {high.x, low.y}, {high.x, high.y}, {low.x, high.y}}, 4, z,
                        GIZMO_LINE_WIDTH_PX, game_default_palette.secondary);
    }
}


// The cells gizmo of one matter body (a body without a MatterComponent draws nothing): the outline of every exposed cell
// face (MatterGrid_Faces, cached by the grid until its cells change), so the body's cells show as a grid over its
// surface. An edge shared by two neighbouring faces is drawn by both, which only overlaps.
static void DrawMatterCellsGizmo3d(const Body3d *body)
{
    const MatterComponent *matter = EntityRegistry_GetMatter(body->id);
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid)
    {
        return;
    }
    int face_count = 0;
    const MatterFace *faces = MatterGrid_Faces(grid, &face_count);
    const Basis3d axes = Quaternion_ToBasis(body->orientation);
    for (int f = 0; f < face_count; f++)
    {
        Vector3d corners[4];
        Vector3d normal;
        MatterFaceCorners(body, grid, &axes, &faces[f], corners, &normal);
        // Coloured by the cell's material, so painted materials can be told apart.
        const ColourRgba colour =
            Gizmo_MatterCellColour(MatterGrid_MaterialAt(grid, faces[f].x, faces[f].y, faces[f].z));
        for (int k = 0; k < 4; k++)
        {
            Gfx3d_DrawLine(corners[k], corners[(k + 1) % 4], GIZMO_LINE_WIDTH_PX, colour);
        }
    }
}

// The collision markers of a world (2D or 3D): a cross at each touch that began and a line along its normal, fading as
// the marker ages (entity_gizmos.h).
static void DrawCollisionMarkers3d(const World *world)
{
    int marker_count = 0;
    const CollisionMarker *markers = Gizmo_CollisionMarkers(&marker_count);
    for (int i = 0; i < marker_count; i++)
    {
        if (markers[i].world_id != world->grid_space.object.id)
        {
            continue;
        }
        const ColourRgba colour = Gizmo_CollisionMarkerColour(&markers[i]);
        const Vector3d p = markers[i].point;
        Gfx3d_DrawLine(VectorSum_3d(p, (Vector3d){GIZMO_MARKER_ARM, 0.0f, 0.0f}),
                       VectorDiff_3d(p, (Vector3d){GIZMO_MARKER_ARM, 0.0f, 0.0f}), GIZMO_AXIS_WIDTH_PX, colour);
        Gfx3d_DrawLine(VectorSum_3d(p, (Vector3d){0.0f, GIZMO_MARKER_ARM, 0.0f}),
                       VectorDiff_3d(p, (Vector3d){0.0f, GIZMO_MARKER_ARM, 0.0f}), GIZMO_AXIS_WIDTH_PX, colour);
        Gfx3d_DrawLine(VectorSum_3d(p, (Vector3d){0.0f, 0.0f, GIZMO_MARKER_ARM}),
                       VectorDiff_3d(p, (Vector3d){0.0f, 0.0f, GIZMO_MARKER_ARM}), GIZMO_AXIS_WIDTH_PX, colour);
        Gfx3d_DrawLine(p, VectorSum_3d(p, VectorScale_3d(markers[i].normal, GIZMO_MARKER_NORMAL)), GIZMO_AXIS_WIDTH_PX,
                       colour);
    }
}
// Every object of a world and the gizmos the toolbar has on, in the 3D view (not in play mode, which shows the scene as
// the game does). The axes gizmo also draws a nested world's own axes, out to its extents. The cells gizmo outlines the cells of the SELECTED matter bodies only, so a scene of debris stays
// readable. Also the world's collision markers: a small cross and the contact normal at each recent touch, fading
// as the marker ages (entity_gizmos.h).
static void DrawWorldGizmos3d(World *world)
{
    if (PlayerSystem_HidesGizmos() || (!IsGizmoEnabled(GIZMO_AXES) && !IsGizmoEnabled(GIZMO_HULL) &&
                                    !IsGizmoEnabled(GIZMO_AABB) && !IsGizmoEnabled(GIZMO_COLLISIONS) &&
                                    !IsGizmoEnabled(GIZMO_CELLS)))
    {
        return;
    }
    if (IsGizmoEnabled(GIZMO_AXES))
    {
        DrawWorldAxes3d(world);
    }
    Body2d *entity;
    LArray_ForEach((LArray *)World_Entities2d(world), Body2d *, entity)
    {
        if (entity->status_flags & ENTITY_STATUS_FLAG_VISIBLE)
        {
            DrawEntityGizmos3d(entity);
        }
    }
    if (IsGizmoEnabled(GIZMO_COLLISIONS))
    {
        DrawCollisionMarkers3d(world); // Of a 2D world's touches too, drawn at their height
    }
    if (!World_As3d(world))
    {
        return;
    }
    for (int i = 0; i < World3d_BodyCount(World_As3d(world)); i++)
    {
        const Body3d *body = &World3d_Bodies(World_As3d(world))[i];
        DrawBodyGizmos3d(body);
        if (IsGizmoEnabled(GIZMO_CELLS) && body->id != INVALID_ENTITY_ID &&
            SelectionSet_Contains((TargetRef){.kind = TARGET_KIND_ENTITY, .as.entity = body->id}))
        {
            DrawMatterCellsGizmo3d(body);
        }
    }
}


// How far a launcher's aim arrow extends beyond the muzzle point, in world units (as the 2D view's).
#define LAUNCHER_AIM_ARROW_EXTENSION 0.2f
// The next-shot aim arrow of every SELECTED body of a world, 2D entity or 3D body, that holds a Launcher: from the body's
// position along the shot, ending just past the muzzle. The direction comes from the same resolvers as firing
// (Launcher_ResolveFireDirection / ...Body3d) with the same pointer (Launcher_UserPointer), so the arrow always matches
// the shot, elevation included. Not drawn in play mode unless the play profile keeps the gizmos.
static void DrawLauncherAimArrows3d(const World *world)
{
    if (PlayerSystem_HidesGizmos())
    {
        return;
    }
    // The user's pointer in this world: the same for every shooter in it, so resolved once.
    const LauncherPointer pointer = Launcher_UserPointer(world);
    Body2d *entity;
    LArray_ForEach((LArray *)World_Entities2d((World *)world), Body2d *, entity)
    {
        const LauncherComponent *launcher = EntityRegistry_GetLauncher(entity->id);
        Vector2d direction;
        if (!launcher || !(entity->status_flags & ENTITY_STATUS_FLAG_VISIBLE) ||
            !SelectionSet_Contains((TargetRef){.kind = TARGET_KIND_ENTITY, .as.entity = entity->id}) ||
            !Launcher_ResolveFireDirection(world, entity, launcher, pointer, &direction))
        {
            continue;
        }
        const float length = Launcher_MuzzleDistance(entity, launcher) + LAUNCHER_AIM_ARROW_EXTENSION;
        const Vector2d origin = Launcher_MuzzleOrigin(entity, launcher); // Where the shot starts: the arrow starts there
        const Vector3d from = {origin.x, origin.y, entity->z};
        DrawGizmoArrow3d(from, VectorSum_3d(from, (Vector3d){direction.x * length, direction.y * length, 0.0f}),
                         body_selection_colour);
    }
    const World3d *world3d = World_AsConst3d(world);
    for (int i = 0; world3d && i < World3d_BodyCount(world3d); i++)
    {
        const Body3d *body = &World3d_Bodies(world3d)[i];
        const LauncherComponent *launcher = (body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetLauncher(body->id) : NULL;
        Vector3d direction;
        if (!launcher || !(body->flags.status_flags & ENTITY_STATUS_FLAG_VISIBLE) ||
            !SelectionSet_Contains((TargetRef){.kind = TARGET_KIND_ENTITY, .as.entity = body->id}) ||
            !Launcher_ResolveFireDirectionBody3d(world3d, body, launcher, pointer, &direction))
        {
            continue;
        }
        const float length = Launcher_MuzzleDistanceBody3d(body, launcher) + LAUNCHER_AIM_ARROW_EXTENSION;
        const Vector3d origin = Launcher_MuzzleOriginBody3d(body, launcher); // Where the shot starts: the arrow starts there
        DrawGizmoArrow3d(origin, VectorSum_3d(origin, VectorScale_3d(direction, length)), body_selection_colour);
    }
}
// The lighting of a world in the 3D view: Lighting_ResolveForWorld with the cel shading effect's bands.
static SceneLight ResolveWorldLight3d(const Universe *universe, const World *world)
{
    SceneLight light = Lighting_ResolveForWorld(universe, world);
    light.shade_bands = PostFX_ActiveCelBands(); // Cel shading effect (0 = smooth)
    ColliderView_DimLight(&light);               // The collider view's COLLIDER mode draws looks dimmed
    return light;
}

// ---- The sun's shadow map -------------------------------------------------------------------------------------------

// This frame's sun shadow map, as UniverseRenderer3d_RenderSunShadow left it for the colour pass.
typedef struct SunShadowFrame
{
    bool valid;         // A map was rendered this frame (cleared at the start of every frame, so none goes stale)
    SunShadowFit fit;   // Its view: root space to the sun's clip space
    EntityId sun_world_id; // The world carrying the Sun that cast it (the Sun lighting the world under the camera focus)
} SunShadowFrame;

static SunShadowFrame s_sun;

// Whether `world` takes part in the sun's map: it is lit by the sun `sun_id` and is placed by translation plus a uniform
// scale (a rotated, mirrored or stretched world sees the sun in a different local direction, so it cannot share the
// map). Writes the scale. One test for casting and receiving, so a world never does one without the other.
static bool WorldSharesSunShadow(const Universe *universe, const World *world, EntityId sun_id, float *out_scale)
{
    if (Lighting_FindSunWorldId(universe, world) != sun_id)
    {
        return false;
    }
    const Matrix4x4 to_root = World_LocalToRootMatrix(world);
    return SunShadow_PlacementShares(&to_root, out_scale);
}

// Fills the colour pass's receiver for a world drawn with `local_to_root` (World3d_LocalToRootMatrix). False (no lookup)
// when no map was rendered or the world does not share it.
static bool ReceiverFor(const Universe *universe, const World *world, const Matrix4x4 *local_to_root,
                        Gfx3dSunShadow *out)
{
    float scale = 1.0f;
    if (!s_sun.valid || !WorldSharesSunShadow(universe, world, s_sun.sun_world_id, &scale))
    {
        return false;
    }
    out->local_to_sun = Matrix4x4_Multiply(s_sun.fit.root_to_clip, *local_to_root);
    out->depth_per_texel = s_sun.fit.texel_world / s_sun.fit.depth_range;
    // The wall offset is in the world's own units, so a scaled world pushes out by the same distance in root units.
    out->normal_offset = SUN_SHADOW_NORMAL_TEXELS * s_sun.fit.texel_world / scale;
    return true;
}

// One world: its placement, its lighting, then its ground with its shadows and grid lines (nested worlds; the root
// world's floor is drawn first, under everything), the shadows its airborne bodies drop, and its entities.
static void DrawWorld3d(Universe *universe, World *world, Matrix4x4 pixel_projection, bool draw_ground)
{
    const Matrix4x4 local_to_root = World_LocalToRootMatrix(world);
    Gfx3d_SetTransform(Matrix4x4_Multiply(pixel_projection, local_to_root));
    // The sun's shadow map falls on this world when it shares the map (it replaces the drop shadows below).
    Gfx3dSunShadow receiver;
    const bool receiving = ReceiverFor(universe, world, &local_to_root, &receiver);
    Gfx3d_SetSunShadow(receiving ? &receiver : NULL);
    Gfx3d_UsePointShadows(true); // Per world: a style switch above ended the pass, which cleared it
    SceneLight light = ResolveWorldLight3d(universe, world);
    if (draw_ground)
    {
        // The ground is lit like a roof: full brightness under the sun, darkened by the world's ambience.
        DrawLitGround3d(world, &light, DrawWorldGroundFn, world);
        DrawWorldGridLines3d(world);
    }
    if (!receiving)
    {
        DrawDropShadows3d(world); // The sun's own shadow is on the ground instead where the map reaches
    }
    DrawWorldEntities3d(world, &light, CameraRightInWorld(&universe->camera, world));
    const World2d *world_2d = World_AsConst2d(world);
    if (world_2d && world_2d->matter2d)
    {
        DrawMatterParticles3d(world_2d->matter2d, &light); // The debris of its 2D matter entities
    }
    if (World_As3d(world))
    {
        // A 3D world's blocks and bodies (its ground is drawn above like any world's).
        Gfx3d_SetLight(&light);
        DrawWorldBlocks3d(world);
        DrawWorldBodies3d(World_As3d(world), &light, CameraRightInWorld(&universe->camera, world));
    }
    DrawWorldGizmos3d(world); // The toolbar's axes, hull, AABB and collision markers, over everything of the world
    DrawLauncherAimArrows3d(world); // Selected launchers' next-shot arrows
}

// Per-world render styles in the 3D view. The post-process pass draws each run of worlds that share a style as one
// LAYER (PostFX_SelectWorldStyle, as the 2D view uses it): a layer is drawn into its own target and pasted onto the screen
// when the next begins, so its depth goes with it. Inside a layer the depth buffer sorts everything; between layers the
// later one is pasted over the earlier. So the worlds are drawn far to near: where two differently styled worlds overlap
// on screen, the nearer is pasted last and covers the farther, which is right unless their solids interleave.

// Switch the 3D pass to world style `style_id` (Universe_ResolveWorldStyle; WORLD_STYLE_INHERIT for the global style)
// when it is not `*current`: the pass is ended first, so what it holds is drawn into the closing layer, and begun again
// in the new one (Gfx3d_Begin takes the layer's own window-pixel transform). Its transform and light are set again by
// the next draw, as every world sets its own.
static void SelectWorldStyle3d(int *current, int style_id)
{
    if (style_id == *current)
    {
        return;
    }
    Gfx3d_End();
    PostFX_SelectWorldStyle(style_id);
    *current = style_id;
    Gfx3d_Begin();
}

// How far a world is from the camera, for drawing far to near: the clip-space w (the depth along the view) of the centre
// of its grid on its floor, through the camera's view-projection.
static float WorldViewDepth(const Universe *universe, const World *world)
{
    const Space2d *space = &world->grid_space.space;
    const Vector4d centre = {space->grid_origin.x + (0.5f * (float)space->columns),
                             space->grid_origin.y + (0.5f * (float)space->rows), 0.0f, 1.0f};
    const Matrix4x4 to_clip = Matrix4x4_Multiply(Camera_ViewProjection(&universe->camera), World_LocalToRootMatrix(world));
    return Matrix4x4_MultiplyVector(to_clip, centre).w;
}

// The worlds of `order` (Universe_GetDrawOrder: parents first) reordered far to near by the distance of each one's
// root-level ancestor, keeping each family's own parents-first order (a hosted world's floor lies on its parent's, at the
// same depth, and must be drawn after it). In place; a stable insertion sort (there are at most UNIVERSE_MAX_WORLDS).
static void SortWorldsFarToNear(const Universe *universe, EntityId *order, int count)
{
    float depth[UNIVERSE_MAX_WORLDS];
    for (int i = 0; i < count; i++)
    {
        // The root-level ancestor: climb while the parent is a nested world.
        EntityId top = order[i];
        EntityId parent = Universe_GetWorldParentId(universe, top);
        while (parent != INVALID_ENTITY_ID && !Universe_IsRootWorldId(universe, parent))
        {
            top = parent;
            parent = Universe_GetWorldParentId(universe, top);
        }
        const World *ancestor = Universe_GetWorldById((Universe *)universe, top);
        depth[i] = ancestor ? WorldViewDepth(universe, ancestor) : 0.0f;
    }
    for (int i = 1; i < count; i++)
    {
        const EntityId id = order[i];
        const float d = depth[i];
        int j = i - 1;
        while (j >= 0 && depth[j] < d) // Farther first; equal depths (one family) keep their order
        {
            order[j + 1] = order[j];
            depth[j + 1] = depth[j];
            j--;
        }
        order[j + 1] = id;
        depth[j + 1] = d;
    }
}

// Keep a body drawn in the 2D view out of that view's light map, as an extruded wall is (DrawExtrudedProfile): the
// shader has already lit it with its own world's darkness and point lights, and the light map, a screen-space pass with
// no depth, would otherwise darken it with whichever world's ground lies behind it on screen (a tall body standing in
// front of a darker world). Its outline on screen, the convex hull of its projected corners (a ball: three circles round
// it), is masked at brightness 1, or at its glow when it is emissive (as an emissive wall). Nothing when any point is
// behind the camera. One piece `pose` of `body` at a time, so a concave group of pieces masks its own shape.
static void MaskBodyFromLightMap(const Universe *universe, const World *world, const Body3d *body,
                                 const Body3dPiecePose *pose)
{
    // The piece's points, world-local: a box's or hull's corners, or three circles round a ball.
    Vector3d points[MAX_SHAPE_VERTICES];
    int count = Body3d_PoseCorners(pose, points);
    if (pose->shape == BODY3D_SHAPE_SPHERE)
    {
        const float radius = pose->half_extents.x;
        for (int circle = 0; circle < 3; circle++)
        {
            for (int i = 0; i < 16; i++)
            {
                const float angle = (2.0f * PI * (float)i) / 16.0f;
                const float a = radius * cosf(angle);
                const float b = radius * sinf(angle);
                const Vector3d offset = (circle == 0) ? (Vector3d){a, b, 0.0f}
                                        : (circle == 1) ? (Vector3d){a, 0.0f, b}
                                                        : (Vector3d){0.0f, a, b};
                points[count++] = VectorSum_3d(pose->position, offset);
            }
        }
    }
    if (count < 3)
    {
        return;
    }
    // Onto the window: world-local to root, then the camera's projection.
    const Matrix4x4 to_root = World_LocalToRootMatrix(world);
    Vector2d pixels[MAX_SHAPE_VERTICES];
    for (int i = 0; i < count; i++)
    {
        const Vector4d root = Matrix4x4_MultiplyVector(to_root, (Vector4d){points[i].x, points[i].y, points[i].z, 1.0f});
        bool in_front = false;
        pixels[i] = Camera_ProjectPoint3d(&universe->camera, (Vector3d){root.x, root.y, root.z},
                                          game_viewport.tunnel.source_to_dest_mtx, &in_front);
        if (!in_front)
        {
            return;
        }
    }
    Vector2d outline[MAX_SHAPE_VERTICES];
    const int outline_count = ConvexHull_2d(pixels, count, outline);
    // A mask takes at most LIGHT_MAP_MASK_MAX_POINTS points, so a longer outline is laid as a fan of convex pieces, each
    // the first point and a run of up to LIGHT_MAP_MASK_MAX_POINTS - 1 consecutive ones (sharing their end points).
    const float brightness = (body->emissive > 0.0f) ? body->emissive : 1.0f;
    for (int start = 1; start + 1 < outline_count; start += LIGHT_MAP_MASK_MAX_POINTS - 2)
    {
        Vector2d piece[LIGHT_MAP_MASK_MAX_POINTS];
        int piece_count = 0;
        piece[piece_count++] = outline[0];
        for (int i = start; i < outline_count && piece_count < LIGHT_MAP_MASK_MAX_POINTS; i++)
        {
            piece[piece_count++] = outline[i];
        }
        LightMap_AddMask(piece, piece_count, brightness);
    }
}

void UniverseRenderer3d_DrawBodies(Universe *universe)
{
    if (!universe)
    {
        return;
    }
    // Only start a pass when some visible 3D world needs it.
    bool any = false;
    for (int i = 0; i < universe->world_count && !any; i++)
    {
        any = universe->worlds[i].base.kind == WORLD_KIND_3D && Universe_IsWorldVisible(universe, &universe->worlds[i].base);
    }
    if (!any || !Gfx3d_Begin())
    {
        return;
    }
    Matrix4x4 pixel_projection = Camera_PixelProjection(&universe->camera, game_viewport.tunnel.source_to_dest_mtx);
    // Each 3D world's bodies in its own render style, as the 2D view draws its worlds (back to the global style after).
    int style = WORLD_STYLE_INHERIT;
    for (int i = 0; i < universe->world_count; i++)
    {
        World *world = &universe->worlds[i].base;
        if (!World_As3d(world) || !Universe_IsWorldVisible(universe, world))
        {
            continue;
        }
        SelectWorldStyle3d(&style, Universe_ResolveWorldStyle(universe, world));
        Gfx3d_SetTransform(Matrix4x4_Multiply(pixel_projection, World_LocalToRootMatrix(world)));
        SceneLight light = ResolveWorldLight3d(universe, world);
        light.sun_elevation = SCENE_SUN_OVERHEAD; // The 2D view has the flat sun and no sun shadows (never set here)
        Gfx3d_SetLight(&light);
        DrawWorldBlocks3d(world);
        DrawWorldBodies3d(World_As3d(world), &light, CameraRightInWorld(&universe->camera, world));
        // Lit by the shader already, so each drawn body is kept out of the light map (a sprite in its place is a flat
        // picture, lit by the light map as a 2D body's sprite is).
        for (int b = 0; b < World3d_BodyCount(World_As3d(world)); b++)
        {
            const Body3d *body = &World3d_Bodies(World_As3d(world))[b];
            const SpriteComponent *sprite = (body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetSprite(body->id) : NULL;
            if ((body->flags.status_flags & ENTITY_STATUS_FLAG_VISIBLE) && !SpriteComponent_HasTexture(sprite))
            {
                for (int p = 0; p < body->piece_count; p++)
                {
                    const Body3dPiecePose pose = Body3d_PiecePose(body, p);
                    MaskBodyFromLightMap(universe, world, body, &pose);
                }
            }
        }
    }
    SelectWorldStyle3d(&style, WORLD_STYLE_INHERIT);
    Gfx3d_End();
}

// The visible part of the universe on the ground: the camera's view box clipped to the universe's extent. False when
// they do not overlap.
static bool VisibleUniverseRect(const Universe *universe, CameraViewBox view, Vector2d *out_min, Vector2d *out_max)
{
    float half_w = universe->resolution.x * 0.5f;
    float half_h = universe->resolution.y * 0.5f;
    *out_min = (Vector2d){fmaxf(view.origin.x, -half_w), fmaxf(view.origin.y, -half_h)};
    *out_max = (Vector2d){fminf(view.origin.x + view.dimensions.x, half_w), fminf(view.origin.y + view.dimensions.y, half_h)};
    return out_min->x <= out_max->x && out_min->y <= out_max->y;
}

// The worlds that share the sun's map (WorldSharesSunShadow) among the root world and the visible nested ones, root first,
// with each one's uniform scale. Returns how many were written (capacity UNIVERSE_MAX_WORLDS + 1).
static int CollectSunShadowWorlds(Universe *universe, EntityId sun_id, World *out_worlds[UNIVERSE_MAX_WORLDS + 1],
                                  float out_scales[UNIVERSE_MAX_WORLDS + 1])
{
    int count = 0;
    float scale = 1.0f;
    if (WorldSharesSunShadow(universe, &universe->root_world.base, sun_id, &scale))
    {
        out_worlds[count] = &universe->root_world.base;
        out_scales[count++] = scale;
    }
    EntityId order[UNIVERSE_MAX_WORLDS];
    const int order_count = Universe_GetDrawOrder(universe, order, UNIVERSE_MAX_WORLDS);
    for (int i = 0; i < order_count; i++)
    {
        World *world = Universe_GetWorldById(universe, order[i]);
        if (world && Universe_IsWorldVisible(universe, world) && WorldSharesSunShadow(universe, world, sun_id, &scale))
        {
            out_worlds[count] = world;
            out_scales[count++] = scale;
        }
    }
    return count;
}

// The distance from a body's centre of mass to the farthest point of its shape in any orientation: the farthest corner of
// its local box, or (with a render mesh, which may reach further than the collision pieces it was fitted to) the mesh's
// farthest bounds corner scaled as DrawMeshBody3d scales it, widened by SUN_SHADOW_MESH_MARGIN (the clip may pose it a
// little outside its rest bounds). A body's top is at most its height plus this, however it is tipped.
static float BodyReach3d(const Body3d *body)
{
    Vector3d low;
    Vector3d high;
    Body3d_LocalBounds(body, &low, &high);
    const float x = fmaxf(fabsf(low.x), fabsf(high.x));
    const float y = fmaxf(fabsf(low.y), fabsf(high.y));
    const float z = fmaxf(fabsf(low.z), fabsf(high.z));
    float reach = sqrtf((x * x) + (y * y) + (z * z));
    const MeshComponent *mesh = (body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetMesh(body->id) : NULL;
    RenderMesh loaded;
    if (MeshComponent_HasMesh(mesh) && MeshRegistry_Get(mesh->mesh_id, &loaded))
    {
        for (int corner = 0; corner < 8; corner++)
        {
            const Vector3d file_corner = {(corner & 1) ? loaded.bounds_max.x : loaded.bounds_min.x,
                                          (corner & 2) ? loaded.bounds_max.y : loaded.bounds_min.y,
                                          (corner & 4) ? loaded.bounds_max.z : loaded.bounds_min.z};
            const Vector3d turned = MeshComponent_FileToBody(mesh, file_corner);
            const Vector3d local = {(turned.x * mesh->scale.x) + mesh->offset.x, (turned.y * mesh->scale.y) + mesh->offset.y,
                                    (turned.z * mesh->scale.z) + mesh->offset.z};
            reach = fmaxf(reach, SUN_SHADOW_MESH_MARGIN * VectorMagnitude_3d(local));
        }
    }
    return reach;
}

// Whether a world's floor casts a sun shadow: a 3D world lifted above the ground (its origin z, in root units, over
// SUN_SHADOW_MIN_HEIGHT) shades what lies under it, so the ground beneath a raised floor is dark and a body standing on
// it no longer throws a second shadow through it. A floor at or below the ground shades nothing (it would only fight the
// root floor that receives), as before.
static bool WorldFloorCastsSun(const World *world, float origin_z)
{
    return World_AsConst3d(world) && origin_z > SUN_SHADOW_MIN_HEIGHT;
}

// The tallest thing that casts a sun shadow in `world` (its own units): extruded entities at their tallest ring, airborne
// flat or sprite entities at their height, blocks and bodies as the caster pass draws them. 0 when nothing stands up.
static float WorldShadowHeight(World *world)
{
    float tallest = 0.0f;
    Body2d *entity;
    LArray_ForEach((LArray *)World_Entities2d(world), Body2d *, entity)
    {
        if (!(entity->status_flags & ENTITY_STATUS_FLAG_VISIBLE) || PlayerSystem_HidesBody(entity->id) ||
            entity->surface.surface_vectors.count < 3)
        {
            continue;
        }
        const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(entity->id);
        if (extrusion && !SpriteComponent_HasTexture(EntityRegistry_GetSprite(entity->id)))
        {
            ExtrusionRing rings[EXTRUSION_MAX_RINGS];
            const int ring_count = Extrusion_BuildRings(extrusion, rings, EXTRUSION_MAX_RINGS);
            for (int r = 0; r < ring_count; r++)
            {
                tallest = fmaxf(tallest, entity->z + rings[r].height);
            }
        }
        else if (entity->z > 0.0f)
        {
            tallest = fmaxf(tallest, entity->z + FLAT_BODY_LIFT);
        }
    }
    if (World_As3d(world))
    {
        tallest = fmaxf(tallest, World3d_VolumeTop(World_As3d(world))); // The volume's highest cell
        for (int i = 0; i < World3d_BodyCount(World_As3d(world)); i++)
        {
            const Body3d *body = &World3d_Bodies(World_As3d(world))[i];
            const SpriteComponent *sprite = (body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetSprite(body->id) : NULL;
            if (!(body->flags.status_flags & ENTITY_STATUS_FLAG_VISIBLE) || PlayerSystem_HidesBody(body->id) ||
                SpriteComponent_HasTexture(sprite))
            {
                continue; // Casts nothing (the same tests as the caster pass)
            }
            const float top = body->position.z + BodyReach3d(body);
            if (isfinite(top))
            {
                tallest = fmaxf(tallest, top);
            }
        }
    }
    return tallest;
}

void UniverseRenderer3d_RenderSunShadow(Universe *universe, CameraViewBox view)
{
    s_sun.valid = false; // Never leave a stale map in use (the 2D view and a skipped frame come here too)
    if (!universe || !universe->camera.view_3d)
    {
        return;
    }
    // The sun that casts the map is the one lighting the world under the camera's focus (the root world when the focus
    // is over none): its own sun, else the nearest ancestor's, as the lighting finds it. So a Sun added to a nested
    // world keeps its shadows while that world is in view. It needs a height above the limit and a heading to cast a
    // shadow. (The resolve without the cel bands: this runs before the post-process scene begins.)
    const EntityId focus_world_id = Universe_FindWorldAt(universe, universe->camera.source_focus_coords);
    World *focus_world = (focus_world_id != INVALID_ENTITY_ID) ? Universe_GetWorldById(universe, focus_world_id) : NULL;
    if (!focus_world)
    {
        focus_world = &universe->root_world.base;
    }
    const EntityId sun_id = Lighting_FindSunWorldId(universe, focus_world);
    if (sun_id == INVALID_ENTITY_ID)
    {
        return;
    }
    const SceneLight sun = Lighting_ResolveForWorld(universe, focus_world);
    if (sun.sun_elevation <= SUN_SHADOW_MIN_ELEVATION ||
        ((sun.toward_sun.x * sun.toward_sun.x) + (sun.toward_sun.y * sun.toward_sun.y)) < 1e-6f)
    {
        return;
    }
    // The root floor is drawn in root space as it stands, so the root world must sit at the origin unscaled.
    const Matrix4x4 root_placement = World_LocalToRootMatrix(&universe->root_world.base);
    float root_scale = 0.0f;
    if (!SunShadow_PlacementShares(&root_placement, &root_scale) || fabsf(root_scale - 1.0f) > 1e-4f ||
        fabsf(root_placement.col4.x) > 1e-4f || fabsf(root_placement.col4.y) > 1e-4f)
    {
        return;
    }
    // The ground that receives shadows: the visible universe, clipped to a square round the camera's focus.
    Vector2d min;
    Vector2d max;
    if (!VisibleUniverseRect(universe, view, &min, &max))
    {
        return;
    }
    const Vector2d focus = universe->camera.source_focus_coords;
    min = (Vector2d){fmaxf(min.x, focus.x - SUN_SHADOW_MAX_HALF_RANGE), fmaxf(min.y, focus.y - SUN_SHADOW_MAX_HALF_RANGE)};
    max = (Vector2d){fminf(max.x, focus.x + SUN_SHADOW_MAX_HALF_RANGE), fminf(max.y, focus.y + SUN_SHADOW_MAX_HALF_RANGE)};
    // The worlds that take part, the tallest solid among them in root units (a world's origin z plus its height times its
    // scale; a sunken world's tops may lie below the ground) and the lowest floor that receives shadows (a world's origin z).
    World *worlds[UNIVERSE_MAX_WORLDS + 1];
    float scales[UNIVERSE_MAX_WORLDS + 1];
    const int world_count = CollectSunShadowWorlds(universe, sun_id, worlds, scales);
    float tallest = -INFINITY;
    float lowest_floor = 0.0f;
    for (int i = 0; i < world_count; i++)
    {
        const float standing = WorldShadowHeight(worlds[i]) * scales[i];
        const float origin_z = World_LocalToRootMatrix(worlds[i]).col4.z;
        if (standing >= SUN_SHADOW_MIN_HEIGHT)
        {
            tallest = fmaxf(tallest, origin_z + standing);
        }
        if (WorldFloorCastsSun(worlds[i], origin_z))
        {
            tallest = fmaxf(tallest, origin_z); // The raised floor itself is a caster, so the map must reach it
        }
        lowest_floor = fminf(lowest_floor, origin_z);
    }
    // Nothing stands up: no map. (Tested on the raw height; the quantising would turn a sliver into a whole step.) The
    // fit needs a top above the ground, so a scene whose tops all lie below it (a sunken world) takes the smallest one.
    // The lowest floor rounds down to the same step, so it only moves the depth range.
    const float max_height = SunShadow_QuantiseHeight(fmaxf(tallest, 2.0f * SUN_SHADOW_MIN_HEIGHT));
    const float min_height = -SunShadow_QuantiseHeight(-lowest_floor);
    SunShadowFit fit;
    if (!isfinite(tallest) || max_height <= 0.0f ||
        !SunShadow_Fit(sun.toward_sun, sun.sun_elevation, min, max, min_height, max_height, &fit) ||
        !Gfx3d_BeginSunShadow())
    {
        return;
    }
    // The casters are the colour pass's own routines, so what casts is exactly what is drawn (hidden stays hidden, cut-out
    // textures are alpha-tested). The camera's right only matters to billboards, which cast nothing.
    const Vector2d no_camera_right = {1.0f, 0.0f};
    for (int i = 0; i < world_count; i++)
    {
        World *world = worlds[i];
        const Matrix4x4 local_to_root = World_LocalToRootMatrix(world);
        Gfx3d_SetTransform(Matrix4x4_Multiply(fit.root_to_clip, local_to_root));
        if (WorldFloorCastsSun(world, local_to_root.col4.z))
        {
            DrawWorldGround3d(world); // A raised floor shades the ground and worlds beneath it
        }
        DrawWorldEntities3d(world, &sun, no_camera_right);
        if (World_As3d(world))
        {
            DrawWorldBlocks3d(world);
            DrawWorldBodies3d(World_As3d(world), &sun, no_camera_right);
        }
    }
    Gfx3d_EndSunShadow();
    s_sun.fit = fit;
    s_sun.sun_world_id = sun_id;
    s_sun.valid = true;
}

// ---- The point lights' shadow maps ----------------------------------------------------------------------------------------

// A light that may get a map this frame: its world and its resolved data (the same Lighting_ResolveForWorld data the colour
// pass lights with), and its rank (smaller is chosen first).
typedef struct PointShadowCandidate
{
    World *world;
    ScenePointLight light;
    float rank; // Distance from the camera focus in root units, times POINT_SHADOW_KEEP_FACTOR when it had a map last frame
} PointShadowCandidate;

// The most candidates that can exist: every light slot of the root world and of every nested world.
#define POINT_SHADOW_MAX_CANDIDATES (SCENE_MAX_POINT_LIGHTS * (UNIVERSE_MAX_WORLDS + 1))

// The lights chosen last frame (the selection's memory, for its hysteresis), in rank order.
static EntityId s_point_mapped[POINT_SHADOW_MAX_LIGHTS];
static int s_point_mapped_count = 0;

// Whether the light `id` was among last frame's chosen ones.
static bool PointLightWasMapped(EntityId id)
{
    for (int i = 0; i < s_point_mapped_count; i++)
    {
        if (s_point_mapped[i] == id)
        {
            return true;
        }
    }
    return false;
}

// The largest axis scale of a placement: the longest of its three columns' x, y, z parts. An over-estimate of the scale
// for a non-uniformly scaled world, which is what a reach filter wants.
static float LargestAxisScale(const Matrix4x4 *m)
{
    const float x = sqrtf((m->col1.x * m->col1.x) + (m->col1.y * m->col1.y) + (m->col1.z * m->col1.z));
    const float y = sqrtf((m->col2.x * m->col2.x) + (m->col2.y * m->col2.y) + (m->col2.z * m->col2.z));
    const float z = sqrtf((m->col3.x * m->col3.x) + (m->col3.y * m->col3.y) + (m->col3.z * m->col3.z));
    return fmaxf(x, fmaxf(y, z));
}

// Add the point lights of `world` that can be mapped to `out` (at `*count`): finite, with a reach above the near plane, and
// reaching the visible ground rectangle min..max (root space). Each is ranked by its distance in root units from `eye`
// (the camera focus and its height), scaled by POINT_SHADOW_KEEP_FACTOR when it had a map last frame.
static void AddPointShadowCandidates(Universe *universe, World *world, Vector2d min, Vector2d max, Vector3d eye,
                                     PointShadowCandidate *out, int *count)
{
    const SceneLight lighting = Lighting_ResolveForWorld(universe, world);
    const Matrix4x4 to_root = World_LocalToRootMatrix(world);
    const float scale = LargestAxisScale(&to_root);
    for (int i = 0; i < lighting.point_count && i < SCENE_MAX_POINT_LIGHTS && *count < POINT_SHADOW_MAX_CANDIDATES; i++)
    {
        const ScenePointLight *point = &lighting.points[i];
        if (!isfinite(point->position.x) || !isfinite(point->position.y) || !isfinite(point->height) ||
            !isfinite(point->radius) || point->radius <= 4.0f * POINT_SHADOW_NEAR || point->entity_id == INVALID_ENTITY_ID)
        {
            continue;
        }
        const Vector4d root = Matrix4x4_MultiplyVector(to_root, (Vector4d){point->position.x, point->position.y,
                                                                           point->height, 1.0f});
        // Its reach (in root units, over-estimated for a stretched world) must touch the visible ground.
        const float reach = point->radius * scale;
        const float gap_x = fmaxf(fmaxf(min.x - root.x, root.x - max.x), 0.0f);
        const float gap_y = fmaxf(fmaxf(min.y - root.y, root.y - max.y), 0.0f);
        if ((gap_x * gap_x) + (gap_y * gap_y) > reach * reach)
        {
            continue;
        }
        const float dx = root.x - eye.x;
        const float dy = root.y - eye.y;
        const float dz = root.z - eye.z;
        float rank = sqrtf((dx * dx) + (dy * dy) + (dz * dz));
        if (PointLightWasMapped(point->entity_id))
        {
            rank *= POINT_SHADOW_KEEP_FACTOR; // A challenger must be clearly nearer to take a mapped light's place
        }
        out[(*count)++] = (PointShadowCandidate){world, *point, rank};
    }
}

// Whether candidate `a` is chosen before `b`: the smaller rank, a tie going to the lower entity id (a strict total order, so
// equal ranks never swap from frame to frame).
static bool PointCandidateBefore(const PointShadowCandidate *a, const PointShadowCandidate *b)
{
    return a->rank < b->rank || (a->rank == b->rank && a->light.entity_id < b->light.entity_id);
}

void UniverseRenderer3d_RenderPointShadows(Universe *universe, CameraViewBox view)
{
    Gfx3d_ClearPointShadows(); // Never leave a stale atlas in use (the 2D view and a skipped frame come here too)
    s_point_mapped_count = 0;  // Unless this frame chooses again, the selection's memory is empty
    Vector2d min;
    Vector2d max;
    if (!universe || !universe->camera.view_3d || !VisibleUniverseRect(universe, view, &min, &max))
    {
        return;
    }
    // The candidates: every point light of the root world and of each visible nested world.
    const Vector2d focus = universe->camera.source_focus_coords;
    const Vector3d eye = {focus.x, focus.y, universe->camera.focus_height};
    PointShadowCandidate candidates[POINT_SHADOW_MAX_CANDIDATES];
    int candidate_count = 0;
    AddPointShadowCandidates(universe, &universe->root_world.base, min, max, eye, candidates, &candidate_count);
    EntityId order[UNIVERSE_MAX_WORLDS];
    const int order_count = Universe_GetDrawOrder(universe, order, UNIVERSE_MAX_WORLDS);
    for (int i = 0; i < order_count; i++)
    {
        World *world = Universe_GetWorldById(universe, order[i]);
        if (world && Universe_IsWorldVisible(universe, world))
        {
            AddPointShadowCandidates(universe, world, min, max, eye, candidates, &candidate_count);
        }
    }
    if (candidate_count == 0)
    {
        return;
    }
    // Rank them (an insertion sort: at most a few dozen) and keep the first POINT_SHADOW_MAX_LIGHTS.
    for (int i = 1; i < candidate_count; i++)
    {
        const PointShadowCandidate moving = candidates[i];
        int j = i - 1;
        while (j >= 0 && PointCandidateBefore(&moving, &candidates[j]))
        {
            candidates[j + 1] = candidates[j];
            j--;
        }
        candidates[j + 1] = moving;
    }
    const int chosen_count = candidate_count < POINT_SHADOW_MAX_LIGHTS ? candidate_count : POINT_SHADOW_MAX_LIGHTS;
    for (int s = 0; s < chosen_count; s++)
    {
        s_point_mapped[s] = candidates[s].light.entity_id; // Remembered for next frame even if the atlas fails below
    }
    s_point_mapped_count = chosen_count;
    if (!Gfx3d_BeginPointShadows())
    {
        return; // Every light keeps today's look
    }
    // Each chosen light's six faces, drawn by the colour pass's own caster routines with the filter set to the face. The
    // camera's right only matters to billboards, which cast nothing; the lighting handed over is unused (a depth pass).
    const Vector2d no_camera_right = {1.0f, 0.0f};
    const SceneLight unlit = SceneLight_Unlit();
    EntityId slot_ids[POINT_SHADOW_MAX_LIGHTS];
    for (int s = 0; s < POINT_SHADOW_MAX_LIGHTS; s++)
    {
        slot_ids[s] = INVALID_ENTITY_ID;
    }
    for (int s = 0; s < chosen_count; s++)
    {
        const PointShadowCandidate *chosen = &candidates[s];
        World *world = chosen->world;
        const Vector3d light_position = {chosen->light.position.x, chosen->light.position.y, chosen->light.height};
        int triangles = 0;
        for (int face = 0; face < POINT_SHADOW_FACES; face++)
        {
            Matrix4x4 clip;
            if (!PointShadow_FaceClip(light_position, chosen->light.radius, face, &clip) ||
                !Gfx3d_BeginPointShadowFace(s, face, clip))
            {
                continue;
            }
            s_filter = (PointCasterFilter){true, light_position, chosen->light.radius, face, chosen->light.entity_id};
            DrawWorldEntities3d(world, &unlit, no_camera_right);
            if (World_As3d(world))
            {
                DrawWorldBlocks3d(world);
                DrawWorldBodies3d(World_As3d(world), &unlit, no_camera_right);
            }
            s_filter.active = false;
            triangles += Gfx3d_EndPointShadowFace();
        }
        // A light with nothing in its map is reported unmapped, so it keeps its floor-only shadow (the same picture).
        slot_ids[s] = triangles > 0 ? chosen->light.entity_id : INVALID_ENTITY_ID;
    }
    Gfx3d_EndPointShadows(slot_ids, chosen_count);
}

// The universe grid on the visible part of the universe (`min` .. `max`), in source space as the 2D view draws it: a
// line every `cell_size` in the grid line colour, and the x and y axes in their colours. Drawn without writing depth
// (by the caller), so the worlds' floors and solids drawn after paint over it, as in the 2D view.
static void DrawUniverseGrid3d(Vector2d min, Vector2d max, const UIWorldColours *colours, float cell_size)
{
    if (cell_size <= 0.0f)
    {
        return;
    }
    for (float x = floorf(min.x / cell_size) * cell_size; x <= max.x; x += cell_size)
    {
        Gfx3d_DrawLine((Vector3d){x, min.y, 0.0f}, (Vector3d){x, max.y, 0.0f}, UNIVERSE_GRID_LINE_WIDTH_PX,
                       colours->grid_line);
    }
    for (float y = floorf(min.y / cell_size) * cell_size; y <= max.y; y += cell_size)
    {
        Gfx3d_DrawLine((Vector3d){min.x, y, 0.0f}, (Vector3d){max.x, y, 0.0f}, UNIVERSE_GRID_LINE_WIDTH_PX,
                       colours->grid_line);
    }
    Gfx3d_DrawLine((Vector3d){min.x, 0.0f, 0.0f}, (Vector3d){max.x, 0.0f, 0.0f}, UNIVERSE_AXIS_WIDTH_PX, colours->axis_x);
    Gfx3d_DrawLine((Vector3d){0.0f, min.y, 0.0f}, (Vector3d){0.0f, max.y, 0.0f}, UNIVERSE_AXIS_WIDTH_PX, colours->axis_y);
}

void UniverseRenderer3d_DrawWorlds(Universe *universe, CameraViewBox view, const UIWorldColours *colours,
                                   float grid_cell_size)
{
    if (!universe || !Gfx3d_Begin())
    {
        return;
    }
    Matrix4x4 pixel_projection = Camera_PixelProjection(&universe->camera, game_viewport.tunnel.source_to_dest_mtx);

    // First, under everything: the root world's floor over the visible universe in the background colour, lit and
    // shadowed by the root world's lights, then the universe grid on it. Both are in source space (the root world's
    // frame) and write no depth, so the worlds' floors and solids drawn after paint over them, as in the 2D view.
    Vector2d min;
    Vector2d max;
    if (colours && VisibleUniverseRect(universe, view, &min, &max))
    {
        Gfx3d_SetTransform(pixel_projection);
        Gfx3d_SetDepthWrite(false);
        // The floor is in root space already (no local-to-root), so its receiver is the map's own view at scale 1; it
        // is a receiver whenever a map exists (the root world is what the sun was found for).
        Gfx3dSunShadow floor_receiver = {s_sun.fit.root_to_clip, s_sun.fit.texel_world / s_sun.fit.depth_range,
                                         SUN_SHADOW_NORMAL_TEXELS * s_sun.fit.texel_world};
        Gfx3d_SetSunShadow(s_sun.valid ? &floor_receiver : NULL);
        Gfx3d_UsePointShadows(true); // The root floor looks the lights' maps up like every other surface
        SceneLight root_light = ResolveWorldLight3d(universe, &universe->root_world.base);
        RootFloor floor = {min, max, colours->background};
        DrawLitGround3d(&universe->root_world.base, &root_light, DrawRootFloorFn, &floor);
        DrawUniverseGrid3d(min, max, colours, grid_cell_size);
        Gfx3d_SetDepthWrite(true);
    }

    // Nested worlds far to near (each family parents first), each in its own render style, then the root world's own
    // entities in the global style. Inside a style's layer the depth buffer sorts everything.
    EntityId order[UNIVERSE_MAX_WORLDS];
    int order_count = Universe_GetDrawOrder(universe, order, UNIVERSE_MAX_WORLDS);
    SortWorldsFarToNear(universe, order, order_count);
    int style = WORLD_STYLE_INHERIT; // The scene's layer is the global style's here
    for (int i = 0; i < order_count; i++)
    {
        World *world = Universe_GetWorldById(universe, order[i]);
        if (world && Universe_IsWorldVisible(universe, world))
        {
            SelectWorldStyle3d(&style, Universe_ResolveWorldStyle(universe, world));
            DrawWorld3d(universe, world, pixel_projection, true);
        }
    }
    SelectWorldStyle3d(&style, WORLD_STYLE_INHERIT);
    DrawWorld3d(universe, &universe->root_world.base, pixel_projection, false);
    Gfx3d_End();
}

// Labels are skipped when a cell is narrower than this on screen (the same limits as the 2D view).
#define GRID_LABEL_MIN_CELL_PX 40.0f

// Project a point of a world's ground (`local`, in the world's frame, on the ground plane) to window pixels through
// `local_to_root`. False when it is behind the camera.
static bool ProjectGroundPoint(const Universe *universe, Matrix4x4 local_to_root, Vector2d local, Vector2d *out_pixel)
{
    const Vector4d root = Matrix4x4_MultiplyVector(local_to_root, (Vector4d){local.x, local.y, 0.0f, 1.0f});
    bool in_front = false;
    *out_pixel = Camera_ProjectPoint3d(&universe->camera, (Vector3d){root.x, root.y, root.z},
                                       game_viewport.tunnel.source_to_dest_mtx, &in_front);
    return in_front;
}

// Whether a window pixel is inside the game viewport (labels outside it would bleed over the panels).
static bool PixelInGameViewport(Vector2d pixel)
{
    return pixel.x >= game_viewport.pixel_origin.x && pixel.x < game_viewport.pixel_end.x &&
           pixel.y >= game_viewport.pixel_origin.y && pixel.y < game_viewport.pixel_end.y;
}

// The on-screen size of one grid cell (the shorter of its two edges) when its corner at `local` is projected through
// `local_to_root`, with `step_x` and `step_y` the cell's edge vectors in the world's frame. 0 when off the camera's front.
static float ProjectedCellSizePx(const Universe *universe, Matrix4x4 local_to_root, Vector2d local, Vector2d step_x,
                                 Vector2d step_y)
{
    Vector2d p0;
    Vector2d px;
    Vector2d py;
    if (!ProjectGroundPoint(universe, local_to_root, local, &p0) ||
        !ProjectGroundPoint(universe, local_to_root, (Vector2d){local.x + step_x.x, local.y + step_x.y}, &px) ||
        !ProjectGroundPoint(universe, local_to_root, (Vector2d){local.x + step_y.x, local.y + step_y.y}, &py))
    {
        return 0.0f;
    }
    return fminf((float)VectorMagnitude_2d(VectorDiff_2d(px, p0)), (float)VectorMagnitude_2d(VectorDiff_2d(py, p0)));
}

// One nested world's cell labels on its ground (the world grid labels toggle, FULL grid mode only, as in the 2D view):
// the cell's index and lattice coordinates, anchored at the cell's top-left corner.
static void DrawWorldGridLabels3d(const Universe *universe, World *world)
{
    const Space2d *space = &world->grid_space.space;
    const Matrix4x4 local_to_root = World_LocalToRootMatrix(world);
    const float gox = space->grid_origin.x;
    const float goy = space->grid_origin.y;
    const ColourRgba text_colour = UIPalette_GetWorldColours(NULL).cell_fill;
    for (int row = 0; row < space->rows; row++)
    {
        for (int col = 0; col < space->columns; col++)
        {
            const int index = (row * space->columns) + col;
            Vector2d pixel;
            const Vector2d corner = {(float)col + gox, (float)row + goy};
            // Under perspective cells shrink with distance, so each cell's own on-screen size decides its label.
            if (!Cell_IsPresent(space, index) || !ProjectGroundPoint(universe, local_to_root, corner, &pixel) ||
                !PixelInGameViewport(pixel) ||
                ProjectedCellSizePx(universe, local_to_root, corner, (Vector2d){1.0f, 0.0f}, (Vector2d){0.0f, 1.0f}) <
                    GRID_LABEL_MIN_CELL_PX)
            {
                continue; // Carved out, off the screen, behind the camera or too small to read
            }
            Gfx2d_DrawText(TextFormat("%d(%d,%d)\nL(%d,%d)\n(%.0f,%.0f)\n", index, row, col, col + (int)gox,
                                    row + (int)goy, pixel.x, pixel.y),
                         (Vector2d){pixel.x + 2, pixel.y + 2}, 16, 1, text_colour);
        }
    }
}

// The universe grid's cell labels over the visible part of the universe (the universe grid labels toggle), as the 2D
// view draws them: the cell's index and its source-space corner, at the cell's top-left corner.
static void DrawUniverseGridLabels3d(const Universe *universe, CameraViewBox view, const UIWorldColours *colours,
                                     float cell_size)
{
// Draw one name centred just above the world-local point `top` of a world placed by `local_to_root`, when that point is
// in front of the camera and in the game viewport: the text over a dark shadow, so it reads on any ground.
static void DrawNameAt(const Universe *universe, Matrix4x4 local_to_root, Vector3d top, const char *text)
{
    const Vector4d root = Matrix4x4_MultiplyVector(local_to_root, (Vector4d){top.x, top.y, top.z, 1.0f});
    bool in_front = false;
    const Vector2d pixel = Camera_ProjectPoint3d(&universe->camera, (Vector3d){root.x, root.y, root.z},
                                                 game_viewport.tunnel.source_to_dest_mtx, &in_front);
    if (!in_front || !PixelInGameViewport(pixel))
    {
        return;
    }
    // The default font's glyphs are about 0.6 of the size wide: centre on that, a line above the point.
    const float size = 16.0f;
    const Vector2d at = {pixel.x - (0.3f * size * (float)strlen(text)), pixel.y - (1.5f * size)};
    Gfx2d_DrawText(text, (Vector2d){at.x + 1.0f, at.y + 1.0f}, size, 1, (ColourRgba){0, 0, 0, 200});
    Gfx2d_DrawText(text, at, size, 1, (ColourRgba){255, 255, 255, 255});
}
void UniverseRenderer3d_DrawNames(Universe *universe)
{
    if (!universe || !IsDebugEnabled(DEBUG_ENTITY_NAMES))
    {
        return;
    }
    EntityId order[UNIVERSE_MAX_WORLDS];
    const int order_count = Universe_GetDrawOrder(universe, order, UNIVERSE_MAX_WORLDS);
    for (int i = 0; i < order_count; i++)
    {
        World *world = Universe_GetWorldById(universe, order[i]);
        if (!world || !Universe_IsWorldVisible(universe, world))
        {
            continue;
        }
        const Matrix4x4 local_to_root = World_LocalToRootMatrix(world);
        World3d *world_3d = World_As3d(world);
        World2d *world_2d = World_As2d(world);
        // A 3D body's name sits over the top of its bounds; a 2D body's over its anchor, at its base height (z).
        for (int b = 0; world_3d && b < World3d_BodyCount(world_3d); b++)
        {
            const Body3d *body = &World3d_Bodies(world_3d)[b];
            const LabelComponent *label = EntityRegistry_GetLabel(body->id);
            if (!label)
            {
                continue;
            }
            Vector3d corners[8];
            Body3d_BoundsCorners(body, corners);
            float top = corners[0].z;
            for (int k = 1; k < 8; k++)
            {
                top = fmaxf(top, corners[k].z);
            }
            DrawNameAt(universe, local_to_root, (Vector3d){body->position.x, body->position.y, top}, label->text);
        }
        for (int b = 0; world_2d && b < (int)world_2d->bodies.count; b++)
        {
            const Body2d *body = (const Body2d *)LArray_Get(&world_2d->bodies, b);
            const LabelComponent *label = body ? EntityRegistry_GetLabel(body->id) : NULL;
            if (label)
            {
                DrawNameAt(universe, local_to_root, (Vector3d){body->anchor_position.x, body->anchor_position.y, body->z},
                           label->text);
            }
        }
    }
}
    Vector2d min;
    Vector2d max;
    if (cell_size <= 0.0f || !VisibleUniverseRect(universe, view, &min, &max))
    {
        return;
    }
    const float half_w = universe->resolution.x * 0.5f;
    const float half_h = universe->resolution.y * 0.5f;
    const int cells_x = (int)((universe->resolution.x / cell_size) + 0.5f);
    const ColourRgba text_colour = {colours->cell_fill.r, colours->cell_fill.g, colours->cell_fill.b, 220};
    for (float y = floorf(min.y / cell_size) * cell_size; y < max.y; y += cell_size)
    {
        for (float x = floorf(min.x / cell_size) * cell_size; x < max.x; x += cell_size)
        {
            Vector2d pixel;
            if (!ProjectGroundPoint(universe, (Matrix4x4)IDENTITY_MATRIX_4x4, (Vector2d){x, y}, &pixel) ||
                !PixelInGameViewport(pixel) ||
                ProjectedCellSizePx(universe, (Matrix4x4)IDENTITY_MATRIX_4x4, (Vector2d){x, y},
                                    (Vector2d){cell_size, 0.0f}, (Vector2d){0.0f, cell_size}) < GRID_LABEL_MIN_CELL_PX)
            {
                continue;
            }
            const int index = ((int)floorf((y + half_h) / cell_size) * cells_x) + (int)floorf((x + half_w) / cell_size);
            Gfx2d_DrawText(TextFormat("%d\n(%.0f,%.0f)", index, x, y), (Vector2d){pixel.x + 2, pixel.y + 2}, 18, 1,
                         text_colour);
        }
    }
}

void UniverseRenderer3d_DrawGridLabels(Universe *universe, CameraViewBox view, const UIWorldColours *colours,
                                       float grid_cell_size)
{
    if (!universe || !colours)
    {
        return;
    }
    if (IsDebugEnabled(DEBUG_UNIVERSE_GRID_LABELS))
    {
        DrawUniverseGridLabels3d(universe, view, colours, grid_cell_size);
    }
    if (world_grid_debug_labels_enabled && world_grid_mode == WORLD_GRID_MODE_FULL)
    {
        EntityId order[UNIVERSE_MAX_WORLDS];
        const int order_count = Universe_GetDrawOrder(universe, order, UNIVERSE_MAX_WORLDS);
        for (int i = 0; i < order_count; i++)
        {
            World *world = Universe_GetWorldById(universe, order[i]);
            if (world && Universe_IsWorldVisible(universe, world))
            {
                DrawWorldGridLabels3d(universe, world);
            }
        }
    }
}