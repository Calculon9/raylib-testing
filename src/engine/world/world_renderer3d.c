/**********************************************************************************************
*
WORLD RENDERER 3D MODULE (implementation)
*
The 3D view of the same 2D / 2.5D simulation (see world_renderer3d.h). Geometry is built here in world-local
coordinates with z up and handed to gfx3d.h; the GPU projects and depth-tests it, so no sorting or projection is done
here. The data read is exactly what the 2D renderer reads: footprints (Newtonoid_TransformVertices), heights (z and
the EXTRUSION's rings), fill colours, emissive, cells and their tile colours.
*
**********************************************************************************************/
#include "world/world_renderer3d.h"

#include <math.h>
#include "camera/camera.h"
#include "entities/entity_registry.h" // EntityRegistry_GetExtrusion / GetLight
#include "entities/entity_flags.h"    // ENTITY_STATUS_FLAG_VISIBLE
#include "entities/extrusion.h"
#include "entities/sprite.h"          // SpriteComponent (a sprite replaces the body)
#include "math/affine_space_ops.h"    // Basis_BuildFromRotationScale (the camera's screen-right direction)
#include "math/geometry.h"            // MAX_SHAPE_VERTICES, Polygon_Triangulate, Polygon_AreaCentroid
#include "system/gfx3d.h"
#include "system/post_process.h"      // PostFX_ActiveCelBands (cel shading)
#include "system/viewport_system.h"   // game_viewport
#include "world/lighting.h"
#include "world/world.h"
#include "world/world_renderer.h" // WorldRenderer_LookSlotForSurface / TopTextureCoords / FaceFromSlot (materials)

// A flat body is drawn this far (world-local units) above its height, so it is not hidden by the ground it lies on (the
// depth test passes only nearer surfaces). Far too small to see.
#define FLAT_BODY_LIFT 0.01f

