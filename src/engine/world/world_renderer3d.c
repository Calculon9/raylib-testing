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
#include "math/geometry.h"            // MAX_SHAPE_VERTICES, Polygon_Triangulate, Polygon_AreaCentroid
#include "system/gfx3d.h"
#include "system/post_process.h"      // PostFX_ActiveCelBands (cel shading)
#include "system/viewport_system.h"   // game_viewport
#include "world/lighting.h"
#include "world/world.h"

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

// One flat quad facing up at height z, corners in order (two triangles).
static void DrawFlatQuad(Vector2d a, Vector2d b, Vector2d c, Vector2d d, float z, ColourRgba colour)
{
    const Vector3d up = {0.0f, 0.0f, 1.0f};
    Gfx3dVertex v[4] = {{{a.x, a.y, z}, up, colour}, {{b.x, b.y, z}, up, colour},
                        {{c.x, c.y, z}, up, colour}, {{d.x, d.y, z}, up, colour}};
    Gfx3d_DrawTriangle(&v[0], &v[1], &v[2]);
    Gfx3d_DrawTriangle(&v[0], &v[2], &v[3]);
}

// A nested world's ground: its present cells as flat tiles in their tile colours (the world's fill colour for plain
// cells), each row's runs of equal colour merged into one quad, as the 2D view's ground fill does.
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
            // The colour of this cell (alpha 0 for an absent cell, or past the row's end, which closes the run).
            ColourRgba colour = {0};
            if (col < space->columns)
            {
                int index = (row * space->columns) + col;
                if (Cell_IsPresent(space, index))
                {
                    const Cell *cell = (const Cell *)((const char *)space->cells.items +
                                                      ((size_t)index * space->cells.elem_bytes));
                    colour = TilePalette_ColourForType(cell->tile_type, grid->colour_fill);
                }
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
                             run_colour);
            }
            run_start = (colour.a > 0) ? col : -1;
            run_colour = colour;
        }
    }
}

// A polygon at height z facing up (a roof, or a flat body), triangulated (it may be concave).
static void DrawFlatPolygon(const Vector2d *points, int count, float z, ColourRgba colour)
{
    int indices[3 * (MAX_SHAPE_VERTICES - 2)];
    int triangles = Polygon_Triangulate(points, count, indices);
    const Vector3d up = {0.0f, 0.0f, 1.0f};
    for (int t = 0; t < triangles; t++)
    {
        Gfx3dVertex v[3];
        for (int k = 0; k < 3; k++)
        {
            Vector2d p = points[indices[(3 * t) + k]];
            v[k] = (Gfx3dVertex){{p.x, p.y, z}, up, colour};
        }
        Gfx3d_DrawTriangle(&v[0], &v[1], &v[2]);
    }
}

// An extruded entity as a solid: each ring is the footprint scaled about its centre and lifted (from the body's own
// height `base`); each wall band joins two rings, with its normal pointing away from the solid's centre line, and the top
// ring (when it has any size) is the roof.
static void DrawSolid(const Vector2d *footprint, int count, const ExtrusionComponent *extrusion, float base,
                      ColourRgba colour)
{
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
            Gfx3dVertex a = {p00, normal, colour};
            Gfx3dVertex b = {p01, normal, colour};
            Gfx3dVertex c = {p11, normal, colour};
            Gfx3dVertex d = {p10, normal, colour};
            Gfx3d_DrawTriangle(&a, &b, &c);
            Gfx3d_DrawTriangle(&a, &c, &d);
        }
    }
    if (rings[ring_count - 1].scale > 0.0f)
    {
        DrawFlatPolygon(ring_points[ring_count - 1], count, base + rings[ring_count - 1].height, colour);
    }
}

// Every visible entity of a world, in its own lighting: an entity carrying a point light is not lit by it (it sits in
// or on the body), and an emissive one is unlit (drawn in its own colours), as in the 2D view.
static void DrawWorldEntities3d(World2d *world, const SceneLight *world_light)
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

        Vector2d footprint[MAX_SHAPE_VERTICES];
        Newtonoid_TransformVertices(entity, footprint, count);
        const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(entity->id);
        if (extrusion)
        {
            DrawSolid(footprint, count, extrusion, entity->z, entity->fill_colour);
        }
        else
        {
            DrawFlatPolygon(footprint, count, entity->z + FLAT_BODY_LIFT, entity->fill_colour);
        }
    }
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
    }
    DrawWorldEntities3d(world, &light);
}

void UniverseRenderer3d_DrawWorlds(Universe *universe)
{
    if (!universe || !Gfx3d_Begin())
    {
        return;
    }
    Matrix4x4 pixel_projection = Camera_PixelProjection(&universe->camera, game_viewport.tunnel.source_to_dest_mtx);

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