// A world's local-to-root placement as a 4x4: its 2D affine matrix for x and y, and heights scaled by the length of its
// x axis (one local unit of height spans as many root units as one local unit across, as ResolveWorldHeightColumn
// scales the 2D view's heights).
static Matrix4x4 WorldModelMatrix(const World2d *world)
{
    const Matrix3x3 *m = &world->tunnel.source_to_dest_mtx;
    float height_scale = sqrtf((m->col1.x * m->col1.x) + (m->col1.y * m->col1.y));
    return (Matrix4x4){(Vector4d){m->col1.x, m->col1.y, 0.0f, 0.0f}, (Vector4d){m->col2.x, m->col2.y, 0.0f, 0.0f},
                       (Vector4d){0.0f, 0.0f, height_scale, 0.0f}, (Vector4d){m->col3.x, m->col3.y, 0.0f, 1.0f}};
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

// A nested world's ground: its present cells as flat tiles in their tile colours (the world's fill colour for plain
// cells), each row's runs of equal colour merged into one quad, as the 2D view's ground fill does; a cell whose tile type
// has a texture is its own quad with the texture, untinted, and breaks the run.
static void DrawWorldGround3d(World2d *world)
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

// Draw one run of equal edges from `from` to `to` (world-local, on the ground).
static void DrawGridRun(GridEdge edge, Vector2d from, Vector2d to, ColourRgba colour)
{
    if (edge != GRID_EDGE_NONE)
    {
        Gfx3d_DrawLine((Vector3d){from.x, from.y, 0.0f}, (Vector3d){to.x, to.y, 0.0f},
                       (edge == GRID_EDGE_BORDER) ? GRID_BORDER_WIDTH_PX : GRID_LINE_WIDTH_PX, colour);
    }
}

// A nested world's grid lines on its ground, in its line colour: a thin line between present cells and the bold border
// round the present cells (carved shapes included), each line's runs of equal edges merged into one line.
static void DrawWorldGridLines3d(World2d *world)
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
static void DrawEntityTop3d(const Newtonoid2d *entity, const MaterialComponent *material, const Vector2d *top, int count,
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

// A sprite in place of the body, as in the 2D view: centred on the anchor plus its offset in the entity's own axes.
// Flat, it lies on the ground at the body's height, turned with the body (u along its x axis, v along its y). Upright, it
// stands there as a billboard `size.x` wide and `size.y` tall, its feet on the ground, turned to face along the camera's
// view (`camera_right` is the screen's rightward direction in the world's local space), so it faces the screen however
// the camera orbits. It is lit like a surface facing the camera (upright) or the sky (flat).
static void DrawSprite3d(const Newtonoid2d *entity, const SpriteComponent *sprite, Vector2d camera_right)
{
    Vector2d centre = VectorSum_2d(entity->anchor_position,
                                   VectorSum_2d(VectorScale_2d(entity->local_axis_x, sprite->offset.x),
                                                VectorScale_2d(entity->local_axis_y, sprite->offset.y)));
    const ColourRgba tint = sprite->tint;
    const float z = entity->z;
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
    Vector2d half_x = VectorScale_2d(entity->local_axis_x, sprite->size.x * 0.5f);
    Vector2d half_y = VectorScale_2d(entity->local_axis_y, sprite->size.y * 0.5f);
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

// An extruded entity as a solid: each ring is the footprint scaled about its centre and lifted (from the body's own
// height `base`); each wall band joins two rings, with its normal pointing away from the solid's centre line, and the top
// ring (when it has any size) is the roof. The outline (when `line_width` > 0) is the bottom and top rings and the line up
// each real footprint corner through the rings (IsFootprintCorner), so a box shows its edges and a cylinder its rims.
static void DrawSolid(const Newtonoid2d *entity, const Vector2d *footprint, int count,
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
    for (int r = 0; r < ring_count; r++)
    {
        for (int i = 0; i < count; i++)
        {
            ring_points[r][i] = (Vector2d){centre.x + ((footprint[i].x - centre.x) * rings[r].scale),
                                           centre.y + ((footprint[i].y - centre.y) * rings[r].scale)};
        }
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
static void DrawWorldEntities3d(World2d *world, const SceneLight *world_light, Vector2d camera_right)
{
    const SceneLight *current = NULL; // The lighting last handed to gfx3d (it flushes on a change)
    SceneLight own = {0};
    SceneLight unlit = SceneLight_Unlit();
    Newtonoid2d *entity;
    LArray_ForEach(&world->objects, Newtonoid2d *, entity)
    {
        if (!(entity->status_flags & ENTITY_STATUS_FLAG_VISIBLE))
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
            DrawSprite3d(entity, sprite, camera_right);
            continue;
        }

        Vector2d footprint[MAX_SHAPE_VERTICES];
        Newtonoid_TransformVertices(entity, footprint, count);
        const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(entity->id);
        const MaterialComponent *material = EntityRegistry_GetMaterial(entity->id);
        if (extrusion)
        {
            DrawSolid(entity, footprint, count, extrusion, material, entity->z);
        }
        else
        {
            DrawEntityTop3d(entity, material, footprint, count, entity->z + FLAT_BODY_LIFT);
            DrawOutlineLoop(footprint, count, entity->z + FLAT_BODY_LIFT, entity->line_width, entity->line_colour);
        }
    }
}

// The screen's rightward direction in a world's local space (unit length), for upright sprites: the camera's view x axis
// in source space (the first row of its rotation), taken through the inverse of the world's local-to-root 2D matrix.
static Vector2d CameraRightInWorld(const Camera2d *camera, const World2d *world)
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

// One world: its placement, its lighting, then its ground (nested worlds) and its entities.
static void DrawWorld3d(Universe *universe, World2d *world, Matrix4x4 pixel_projection, bool draw_ground)
{
    Gfx3d_SetTransform(Matrix4x4_Multiply(pixel_projection, WorldModelMatrix(world)));
    SceneLight light = Lighting_ResolveForWorld(universe, world);
    light.shade_bands = PostFX_ActiveCelBands(); // Cel shading effect (0 = smooth)
    if (draw_ground)
    {
        // The ground is lit like a roof: full brightness under the sun, darkened by the world's ambience.
        Gfx3d_SetLight(&light);
        DrawWorldGround3d(world);
        DrawWorldGridLines3d(world);
    }
    DrawWorldEntities3d(world, &light, CameraRightInWorld(&universe->camera, world));
}

// The universe grid under the worlds, in source space as the 2D view draws it: a line every `cell_size` across the visible
// part of the universe (`view`, the camera's view box) in the grid line colour, and the x and y axes in their colours.
// Drawn without writing depth, so the worlds' floors and solids drawn after paint over it, as in the 2D view.
static void DrawUniverseGrid3d(const Universe *universe, CameraViewBox view, const UIWorldColours *colours,
                               float cell_size)
{
    float half_w = universe->resolution.x * 0.5f;
    float half_h = universe->resolution.y * 0.5f;
    float min_x = fmaxf(view.origin.x, -half_w);
    float max_x = fminf(view.origin.x + view.dimensions.x, half_w);
    float min_y = fmaxf(view.origin.y, -half_h);
    float max_y = fminf(view.origin.y + view.dimensions.y, half_h);
    if (cell_size <= 0.0f || min_x > max_x || min_y > max_y)
    {
        return;
    }
    Gfx3d_SetDepthWrite(false);
    for (float x = floorf(min_x / cell_size) * cell_size; x <= max_x; x += cell_size)
    {
        Gfx3d_DrawLine((Vector3d){x, min_y, 0.0f}, (Vector3d){x, max_y, 0.0f}, UNIVERSE_GRID_LINE_WIDTH_PX,
                       colours->grid_line);
    }
    for (float y = floorf(min_y / cell_size) * cell_size; y <= max_y; y += cell_size)
    {
        Gfx3d_DrawLine((Vector3d){min_x, y, 0.0f}, (Vector3d){max_x, y, 0.0f}, UNIVERSE_GRID_LINE_WIDTH_PX,
                       colours->grid_line);
    }
    Gfx3d_DrawLine((Vector3d){min_x, 0.0f, 0.0f}, (Vector3d){max_x, 0.0f, 0.0f}, UNIVERSE_AXIS_WIDTH_PX, colours->axis_x);
    Gfx3d_DrawLine((Vector3d){0.0f, min_y, 0.0f}, (Vector3d){0.0f, max_y, 0.0f}, UNIVERSE_AXIS_WIDTH_PX, colours->axis_y);
    Gfx3d_SetDepthWrite(true);
}

void UniverseRenderer3d_DrawWorlds(Universe *universe, CameraViewBox view, const UIWorldColours *colours,
                                   float grid_cell_size)
{
    if (!universe || !Gfx3d_Begin())
    {
        return;
    }
    Matrix4x4 pixel_projection = Camera_PixelProjection(&universe->camera, game_viewport.tunnel.source_to_dest_mtx);

    // The universe grid first (source space: the root world's frame), under everything.
    Gfx3d_SetTransform(pixel_projection);
    if (colours)
    {
        DrawUniverseGrid3d(universe, view, colours, grid_cell_size);
    }

    // Nested worlds in draw order (parents first), then the root world's own entities. The depth buffer sorts
    // everything, so the order only matters for equal depths.
    EntityId order[UNIVERSE_MAX_WORLDS];
    int order_count = Universe_GetDrawOrder(universe, order, UNIVERSE_MAX_WORLDS);
    for (int i = 0; i < order_count; i++)
    {
        World2d *world = Universe_GetWorldById(universe, order[i]);
        if (world && Universe_IsWorldVisible(universe, world))
        {
            DrawWorld3d(universe, world, pixel_projection, true);
        }
    }
    DrawWorld3d(universe, &universe->root_world, pixel_projection, false);
    Gfx3d_End();
}
