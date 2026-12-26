/**********************************************************************************************
*
DRAW PRIMITIVES MODULE
*
**********************************************************************************************/
#include "system/draw_primitives.h"

#include <math.h> // atan2f
#include <stdlib.h> // qsort (profile faces far to near)

#include "raylib.h"
#include "camera/camera.h"
#include "math/geometry.h"
#include "math/helpers.h" // DEGREES_PER_RADIAN
#include "system/texture_registry.h" // TextureRegistry_Get
#include "system/gfx2d.h"           // Gfx_* world drawing API (no direct raylib draw calls here)
#include "system/light_map.h"       // LightMap_AddMask: walls keep the light map's pool off themselves

Color ToRaylibColor(ColourRgba colour)
{
    return (Color){colour.r, colour.g, colour.b, colour.a};
}

// Perspective note. With a projective matrix (the tilted ground camera) a point on or behind the
// camera has no sensible pixel position, so geometry is clipped to the near plane  w >= near  BEFORE
// the perspective divide. w is linear in the source coordinates, so clipping by linear interpolation
// of the source points is exact. An affine matrix has w == 1 everywhere and never takes these paths.

// Clip the segment start-end to the near plane under `tfrm_mtx`, in place. Returns false when the
// whole segment is behind the plane. A no-op returning true for affine matrices.
static bool ClipSegmentToNearPlane(Matrix3x3 tfrm_mtx, Vector2d *start, Vector2d *end)
{
    if (!MatrixIsProjective(tfrm_mtx))
    {
        return true;
    }

    const float near_w = CAMERA_NEAR_DEPTH_RATIO;
    float w_start = MatrixW_3x3_Vector2d(tfrm_mtx, *start);
    float w_end = MatrixW_3x3_Vector2d(tfrm_mtx, *end);
    if (w_start < near_w && w_end < near_w)
    {
        return false;
    }
    if (w_start < near_w)
    {
        float t = (near_w - w_start) / (w_end - w_start);
        *start = (Vector2d){start->x + (end->x - start->x) * t, start->y + (end->y - start->y) * t};
    }
    else if (w_end < near_w)
    {
        float t = (near_w - w_start) / (w_end - w_start);
        *end = (Vector2d){start->x + (end->x - start->x) * t, start->y + (end->y - start->y) * t};
    }
    return true;
}

// Transform both segment endpoints into pixel space (clipping to the near plane first under a
// projective matrix). Returns false when nothing of the segment is visible.
static bool TransformLineEndpoints(Vector2d start, Vector2d end, Matrix3x3 tfrm_mtx, Vector2d *out_start, Vector2d *out_end)
{
    if (!ClipSegmentToNearPlane(tfrm_mtx, &start, &end))
    {
        return false;
    }

    if (out_start != NULL)
    {
        *out_start = TransformCoordinates(tfrm_mtx, start);
    }

    if (out_end != NULL)
    {
        *out_end = TransformCoordinates(tfrm_mtx, end);
    }
    return true;
}

// Clip a convex polygon (at most 4 vertices in) to the near plane. Writes the clipped polygon to
// `out` (capacity 5) and returns its vertex count (0 = entirely behind the plane). Vertex order, and
// so winding, is preserved.
static int ClipPolygonToNearPlane(Matrix3x3 tfrm_mtx, const Vector2d *in, int count, Vector2d *out)
{
    const float near_w = CAMERA_NEAR_DEPTH_RATIO;
    int out_count = 0;
    for (int i = 0; i < count; i++)
    {
        Vector2d current = in[i];
        Vector2d next = in[(i + 1) % count];
        float w_current = MatrixW_3x3_Vector2d(tfrm_mtx, current) - near_w;
        float w_next = MatrixW_3x3_Vector2d(tfrm_mtx, next) - near_w;
        if (w_current >= 0.0f)
        {
            out[out_count++] = current;
        }
        if ((w_current >= 0.0f) != (w_next >= 0.0f))
        {
            float t = w_current / (w_current - w_next);
            out[out_count++] = (Vector2d){current.x + (next.x - current.x) * t,
                                          current.y + (next.y - current.y) * t};
        }
    }
    return out_count;
}

// Fill the convex polygon `points` (3 or 4 vertices) under `tfrm_mtx`. Clips to the near plane when
// the matrix is projective, projects, then fans the result into triangles. `reversed` swaps each
// fan triangle's vertex order so a caller whose quad was historically drawn as (c2,c1,c0),(c3,c2,c0)
// keeps that exact winding.
static void FillTransformedPolygon(const Vector2d *points, int count, Matrix3x3 tfrm_mtx,
                                   ColourRgba colour, bool reversed)
{
    Vector2d clipped[5];
    const Vector2d *source = points;
    int source_count = count;
    if (MatrixIsProjective(tfrm_mtx))
    {
        source_count = ClipPolygonToNearPlane(tfrm_mtx, points, count, clipped);
        source = clipped;
        if (source_count < 3)
        {
            return; // Entirely behind the near plane.
        }
    }

    Vector2d pixels[5];
    for (int i = 0; i < source_count; i++)
    {
        pixels[i] = TransformCoordinates(tfrm_mtx, source[i]);
    }
    for (int i = 1; i + 1 < source_count; i++)
    {
        if (reversed)
        {
            Gfx_DrawTriangle(pixels[i + 1], pixels[i], pixels[0], colour);
        }
        else
        {
            Gfx_DrawTriangle(pixels[0], pixels[i], pixels[i + 1], colour);
        }
    }
}

void DrawTransformedTriangleFill(Vector2d a, Vector2d b, Vector2d c, Matrix3x3 tfrm_mtx, ColourRgba colour)
{
    Vector2d points[3] = {a, b, c};
    FillTransformedPolygon(points, 3, tfrm_mtx, colour, false);
}

void DrawTransformedQuadFill(Vector2d c0, Vector2d c1, Vector2d c2, Vector2d c3, Matrix3x3 tfrm_mtx,
                             ColourRgba colour)
{
    Vector2d points[4] = {c0, c1, c2, c3};
    FillTransformedPolygon(points, 4, tfrm_mtx, colour, true);
}

// Project a world segment (clipped to the near plane) and draw it, with round joins when `joined` (Gfx_DrawJoinedLine).
static void DrawTransformedSegment(Vector2d start, Vector2d end, Matrix3x3 tfrm_mtx, float line_width,
                                   ColourRgba line_colour, bool joined)
{
    Vector2d line_pixel_origin = {0};
    Vector2d line_pixel_end = {0};
    if (!TransformLineEndpoints(start, end, tfrm_mtx, &line_pixel_origin, &line_pixel_end))
    {
        return; // Entirely behind the camera.
    }

    if (joined)
    {
        Gfx_DrawJoinedLine(line_pixel_origin, line_pixel_end, line_width, line_colour);
    }
    else
    {
        Gfx_DrawLine(line_pixel_origin, line_pixel_end, line_width, line_colour);
    }
}

void DrawTransformedLineEx(Vector2d start, Vector2d end, Matrix3x3 tfrm_mtx, float line_width, ColourRgba line_colour)
{
    DrawTransformedSegment(start, end, tfrm_mtx, line_width, line_colour, false);
}

void DrawTransformedJoinedLine(Vector2d start, Vector2d end, Matrix3x3 tfrm_mtx, float line_width,
                               ColourRgba line_colour)
{
    DrawTransformedSegment(start, end, tfrm_mtx, line_width, line_colour, true);
}

void DrawTransformedLineV(Vector2d start, Vector2d end, Matrix3x3 tfrm_mtx, ColourRgba line_colour)
{
    DrawTransformedLineEx(start, end, tfrm_mtx, 1.0f, line_colour);
}

// As DrawTransformedLineEx, but clips the transformed pixel-space segment to the
// axis-aligned rectangle [clip_min, clip_max] before rasterising, so the line never
// bleeds outside the game viewport. Clipping after the transform keeps it correct under
// camera rotation and zoom; segments fully outside the rectangle are skipped.
void DrawTransformedLineClippedEx(Vector2d start, Vector2d end, Matrix3x3 tfrm_mtx,
                                  float line_width, ColourRgba line_colour,
                                  Vector2d clip_min, Vector2d clip_max)
{
    // Transform both endpoints to pixel space (same path as DrawTransformedLineEx).
    Vector2d line_pixel_origin = {0};
    Vector2d line_pixel_end = {0};
    if (!TransformLineEndpoints(start, end, tfrm_mtx, &line_pixel_origin, &line_pixel_end))
    {
        return; // Entirely behind the camera.
    }

    // Clip the pixel-space segment to the axis-aligned viewport rectangle. Correct
    // under camera rotation because the clip rect is axis-aligned in pixel space.
    if (!ClipSegmentToRect(&line_pixel_origin, &line_pixel_end, clip_min, clip_max))
    {
        return; // Segment lies entirely outside the viewport; nothing to draw.
    }

    Gfx_DrawLine(line_pixel_origin, line_pixel_end, line_width, line_colour);
}

// Thin wrapper over DrawTransformedLineClippedEx with a 1.0f line width, mirroring
// DrawTransformedLineV for the grid draw sites.
void DrawTransformedLineClippedV(Vector2d start, Vector2d end, Matrix3x3 tfrm_mtx,
                                 ColourRgba line_colour,
                                 Vector2d clip_min, Vector2d clip_max)
{
    DrawTransformedLineClippedEx(start, end, tfrm_mtx, 1.0f, line_colour,
                                 clip_min, clip_max);
}

void DrawTransformedArrowV(Vector2d start, Vector2d end, Matrix3x3 tfrm_mtx, ColourRgba line_colour)
{
    Vector2d line_pixel_origin = {0};
    Vector2d line_pixel_end = {0};
    if (!TransformLineEndpoints(start, end, tfrm_mtx, &line_pixel_origin, &line_pixel_end))
    {
        return; // Entirely behind the camera.
    }

    // Build the arrow geometry in screen space so it stays visible at any zoom.
    Vector2d delta = VectorDiff_2d(line_pixel_end, line_pixel_origin);
    float delta_length = VectorMagnitude_2d(delta);
    if (delta_length < 0.0001f)
    {
        Gfx_DrawLine(line_pixel_origin, line_pixel_end, 1.0f, line_colour);
        return;
    }

    Vector2d unit_delta = {delta.x / delta_length, delta.y / delta_length};
    Vector2d perp_delta = {-unit_delta.y, unit_delta.x};

    float arrow_head_length = delta_length * 0.35f;
    if (arrow_head_length < 8.0f)
    {
        arrow_head_length = 8.0f;
    }
    if (arrow_head_length > 18.0f)
    {
        arrow_head_length = 18.0f;
    }

    float arrow_head_width = arrow_head_length * 0.65f;

    Vector2d arrow_base_pixel = VectorSum_2d(line_pixel_end, VectorScale_2d(unit_delta, -arrow_head_length));
    Vector2d arrow_left_pixel = VectorSum_2d(arrow_base_pixel, VectorScale_2d(perp_delta, arrow_head_width));
    Vector2d arrow_right_pixel = VectorSum_2d(arrow_base_pixel, VectorScale_2d(perp_delta, -arrow_head_width));

    // Shaft and the two head strokes, each 2 px (gfx2d widens them to one retro pixel in a low-res layer).
    float stroke_width = 2.0f;
    Gfx_DrawLine(line_pixel_origin, arrow_base_pixel, stroke_width, line_colour);
    Gfx_DrawLine(line_pixel_end, arrow_left_pixel, stroke_width, line_colour);
    Gfx_DrawLine(line_pixel_end, arrow_right_pixel, stroke_width, line_colour);
}

// Draw a texture lying on the ground under a PROJECTIVE (tilted camera) matrix. `top_left`,
// `top_right` and `bottom_left` are the world-space corners of a parallelogram (the fourth corner is
// implied), with the texture's top-left at `top_left`, its u axis along top_left -> top_right and its
// v axis along top_left -> bottom_left.
//
// Perspective foreshortens the quad unevenly, but a quad's texture coordinates only interpolate
// linearly in pixel space, which would visibly warp the image. So the quad is cut into an N x N grid
// of smaller quads in WORLD space and each is projected on its own; N grows with how much depth
// (matrix w) changes across the quad, and is 1 when the depth is nearly constant. Cells with a
// corner on or behind the near plane are skipped.
// The texture coordinates run from `uv_min` at top_left to `uv_max` at the opposite corner (0, 0 .. 1, 1 shows the
// texture once; larger spans repeat it, with a repeating texture).
static void DrawTexturedGroundQuad(TextureId texture_id, Vector2d top_left, Vector2d top_right,
                                   Vector2d bottom_left, Vector2d uv_min, Vector2d uv_max, Matrix3x3 tfrm_mtx,
                                   ColourRgba tint)
{
    const float near_w = CAMERA_NEAR_DEPTH_RATIO;
    const int max_subdivisions = 8;

    Vector2d bottom_right = {top_right.x + bottom_left.x - top_left.x,
                             top_right.y + bottom_left.y - top_left.y};
    float w0 = MatrixW_3x3_Vector2d(tfrm_mtx, top_left);
    float w1 = MatrixW_3x3_Vector2d(tfrm_mtx, top_right);
    float w2 = MatrixW_3x3_Vector2d(tfrm_mtx, bottom_right);
    float w3 = MatrixW_3x3_Vector2d(tfrm_mtx, bottom_left);
    float w_min = fminf(fminf(w0, w1), fminf(w2, w3));
    float w_max = fmaxf(fmaxf(w0, w1), fmaxf(w2, w3));
    if (w_max < near_w)
    {
        return; // Entirely behind the near plane.
    }

    // Subdivision count: one extra cut per ~1/6 of relative depth change; the maximum if the quad
    // reaches the near plane (its nearest part is the most distorted).
    int cells = 1;
    if (w_min < near_w)
    {
        cells = max_subdivisions;
    }
    else
    {
        cells = 1 + (int)(((w_max - w_min) / w_min) * 6.0f);
        if (cells > max_subdivisions)
        {
            cells = max_subdivisions;
        }
    }

    Vector2d u_step = {(top_right.x - top_left.x) / (float)cells, (top_right.y - top_left.y) / (float)cells};
    Vector2d v_step = {(bottom_left.x - top_left.x) / (float)cells, (bottom_left.y - top_left.y) / (float)cells};
    for (int row = 0; row < cells; row++)
    {
        for (int col = 0; col < cells; col++)
        {
            // World corners of this cell: tl, tr, br, bl.
            Vector2d tl = {top_left.x + u_step.x * col + v_step.x * row, top_left.y + u_step.y * col + v_step.y * row};
            Vector2d tr = {tl.x + u_step.x, tl.y + u_step.y};
            Vector2d bl = {tl.x + v_step.x, tl.y + v_step.y};
            Vector2d br = {tr.x + v_step.x, tr.y + v_step.y};
            if (MatrixW_3x3_Vector2d(tfrm_mtx, tl) < near_w || MatrixW_3x3_Vector2d(tfrm_mtx, tr) < near_w ||
                MatrixW_3x3_Vector2d(tfrm_mtx, bl) < near_w || MatrixW_3x3_Vector2d(tfrm_mtx, br) < near_w)
            {
                continue;
            }

            const float span_u = uv_max.x - uv_min.x, span_v = uv_max.y - uv_min.y;
            float u0 = uv_min.x + (span_u * (float)col / (float)cells);
            float u1 = uv_min.x + (span_u * (float)(col + 1) / (float)cells);
            float v0 = uv_min.y + (span_v * (float)row / (float)cells);
            float v1 = uv_min.y + (span_v * (float)(row + 1) / (float)cells);
            Gfx_DrawTexturedQuad(texture_id,
                                 TransformCoordinates(tfrm_mtx, tl), TransformCoordinates(tfrm_mtx, bl),
                                 TransformCoordinates(tfrm_mtx, br), TransformCoordinates(tfrm_mtx, tr),
                                 u0, v0, u1, v1, tint);
        }
    }
}

// Submit one textured triangle given in PIXELS, flipped if needed so it is counter-clockwise on screen (y down) and
// survives face culling: callers' triangles can wind either way.
static void SubmitPixelTexturedTriangle(TextureId texture_id, Vector2d a, Vector2d b, Vector2d c, Vector2d uv_a,
                                        Vector2d uv_b, Vector2d uv_c, ColourRgba tint)
{
    float cross = ((b.x - a.x) * (c.y - a.y)) - ((b.y - a.y) * (c.x - a.x));
    if (cross < 0.0f)
    {
        Gfx_DrawTexturedTriangle(texture_id, a, b, c, uv_a, uv_b, uv_c, tint);
    }
    else if (cross > 0.0f)
    {
        Gfx_DrawTexturedTriangle(texture_id, a, c, b, uv_a, uv_c, uv_b, tint);
    }
}

// Project one world-space triangle and submit it textured, flipped if needed so it is counter-clockwise on screen
// (y down) and survives face culling: the triangulator keeps the polygon's own winding, which can be either.
static void SubmitTexturedTriangle(TextureId texture_id, const Vector2d world[3], const Vector2d uv[3],
                                   Matrix3x3 tfrm_mtx, ColourRgba tint)
{
    Vector2d a = TransformCoordinates(tfrm_mtx, world[0]);
    Vector2d b = TransformCoordinates(tfrm_mtx, world[1]);
    Vector2d c = TransformCoordinates(tfrm_mtx, world[2]);
    float cross = ((b.x - a.x) * (c.y - a.y)) - ((b.y - a.y) * (c.x - a.x));
    if (cross < 0.0f)
    {
        Gfx_DrawTexturedTriangle(texture_id, a, b, c, uv[0], uv[1], uv[2], tint);
    }
    else if (cross > 0.0f)
    {
        Gfx_DrawTexturedTriangle(texture_id, a, c, b, uv[0], uv[2], uv[1], tint);
    }
}

// Draw one world-space textured triangle. Under a projective matrix it is split into an n x n grid of smaller
// triangles (n grows with the relative depth change across it, as for DrawTexturedGroundQuad), because texture
// coordinates only interpolate linearly on screen; pieces with a corner on or behind the near plane are skipped.
static void DrawTexturedWorldTriangle(TextureId texture_id, const Vector2d world[3], const Vector2d uv[3],
                                      Matrix3x3 tfrm_mtx, ColourRgba tint)
{
    if (!MatrixIsProjective(tfrm_mtx))
    {
        SubmitTexturedTriangle(texture_id, world, uv, tfrm_mtx, tint);
        return;
    }

    const float near_w = CAMERA_NEAR_DEPTH_RATIO;
    const int max_subdivisions = 8;
    float w0 = MatrixW_3x3_Vector2d(tfrm_mtx, world[0]);
    float w1 = MatrixW_3x3_Vector2d(tfrm_mtx, world[1]);
    float w2 = MatrixW_3x3_Vector2d(tfrm_mtx, world[2]);
    float w_min = fminf(w0, fminf(w1, w2));
    float w_max = fmaxf(w0, fmaxf(w1, w2));
    if (w_max < near_w)
    {
        return; // Entirely behind the near plane.
    }
    int n = (w_min < near_w) ? max_subdivisions : 1 + (int)(((w_max - w_min) / w_min) * 6.0f);
    if (n > max_subdivisions)
    {
        n = max_subdivisions;
    }

    // Grid point (i, j) = corner 0 + i/n along edge 0->1 + j/n along edge 0->2 (barycentric steps), the same for the
    // texture coordinates. Each grid cell holds an "upright" triangle and, except on the diagonal, an inverted one.
    Vector2d edge_1 = {(world[1].x - world[0].x) / (float)n, (world[1].y - world[0].y) / (float)n};
    Vector2d edge_2 = {(world[2].x - world[0].x) / (float)n, (world[2].y - world[0].y) / (float)n};
    Vector2d uv_1 = {(uv[1].x - uv[0].x) / (float)n, (uv[1].y - uv[0].y) / (float)n};
    Vector2d uv_2 = {(uv[2].x - uv[0].x) / (float)n, (uv[2].y - uv[0].y) / (float)n};
    for (int i = 0; i < n; i++)
    {
        for (int j = 0; i + j < n; j++)
        {
            // The (up to) two triangles of this cell, as grid offsets from (i, j).
            static const int cell_triangles[2][3][2] = {{{0, 0}, {1, 0}, {0, 1}}, {{1, 0}, {1, 1}, {0, 1}}};
            int triangle_total = (i + j < n - 1) ? 2 : 1;
            for (int t = 0; t < triangle_total; t++)
            {
                Vector2d piece[3];
                Vector2d piece_uv[3];
                bool in_front = true;
                for (int k = 0; k < 3; k++)
                {
                    float gi = (float)(i + cell_triangles[t][k][0]);
                    float gj = (float)(j + cell_triangles[t][k][1]);
                    piece[k] = (Vector2d){world[0].x + (edge_1.x * gi) + (edge_2.x * gj),
                                          world[0].y + (edge_1.y * gi) + (edge_2.y * gj)};
                    piece_uv[k] = (Vector2d){uv[0].x + (uv_1.x * gi) + (uv_2.x * gj),
                                             uv[0].y + (uv_1.y * gi) + (uv_2.y * gj)};
                    in_front = in_front && MatrixW_3x3_Vector2d(tfrm_mtx, piece[k]) >= near_w;
                }
                if (in_front)
                {
                    SubmitTexturedTriangle(texture_id, piece, piece_uv, tfrm_mtx, tint);
                }
            }
        }
    }
}

void DrawTexturedPolygonInWorld(TextureId texture_id, const Vector2d *world_vertices, const Vector2d *uvs, int count,
                                Matrix3x3 space_to_pixel_mtx, ColourRgba tint)
{
    if (!world_vertices || !uvs || count < 3 || count > MAX_SHAPE_VERTICES || texture_id == INVALID_TEXTURE_ID)
    {
        return;
    }

    int triangles[3 * (MAX_SHAPE_VERTICES - 2)];
    int triangle_count = Polygon_Triangulate(world_vertices, count, triangles);
    for (int i = 0; i < triangle_count; i++)
    {
        Vector2d world[3];
        Vector2d uv[3];
        for (int k = 0; k < 3; k++)
        {
            world[k] = world_vertices[triangles[(i * 3) + k]];
            uv[k] = uvs[triangles[(i * 3) + k]];
        }
        DrawTexturedWorldTriangle(texture_id, world, uv, space_to_pixel_mtx, tint);
    }
}

void DrawTiledQuadInWorld(TextureId texture_id, Vector2d top_left, Vector2d top_right, Vector2d bottom_left,
                          Vector2d uv_min, Vector2d uv_max, Matrix3x3 space_to_pixel_mtx, ColourRgba tint)
{
    // The ground quad's path serves both cameras: under an affine matrix its depth is the same everywhere, so it is one
    // quad; under a tilted one it is cut into pieces so the texture does not warp.
    DrawTexturedGroundQuad(texture_id, top_left, top_right, bottom_left, uv_min, uv_max, space_to_pixel_mtx, tint);
}

// Draw a whole texture as a world-space quad (see the A3-limitation note on the declaration in
// draw_primitives.h). Under an affine matrix it decomposes the world->pixel matrix into the position +
// per-axis size + single-rotation model Gfx_DrawTexture understands, then issues one Gfx_DrawTexture
// call. Under a projective (tilted camera) matrix it instead lays the texture flat on the ground and
// projects it as a perspective quad (DrawTexturedGroundQuad). The gfx2d layer is the floor here,
// exactly as Gfx_DrawLine is for the vector primitives above.
void DrawTextureInWorld(TextureId texture_id, Vector2d world_centre, Vector2d world_size,
                        Matrix3x3 space_to_pixel_mtx, ColourRgba tint, float world_rotation_radians)
{
    if (MatrixIsProjective(space_to_pixel_mtx))
    {
        // The sprite's world rectangle: half-extents rotated by the entity's own rotation (CCW
        // convention: local x axis = (cos, sin), local y axis = (-sin, cos)). Top-left is the
        // (-x, -y) corner, matching the affine path where the texture's u runs along +x and v along +y.
        float cos_r = cosf(world_rotation_radians);
        float sin_r = sinf(world_rotation_radians);
        Vector2d half_u = {world_size.x * 0.5f * cos_r, world_size.x * 0.5f * sin_r};
        Vector2d half_v = {-world_size.y * 0.5f * sin_r, world_size.y * 0.5f * cos_r};
        Vector2d top_left = {world_centre.x - half_u.x - half_v.x, world_centre.y - half_u.y - half_v.y};
        Vector2d top_right = {world_centre.x + half_u.x - half_v.x, world_centre.y + half_u.y - half_v.y};
        Vector2d bottom_left = {world_centre.x - half_u.x + half_v.x, world_centre.y - half_u.y + half_v.y};
        DrawTexturedGroundQuad(texture_id, top_left, top_right, bottom_left, (Vector2d){0.0f, 0.0f},
                               (Vector2d){1.0f, 1.0f}, space_to_pixel_mtx, tint);
        return;
    }

    // Map the world centre into pixel space with the SAME matrix the geometry uses.
    Vector2d pixel_centre = TransformCoordinates(space_to_pixel_mtx, world_centre);

    // Per-axis world-unit -> pixel scale = magnitude of each basis column (col1 = U basis,
    // col2 = V basis). This captures zoom and non-uniform per-axis scale; it does NOT capture
    // shear (see the A3 limitation on the declaration).
    Vector2d basis_u = {space_to_pixel_mtx.col1.x, space_to_pixel_mtx.col1.y};
    Vector2d basis_v = {space_to_pixel_mtx.col2.x, space_to_pixel_mtx.col2.y};
    float pixel_w = world_size.x * VectorMagnitude_2d(basis_u);
    float pixel_h = world_size.y * VectorMagnitude_2d(basis_v);

    // Total draw rotation = CAMERA/world-matrix rotation + the ENTITY's own rotation, mirroring the
    // vertex path which applies the entity basis BEFORE the world->pixel matrix. The matrix term is
    // the angle of the U basis column, atan2(U.y, U.x) — a CCW math angle that already tracks camera
    // pan/zoom/rotation. The entity term, world_rotation_radians, is Newtonoid2d.rotation, with the
    // SAME CCW convention (local_axis_x = (cos, sin)), so the two angles ADD directly: a positive
    // entity rotation spins the texture the SAME way its vertices spin. DrawTexturePro wants degrees.
    float angle_deg = (atan2f(basis_u.y, basis_u.x) + world_rotation_radians) * DEGREES_PER_RADIAN;

    // Whole texture, centred on the pixel centre and rotating about it. The gfx2d layer resolves the
    // handle and silently skips an unset/unknown texture (its load failure was logged once already).
    Gfx_DrawTexture(texture_id, pixel_centre, (Vector2d){pixel_w, pixel_h}, angle_deg, tint);
}

// Pixels per world unit at a point. Along an ISO-DEPTH ground direction (one perpendicular to the gradient of w, which
// is the screen-horizontal direction) the projection is just a scale of 1/w, so the screen distance between two ground
// points a unit apart on that line is the scale, unaffected by the foreshortening along the view direction.
float ScreenScaleAtPoint(Matrix3x3 matrix, Vector2d point)
{
    if (MatrixIsProjective(matrix) && MatrixW_3x3_Vector2d(matrix, point) <= 0.0f)
    {
        return 0.0f; // Behind the camera: no meaningful scale
    }
    // Unit vector along the iso-depth line: perpendicular to the w gradient (col1.z, col2.z). An affine matrix has no
    // gradient, so the world's x axis is used (as HeightColumnForDrawing does).
    Vector2d gradient = {matrix.col1.z, matrix.col2.z};
    float gradient_length = VectorMagnitude_2d(gradient);
    Vector2d iso_direction = gradient_length > 0.000001f
                                 ? (Vector2d){-gradient.y / gradient_length, gradient.x / gradient_length}
                                 : (Vector2d){1.0f, 0.0f};
    // The screen distance between two points a unit apart along that line, centred on the point.
    Vector2d side_a = TransformCoordinates(matrix, VectorSum_2d(point, VectorScale_2d(iso_direction, 0.5f)));
    Vector2d side_b = TransformCoordinates(matrix, VectorSum_2d(point, VectorScale_2d(iso_direction, -0.5f)));
    return VectorMagnitude_2d(VectorDiff_2d(side_a, side_b));
}

// Work out where a standing sprite lands on screen under a PROJECTIVE (tilted camera) matrix: the
// projected feet, the sprite's pixel size and its depth. Returns false for an affine matrix (no
// depth, nothing stands up) or a sprite on/behind the near plane. Shared by drawing and picking so
// the two can never disagree about where a sprite is. Its pixel size is its world size times ScreenScaleAtPoint.
static bool ResolveUprightSpriteOnScreen(Vector2d ground_position, Vector2d world_size,
                                         Matrix3x3 space_to_pixel_mtx, Vector2d *out_feet,
                                         Vector2d *out_pixel_size, float *out_depth)
{
    if (!MatrixIsProjective(space_to_pixel_mtx))
    {
        return false;
    }

    float depth = MatrixW_3x3_Vector2d(space_to_pixel_mtx, ground_position);
    if (depth < CAMERA_NEAR_DEPTH_RATIO)
    {
        return false; // On or behind the near plane.
    }

    float pixels_per_unit = ScreenScaleAtPoint(space_to_pixel_mtx, ground_position);

    *out_feet = TransformCoordinates(space_to_pixel_mtx, ground_position);
    *out_pixel_size = (Vector2d){world_size.x * pixels_per_unit, world_size.y * pixels_per_unit};
    *out_depth = depth;
    return true;
}

// Draw a sprite standing on the ground at `ground_position` as a screen-facing billboard. Under a
// projective (tilted camera) matrix the feet are the projected ground point, and the width and height
// (in world units) are scaled by the pixel size of one world unit AT THE FEET'S DEPTH, so near
// sprites are larger and far ones smaller. The billboard stays screen-upright and is not foreshortened
// by the tilt, so it keeps its full height at any pitch. Under an affine (flat top-down) matrix there is
// no depth, so it falls back to the flat centred draw (DrawTextureInWorld) the sprite always had.
void DrawUprightSpriteInWorld(TextureId texture_id, Vector2d ground_position, Vector2d world_size,
                              Matrix3x3 space_to_pixel_mtx, ColourRgba tint, float world_rotation_radians)
{
    if (!MatrixIsProjective(space_to_pixel_mtx))
    {
        DrawTextureInWorld(texture_id, ground_position, world_size, space_to_pixel_mtx, tint,
                           world_rotation_radians);
        return;
    }

    Vector2d feet;
    Vector2d pixel_size;
    float depth;
    if (!ResolveUprightSpriteOnScreen(ground_position, world_size, space_to_pixel_mtx, &feet, &pixel_size, &depth))
    {
        return;
    }

    // Bottom edge on the feet, so the sprite's centre sits half its height above them on screen.
    Gfx_DrawTexture(texture_id, (Vector2d){feet.x, feet.y - (pixel_size.y * 0.5f)}, pixel_size, 0.0f, tint);
}

bool GetUprightSpriteScreenRect(Vector2d ground_position, Vector2d world_size, Matrix3x3 space_to_pixel_mtx,
                                Vector2d *out_min, Vector2d *out_max, float *out_depth)
{
    Vector2d feet;
    Vector2d pixel_size;
    float depth;
    if (!ResolveUprightSpriteOnScreen(ground_position, world_size, space_to_pixel_mtx, &feet, &pixel_size, &depth))
    {
        return false;
    }

    // Same placement as the draw: bottom edge on the feet, centred horizontally.
    if (out_min)
    {
        *out_min = (Vector2d){feet.x - (pixel_size.x * 0.5f), feet.y - pixel_size.y};
    }
    if (out_max)
    {
        *out_max = (Vector2d){feet.x + (pixel_size.x * 0.5f), feet.y};
    }
    if (out_depth)
    {
        *out_depth = depth;
    }
    return true;
}

// ----------------------------------------------------------------------------------------
// Extruded polygons (a footprint drawn as a solid under the tilted camera)
// ----------------------------------------------------------------------------------------
// A point of height h above the ground projects from the homogeneous vector  M*(x, y, 1) + h * up , where `up` is
// the camera's height column (ResolveWorldHeightColumn). Adding h * up to the matrix's translation column gives a
// matrix that projects every point at that height, so the roof of a building is just the flat footprint drawn with a
// raised matrix, and the walls join the ground and roof projections of each footprint edge.

Matrix3x3 RaiseMatrix(Matrix3x3 matrix, Vector3d up_column, float height)
{
    matrix.col3.x += up_column.x * height;
    matrix.col3.y += up_column.y * height;
    matrix.col3.z += up_column.z * height;
    return matrix;
}

Vector3d HeightColumnForDrawing(Matrix3x3 matrix, Vector3d height_column)
{
    if (MatrixIsProjective(matrix))
    {
        return height_column;
    }
    // Affine: one world unit along the matrix's x axis, in pixels, straight up the screen (y down).
    float pixels_per_unit = sqrtf((matrix.col1.x * matrix.col1.x) + (matrix.col1.y * matrix.col1.y));
    return (Vector3d){0.0f, -pixels_per_unit, 0.0f};
}

// Project one point, refusing anything on or behind the near plane. Returns the pixel and the depth (w).
static bool ProjectExtrudedPoint(Matrix3x3 matrix, Vector2d point, Vector2d *out_pixel, float *out_depth)
{
    float depth = MatrixW_3x3_Vector2d(matrix, point);
    if (depth < CAMERA_NEAR_DEPTH_RATIO)
    {
        return false;
    }
    *out_pixel = TransformCoordinates(matrix, point);
    *out_depth = depth;
    return true;
}

// Fill a convex screen-space polygon, fanning it into triangles and flipping each triangle that is clockwise on
// screen so the rasteriser's face culling keeps it. Walls can face either way, so winding cannot be assumed.
static void FillScreenPolygon(const Vector2d *points, int count, ColourRgba colour)
{
    for (int i = 1; i + 1 < count; i++)
    {
        Vector2d a = points[0];
        Vector2d b = points[i];
        Vector2d c = points[i + 1];
        float cross = ((b.x - a.x) * (c.y - a.y)) - ((b.y - a.y) * (c.x - a.x));
        if (cross < 0.0f) // Counter-clockwise on screen (y down): already front-facing.
        {
            Gfx_DrawTriangle(a, b, c, colour);
        }
        else if (cross > 0.0f)
        {
            Gfx_DrawTriangle(a, c, b, colour);
        }
    }
}


// One colour channel scaled by a brightness factor, clamped to 0 .. 255.
static unsigned char ShadeChannel(unsigned char channel, float shade)
{
    float value = (float)channel * shade;
    return (unsigned char)(value < 0.0f ? 0.0f : (value > 255.0f ? 255.0f : value));
}

// ----------------------------------------------------------------------------------------
// Extruded profiles: the mesh of rings shared by drawing and picking
// ----------------------------------------------------------------------------------------
// Ring r is the footprint scaled about its area centroid by rings[r].scale and lifted to rings[r].height. Face (r, i)
// joins ring r to ring r + 1 along footprint edge i, with corners A = (r, i), B = (r, i + 1), C = (r + 1, i + 1) and
// D = (r + 1, i). For a footprint wound counter-clockwise (seen from above) that order runs counter-clockwise about the
// face's outward normal, the same way the ground footprint runs about its upward normal; so a face is FRONT-facing
// exactly when its on-screen winding matches the ground footprint's (the camera is always above the ground, which
// therefore always faces it). That one comparison is the back-face test for every profile, whichever way the footprint
// is wound.

typedef struct ProfileMesh
{
    int ring_count;
    int count;                                                 // Footprint vertices (corners per ring)
    Vector2d centre;                                           // Area centroid the rings are scaled about
    Vector2d world[EXTRUSION_MAX_RINGS][MAX_SHAPE_VERTICES];   // Ring corners, world-local x, y
    Vector2d pixel[EXTRUSION_MAX_RINGS][MAX_SHAPE_VERTICES];   // ... projected
    float depth[EXTRUSION_MAX_RINGS][MAX_SHAPE_VERTICES];      // ... their matrix w (larger = further)
    bool visible[EXTRUSION_MAX_RINGS][MAX_SHAPE_VERTICES];     // ... in front of the near plane
    Matrix3x3 ring_matrix[EXTRUSION_MAX_RINGS];                // The draw matrix raised to each ring's height
    float height[EXTRUSION_MAX_RINGS];                         // Each ring's height above the ground
    float ground_sign;                                         // Screen winding of the ground footprint; 0 = unknown
} ProfileMesh;

// Signed area (times two) of a screen polygon; its sign is the polygon's on-screen winding.
static float ScreenTwiceArea(const Vector2d *points, int count)
{
    float twice_area = 0.0f;
    for (int i = 0; i < count; i++)
    {
        const Vector2d *a = &points[i];
        const Vector2d *b = &points[(i + 1) % count];
        twice_area += (a->x * b->y) - (b->x * a->y);
    }
    return twice_area;
}

// Build and project the ring mesh. Returns false when there is nothing to draw (bad input, or an affine matrix: a flat
// top-down camera draws the plain footprint instead). The mesh is large, so callers keep it static rather than on the
// stack; nothing here re-enters.
static bool BuildProfileMesh(ProfileMesh *mesh, const Vector2d *vertices, int count, const ExtrusionRing *rings,
                             int ring_count, Matrix3x3 matrix, Vector3d up_column)
{
    if (!vertices || !rings || count < 3 || count > MAX_SHAPE_VERTICES || ring_count < 2 ||
        ring_count > EXTRUSION_MAX_RINGS || !MatrixIsProjective(matrix))
    {
        return false;
    }

    mesh->ring_count = ring_count;
    mesh->count = count;
    mesh->centre = Polygon_AreaCentroid(vertices, count);
    for (int r = 0; r < ring_count; r++)
    {
        mesh->ring_matrix[r] = RaiseMatrix(matrix, up_column, rings[r].height);
        mesh->height[r] = rings[r].height;
        for (int i = 0; i < count; i++)
        {
            Vector2d *point = &mesh->world[r][i];
            point->x = mesh->centre.x + ((vertices[i].x - mesh->centre.x) * rings[r].scale);
            point->y = mesh->centre.y + ((vertices[i].y - mesh->centre.y) * rings[r].scale);
            mesh->visible[r][i] = ProjectExtrudedPoint(mesh->ring_matrix[r], *point, &mesh->pixel[r][i], &mesh->depth[r][i]);
        }
    }

    // The ground footprint's screen winding, for the back-face test. Unknown (0) when part of it is behind the near
    // plane; every face is then drawn, in depth order, as before back-face culling existed.
    mesh->ground_sign = 0.0f;
    Vector2d ground[MAX_SHAPE_VERTICES];
    bool ground_visible = true;
    for (int i = 0; i < count && ground_visible; i++)
    {
        float ground_depth = 0.0f;
        ground_visible = ProjectExtrudedPoint(matrix, vertices[i], &ground[i], &ground_depth);
    }
    if (ground_visible)
    {
        float area = ScreenTwiceArea(ground, count);
        mesh->ground_sign = (area > 0.0f) ? 1.0f : (area < 0.0f ? -1.0f : 0.0f);
    }
    return true;
}

// The four projected corners of face (r, i), in A, B, C, D order. False when a corner is behind the near plane.
static bool ProfileFaceCorners(const ProfileMesh *mesh, int r, int i, Vector2d out[4])
{
    int next = (i + 1) % mesh->count;
    if (!mesh->visible[r][i] || !mesh->visible[r][next] || !mesh->visible[r + 1][next] || !mesh->visible[r + 1][i])
    {
        return false;
    }
    out[0] = mesh->pixel[r][i];
    out[1] = mesh->pixel[r][next];
    out[2] = mesh->pixel[r + 1][next];
    out[3] = mesh->pixel[r + 1][i];
    return true;
}

// Whether face (r, i) should be drawn: its corners are in front of the camera and it faces the camera (or the facing is
// unknown). Edge-on faces (no area on screen) are skipped.
static bool ProfileFaceIsFront(const ProfileMesh *mesh, int r, int i, Vector2d corners[4])
{
    if (!ProfileFaceCorners(mesh, r, i, corners))
    {
        return false;
    }
    float area = ScreenTwiceArea(corners, 4);
    if (mesh->ground_sign == 0.0f)
    {
        return area != 0.0f;
    }
    return (area * mesh->ground_sign) > 0.0f;
}

// Draw one textured face. The face is cut into an n x n grid, each grid point bilinear between the four corners in
// position, height and texture coordinate, and projected on its own through the matrix raised to its height, so the
// texture stays perspective-correct; n grows with the depth change across the face, as for DrawTexturedGroundQuad.
// corner order is A, B, C, D (see the section comment); uv likewise.
static void DrawTexturedProfileFace(const ExtrusionFace *texture, const Vector2d world[4], const float heights[4],
                                    const Vector2d uv[4], const float depths[4], Matrix3x3 matrix, Vector3d up_column,
                                    ColourRgba tint)
{
    const int max_subdivisions = 8;
    float w_min = fminf(fminf(depths[0], depths[1]), fminf(depths[2], depths[3]));
    float w_max = fmaxf(fmaxf(depths[0], depths[1]), fmaxf(depths[2], depths[3]));
    int n = (w_min > 0.0f) ? 1 + (int)(((w_max - w_min) / w_min) * 6.0f) : max_subdivisions;
    if (n > max_subdivisions)
    {
        n = max_subdivisions;
    }

    // Grid point (column c along A -> B, row r up A -> D): bilinear in the four corners.
    Vector2d pixels[9][9];
    Vector2d coords[9][9];
    for (int row = 0; row <= n; row++)
    {
        float t = (float)row / (float)n;
        for (int col = 0; col <= n; col++)
        {
            float s = (float)col / (float)n;
            float wa = (1.0f - s) * (1.0f - t); // weight of A
            float wb = s * (1.0f - t);          // B
            float wc = s * t;                   // C
            float wd = (1.0f - s) * t;          // D
            Vector2d point = {(world[0].x * wa) + (world[1].x * wb) + (world[2].x * wc) + (world[3].x * wd),
                              (world[0].y * wa) + (world[1].y * wb) + (world[2].y * wc) + (world[3].y * wd)};
            float height = (heights[0] * wa) + (heights[1] * wb) + (heights[2] * wc) + (heights[3] * wd);
            pixels[row][col] = TransformCoordinates(RaiseMatrix(matrix, up_column, height), point);
            coords[row][col] = (Vector2d){(uv[0].x * wa) + (uv[1].x * wb) + (uv[2].x * wc) + (uv[3].x * wd),
                                          (uv[0].y * wa) + (uv[1].y * wb) + (uv[2].y * wc) + (uv[3].y * wd)};
        }
    }
    for (int row = 0; row < n; row++)
    {
        for (int col = 0; col < n; col++)
        {
            // Two triangles per cell: (bottom-left, bottom-right, top-right) and (bottom-left, top-right, top-left).
            SubmitPixelTexturedTriangle(texture->texture_id, pixels[row][col], pixels[row][col + 1],
                                        pixels[row + 1][col + 1], coords[row][col], coords[row][col + 1],
                                        coords[row + 1][col + 1], tint);
            SubmitPixelTexturedTriangle(texture->texture_id, pixels[row][col], pixels[row + 1][col + 1],
                                        pixels[row + 1][col], coords[row][col], coords[row + 1][col + 1],
                                        coords[row + 1][col], tint);
        }
    }
}

// A face queued for drawing, sorted far to near.
typedef struct ProfileFace
{
    float depth; // Average matrix w of its corners
    int ring;
    int edge;
} ProfileFace;

// qsort comparator: furthest face first.
static int CompareProfileFaceDepth(const void *a, const void *b)
{
    float depth_a = ((const ProfileFace *)a)->depth;
    float depth_b = ((const ProfileFace *)b)->depth;
    return (depth_a < depth_b) - (depth_a > depth_b);
}

// Brightness of a face from its outward unit normal, for the flat-shaded fallback (the lit-solid shader does the same
// per pixel, in lit_solid.fs): a vertical face gets the wall shade (ambient, plus strength when it faces the sun), an
// upward face blends toward full brightness (the roof's plain fill colour), so with no light (ambient 1, strength 0)
// every face keeps the plain fill colour, as a plain building does.
//
// Cel shading (light->shade_bands >= 2): the shade snaps to that many evenly spaced tones between the darkest a face can
// be (ambient) and full brightness, so a curved solid shows hard bands instead of a gradient.
static float ProfileFaceShade(Vector3d normal, const SceneLight *light)
{
    float horizontal = sqrtf((normal.x * normal.x) + (normal.y * normal.y));
    float facing = (horizontal > 0.000001f)
                       ? ((normal.x * light->toward_sun.x) + (normal.y * light->toward_sun.y)) / horizontal
                       : 0.0f;
    float side = light->ambient + (light->strength * fmaxf(0.0f, facing));
    float shade = side + ((1.0f - side) * fmaxf(0.0f, normal.z));

    float range = 1.0f - light->ambient; // Darkest to brightest; 0 when unlit (every face is already full brightness)
    if (light->shade_bands >= 2 && range > 0.0001f)
    {
        int bands = light->shade_bands;
        float position = fminf(fmaxf((shade - light->ambient) / range, 0.0f), 1.0f); // 0 darkest .. 1 brightest
        int band = (int)(position * (float)bands);
        band = band >= bands ? bands - 1 : band;
        shade = light->ambient + (range * ((float)band / (float)(bands - 1)));
    }
    return shade;
}

// Outward unit normal of face (r, i), for the lit-solid shader's vertices and the flat-shaded fallback: the cross
// product of the face's diagonals (robust when a ring closes to a point), turned to point away from the vertical axis
// through the centre.
static Vector3d ProfileFaceNormal(const ProfileMesh *mesh, int r, int i)
{
    int next = (i + 1) % mesh->count;
    Vector3d a = {mesh->world[r][i].x, mesh->world[r][i].y, mesh->height[r]};
    Vector3d b = {mesh->world[r][next].x, mesh->world[r][next].y, mesh->height[r]};
    Vector3d c = {mesh->world[r + 1][next].x, mesh->world[r + 1][next].y, mesh->height[r + 1]};
    Vector3d d = {mesh->world[r + 1][i].x, mesh->world[r + 1][i].y, mesh->height[r + 1]};
    Vector3d diag_1 = {c.x - a.x, c.y - a.y, c.z - a.z};
    Vector3d diag_2 = {d.x - b.x, d.y - b.y, d.z - b.z};
    Vector3d normal = {(diag_1.y * diag_2.z) - (diag_1.z * diag_2.y), (diag_1.z * diag_2.x) - (diag_1.x * diag_2.z),
                       (diag_1.x * diag_2.y) - (diag_1.y * diag_2.x)};
    float face_x = ((a.x + b.x + c.x + d.x) * 0.25f) - mesh->centre.x;
    float face_y = ((a.y + b.y + c.y + d.y) * 0.25f) - mesh->centre.y;
    if ((normal.x * face_x) + (normal.y * face_y) < 0.0f)
    {
        normal = (Vector3d){-normal.x, -normal.y, -normal.z};
    }
    float length = sqrtf((normal.x * normal.x) + (normal.y * normal.y) + (normal.z * normal.z));
    return length > 0.000001f ? (Vector3d){normal.x / length, normal.y / length, normal.z / length} : normal;
}

// Static working storage for the profile functions (a mesh holds hundreds of points; nothing here re-enters).
static ProfileMesh s_profile_mesh;
static ProfileFace s_profile_faces[(EXTRUSION_MAX_RINGS - 1) * MAX_SHAPE_VERTICES];
static bool s_profile_front[EXTRUSION_MAX_RINGS - 1][MAX_SHAPE_VERTICES]; // Face (r, i) was drawn (front-facing)

// Mesh corner (r, i) as a lit vertex: its pixel, depth (the projective w), world position and surface normal.
static GfxLitVertex ProfileLitVertex(const ProfileMesh *mesh, int r, int i, Vector3d normal, Vector2d uv,
                                     ColourRgba colour)
{
    return (GfxLitVertex){.pixel = mesh->pixel[r][i],
                          .w = mesh->depth[r][i],
                          .world = {mesh->world[r][i].x, mesh->world[r][i].y, mesh->height[r]},
                          .normal = normal,
                          .uv = uv,
                          .colour = colour};
}

// The normal of an outline edge: the average of the outward normals of the faces either side of it (face (r_b, i_b)
// left out when r_b is -1, as for the open base), so a corner edge faces between its two walls.
static Vector3d ProfileEdgeNormal(const ProfileMesh *mesh, int r_a, int i_a, int r_b, int i_b)
{
    Vector3d a = ProfileFaceNormal(mesh, r_a, i_a);
    Vector3d b = (r_b >= 0) ? ProfileFaceNormal(mesh, r_b, i_b) : (Vector3d){0.0f, 0.0f, 0.0f};
    Vector3d sum = {a.x + b.x, a.y + b.y, a.z + b.z};
    float length = sqrtf((sum.x * sum.x) + (sum.y * sum.y) + (sum.z * sum.z));
    return length > 0.000001f ? (Vector3d){sum.x / length, sum.y / length, sum.z / length} : a;
}

// Draw face (r, i) lit per pixel (Gfx_BeginLitSolid is active). Positions and texture coordinates interpolate
// perspective-correctly, so a face is two triangles, except a textured face whose rings differ in size (a taper): its
// texture is laid bilinearly over the trapezoid, so it is cut into a grid to follow that. `uv` is in A, B, C, D order
// (unused without a texture).
static void DrawLitProfileFace(const ProfileMesh *mesh, int r, int i, TextureId texture, const Vector2d uv[4],
                               ColourRgba colour, Matrix3x3 matrix, Vector3d up_column)
{
    const int next = (i + 1) % mesh->count;
    const Vector2d *a = &mesh->world[r][i];
    const Vector2d *b = &mesh->world[r][next];
    const Vector2d *c = &mesh->world[r + 1][next];
    const Vector2d *d = &mesh->world[r + 1][i];
    // The top edge matches the bottom edge's length when the rings are the same size (a straight wall).
    float bottom = ((b->x - a->x) * (b->x - a->x)) + ((b->y - a->y) * (b->y - a->y));
    float top = ((c->x - d->x) * (c->x - d->x)) + ((c->y - d->y) * (c->y - d->y));
    const int n = (texture != INVALID_TEXTURE_ID && fabsf(top - bottom) > 0.0001f * fmaxf(top, bottom)) ? 4 : 1;
    const Vector3d normal = ProfileFaceNormal(mesh, r, i); // One normal for the whole (flat) face
    if (n == 1)
    {
        GfxLitVertex corners[4] = {ProfileLitVertex(mesh, r, i, normal, uv[0], colour),
                                   ProfileLitVertex(mesh, r, next, normal, uv[1], colour),
                                   ProfileLitVertex(mesh, r + 1, next, normal, uv[2], colour),
                                   ProfileLitVertex(mesh, r + 1, i, normal, uv[3], colour)};
        Gfx_DrawLitTriangle(texture, &corners[0], &corners[1], &corners[2]);
        Gfx_DrawLitTriangle(texture, &corners[0], &corners[2], &corners[3]);
        return;
    }

    // Grid point (column along A -> B, row up A -> D): bilinear in the corners' position, height and texture
    // coordinate, projected through the matrix raised to its height.
    GfxLitVertex grid[5][5];
    for (int row = 0; row <= n; row++)
    {
        float t = (float)row / (float)n;
        for (int col = 0; col <= n; col++)
        {
            float s = (float)col / (float)n;
            float wa = (1.0f - s) * (1.0f - t);
            float wb = s * (1.0f - t);
            float wc = s * t;
            float wd = (1.0f - s) * t;
            Vector2d point = {(a->x * wa) + (b->x * wb) + (c->x * wc) + (d->x * wd),
                              (a->y * wa) + (b->y * wb) + (c->y * wc) + (d->y * wd)};
            float height = (mesh->height[r] * (wa + wb)) + (mesh->height[r + 1] * (wc + wd));
            Matrix3x3 raised = RaiseMatrix(matrix, up_column, height);
            grid[row][col] = (GfxLitVertex){
                .pixel = TransformCoordinates(raised, point),
                .w = MatrixW_3x3_Vector2d(raised, point),
                .world = {point.x, point.y, height},
                .normal = normal,
                .uv = {(uv[0].x * wa) + (uv[1].x * wb) + (uv[2].x * wc) + (uv[3].x * wd),
                       (uv[0].y * wa) + (uv[1].y * wb) + (uv[2].y * wc) + (uv[3].y * wd)},
                .colour = colour};
        }
    }
    for (int row = 0; row < n; row++)
    {
        for (int col = 0; col < n; col++)
        {
            Gfx_DrawLitTriangle(texture, &grid[row][col], &grid[row][col + 1], &grid[row + 1][col + 1]);
            Gfx_DrawLitTriangle(texture, &grid[row][col], &grid[row + 1][col + 1], &grid[row + 1][col]);
        }
    }
}

void AddEmissiveMask(const Vector2d *vertices, int count, Matrix3x3 matrix, float brightness)
{
    if (!vertices || count < 3 || count > MAX_SHAPE_VERTICES || brightness <= 0.0f)
    {
        return;
    }
    // On screen first (a vertex behind the camera has no screen position, so nothing is masked).
    Vector2d pixels[MAX_SHAPE_VERTICES];
    for (int i = 0; i < count; i++)
    {
        if (MatrixW_3x3_Vector2d(matrix, vertices[i]) < CAMERA_NEAR_DEPTH_RATIO)
        {
            return;
        }
        pixels[i] = TransformCoordinates(matrix, vertices[i]);
    }
    // The masks are convex fans, so the outline goes in as its triangles.
    int triangles[3 * (MAX_SHAPE_VERTICES - 2)];
    int triangle_count = Polygon_Triangulate(vertices, count, triangles);
    for (int t = 0; t < triangle_count; t++)
    {
        Vector2d corners[3] = {pixels[triangles[3 * t]], pixels[triangles[(3 * t) + 1]], pixels[triangles[(3 * t) + 2]]};
        LightMap_AddMask(corners, 3, brightness);
    }
}

// True when some point light of `light` reaches the polygon: the light against a circle round the polygon's centroid.
static bool PointLightReachesPolygon(const SceneLight *light, const Vector2d *vertices, int count, Vector2d centre)
{
    float extent = 0.0f;
    for (int i = 0; i < count; i++)
    {
        extent = fmaxf(extent, sqrtf(((vertices[i].x - centre.x) * (vertices[i].x - centre.x)) +
                                     ((vertices[i].y - centre.y) * (vertices[i].y - centre.y))));
    }
    for (int i = 0; i < light->point_count; i++)
    {
        const ScenePointLight *point = &light->points[i];
        float reach = point->radius + extent;
        float dx = point->position.x - centre.x;
        float dy = point->position.y - centre.y;
        if ((dx * dx) + (dy * dy) < reach * reach)
        {
            return true;
        }
    }
    return false;
}

void DrawPolygonOutline(const Vector2d *vertices, int count, Matrix3x3 matrix, float height, const SceneLight *light,
                        ColourRgba colour, float line_width)
{
    if (!vertices || count < 2 || line_width <= 0.0f)
    {
        return;
    }
    count = count > MAX_SHAPE_VERTICES ? MAX_SHAPE_VERTICES : count;

    // Lit only when a point light reaches it and every corner is in front of the camera (a plain line is clipped at the
    // near plane instead).
    Vector2d centre = Polygon_AreaCentroid(vertices, count);
    bool lit = light && count >= 3 && PointLightReachesPolygon(light, vertices, count, centre);
    for (int i = 0; lit && i < count; i++)
    {
        lit = MatrixW_3x3_Vector2d(matrix, vertices[i]) >= CAMERA_NEAR_DEPTH_RATIO;
    }
    lit = lit && Gfx_BeginLitSolid(light);
    if (!lit)
    {
        for (int i = 0; i < count; i++)
        {
            DrawTransformedJoinedLine(vertices[i], vertices[(i + 1) % count], matrix, line_width, colour);
        }
        return;
    }

    // Each edge faces straight out from the polygon: at right angles to it, on the side away from the centroid.
    Gfx_BeginLitOutline();
    for (int i = 0; i < count; i++)
    {
        Vector2d a = vertices[i];
        Vector2d b = vertices[(i + 1) % count];
        Vector3d normal = {b.y - a.y, a.x - b.x, 0.0f};
        float length = sqrtf((normal.x * normal.x) + (normal.y * normal.y));
        if (length <= 0.000001f)
        {
            continue; // A repeated corner: no edge
        }
        normal = (Vector3d){normal.x / length, normal.y / length, 0.0f};
        if ((normal.x * (((a.x + b.x) * 0.5f) - centre.x)) + (normal.y * (((a.y + b.y) * 0.5f) - centre.y)) < 0.0f)
        {
            normal = (Vector3d){-normal.x, -normal.y, 0.0f};
        }
        GfxLitVertex start = {.pixel = TransformCoordinates(matrix, a),
                              .w = MatrixW_3x3_Vector2d(matrix, a),
                              .world = {a.x, a.y, height},
                              .normal = normal,
                              .colour = colour};
        GfxLitVertex end = start;
        end.pixel = TransformCoordinates(matrix, b);
        end.w = MatrixW_3x3_Vector2d(matrix, b);
        end.world = (Vector3d){b.x, b.y, height};
        Gfx_DrawLitLine(&start, &end, line_width);
    }
    Gfx_EndLitSolid();
}

// One outline edge from mesh corner (r0, i0) to (r1, i1): a lit line (rim-lit where `normal`, the edge's facing, turns
// to a light) when `lit`, else a plain one.
static void DrawProfileEdge(const ProfileMesh *mesh, bool lit, int r0, int i0, int r1, int i1, Vector3d normal,
                            ColourRgba colour, float line_width)
{
    if (!lit)
    {
        Gfx_DrawJoinedLine(mesh->pixel[r0][i0], mesh->pixel[r1][i1], line_width, colour);
        return;
    }
    GfxLitVertex start = ProfileLitVertex(mesh, r0, i0, normal, ZERO_VECTOR_2D, colour);
    GfxLitVertex end = ProfileLitVertex(mesh, r1, i1, normal, ZERO_VECTOR_2D, colour);
    Gfx_DrawLitLine(&start, &end, line_width);
}

void ExtrudedProfileRing(const Vector2d *vertices, int count, float scale, Vector2d *out)
{
    Vector2d centre = Polygon_AreaCentroid(vertices, count);
    for (int i = 0; i < count; i++)
    {
        out[i] = (Vector2d){centre.x + ((vertices[i].x - centre.x) * scale),
                            centre.y + ((vertices[i].y - centre.y) * scale)};
    }
}

// Draw a profile solid's edges, AFTER all of its faces, so no later face paints over half a line (drawn between the
// faces, a line shared by two faces lost alternate pixels to the nearer face's fill and came out dashed).
//
// Outline (wireframe false): an edge is drawn when it is on the silhouette (a drawn face on one side, a culled face or
// the open bottom on the other), or when it is a crease between two drawn faces of a straight-sided solid (two rings:
// BOX, TAPER). A curved profile's inner edges are left out so it does not read as a wire mesh. The top ring's edges
// are the roof's outline, which the caller draws with the roof; a top ring that closes to a point has zero length.
//
// Wireframe (true): every edge of the mesh, front or back, top ring included; it relies only on the mesh, so it can
// be drawn without the face pass (it does not read s_profile_front).
//
// Lines are line_width screen pixels wide, with round joins so thick edges meet without gaps; a width of 0 (or less)
// draws nothing. With `lit` (inside a lit solid's outline pass) they are rim-lit per pixel by the solid's lights.
static void DrawProfileEdges(const ProfileMesh *mesh, bool wireframe, bool lit, ColourRgba colour, float line_width)
{
    if (line_width <= 0.0f)
    {
        return;
    }
    const int count = mesh->count;
    const bool straight = (mesh->ring_count == 2);
    const int bands = mesh->ring_count - 1;

    // Column edges: the edge up from vertex v, between faces (r, v - 1) and (r, v).
    for (int r = 0; r < bands; r++)
    {
        for (int v = 0; v < count; v++)
        {
            bool draw = wireframe;
            if (!wireframe)
            {
                bool left = s_profile_front[r][(v + count - 1) % count];
                bool right = s_profile_front[r][v];
                draw = (left || right) && (straight || left != right);
            }
            if (draw && mesh->visible[r][v] && mesh->visible[r + 1][v])
            {
                // Facing between the walls either side of the corner (only computed for a lit outline).
                Vector3d normal = lit ? ProfileEdgeNormal(mesh, r, (v + count - 1) % count, r, v) : (Vector3d){0};
                DrawProfileEdge(mesh, lit, r, v, r + 1, v, normal, colour, line_width);
            }
        }
    }

    // Ring edges: the edge along ring r between vertices i and i + 1, between face (r - 1, i) below and (r, i) above.
    // The outline stops below the top ring (left to the roof); the wireframe includes it.
    const int last_ring = wireframe ? mesh->ring_count : bands;
    for (int r = 0; r < last_ring; r++)
    {
        for (int i = 0; i < count; i++)
        {
            int next = (i + 1) % count;
            bool draw = wireframe;
            if (!wireframe)
            {
                bool below = (r > 0) && s_profile_front[r - 1][i];
                bool above = s_profile_front[r][i];
                draw = below != above; // One side drawn, the other culled (or the open base)
            }
            if (draw && mesh->visible[r][i] && mesh->visible[r][next])
            {
                // Facing between the face above and the one below (none below the base ring).
                Vector3d normal = lit ? ProfileEdgeNormal(mesh, r, i, r - 1, i) : (Vector3d){0};
                DrawProfileEdge(mesh, lit, r, i, r, next, normal, colour, line_width);
            }
        }
    }
}

void DrawExtrudedProfileWireframe(const Vector2d *vertices, int count, const ExtrusionRing *rings, int ring_count,
                                  Matrix3x3 matrix, Vector3d up_column, ColourRgba colour)
{
    ProfileMesh *mesh = &s_profile_mesh;
    if (BuildProfileMesh(mesh, vertices, count, rings, ring_count, matrix, up_column))
    {
        DrawProfileEdges(mesh, true, false, colour, 1.0f); // The editor's wireframe is always a plain hairline
    }
}

void ExtrusionTexCoords_Measure(const Vector2d *vertices, int count, const ExtrusionRing *rings, int ring_count,
                                ExtrusionTexCoords *out)
{
    // Along the perimeter: where each column starts (world units), so TILE and WRAP stay continuous round the corners
    // even when neighbouring walls use different textures.
    Vector2d centre = Polygon_AreaCentroid(vertices, count);
    out->count = count;
    out->perimeter = 0.0f;
    float mean_radius = 0.0f;
    for (int i = 0; i < count; i++)
    {
        out->perimeter_start[i] = out->perimeter;
        int next = (i + 1) % count;
        out->perimeter += sqrtf(((vertices[next].x - vertices[i].x) * (vertices[next].x - vertices[i].x)) +
                                ((vertices[next].y - vertices[i].y) * (vertices[next].y - vertices[i].y)));
        mean_radius += sqrtf(((vertices[i].x - centre.x) * (vertices[i].x - centre.x)) +
                             ((vertices[i].y - centre.y) * (vertices[i].y - centre.y)));
    }
    mean_radius /= (float)count;

    // Up the profile: the length walked from the ground to each ring, measured on a footprint of the mean radius, so a
    // texture is spread evenly over a curved profile (a box's walls just measure their height).
    out->arc[0] = 0.0f;
    for (int r = 1; r < ring_count; r++)
    {
        float rise = rings[r].height - rings[r - 1].height;
        float inset = (rings[r].scale - rings[r - 1].scale) * mean_radius;
        out->arc[r] = out->arc[r - 1] + sqrtf((rise * rise) + (inset * inset));
    }
    out->arc_total = out->arc[ring_count - 1] > 0.0f ? out->arc[ring_count - 1] : 1.0f;
}

void ExtrusionTexCoords_Face(const ExtrusionTexCoords *m, const ExtrusionFace *face, int ring, int edge,
                             Vector2d out_uv[4])
{
    // u: STRETCH 0 .. 1 across the column; TILE in tiles along the perimeter; WRAP the fraction of the perimeter walked.
    // v: STRETCH / WRAP 1 at the ground to 0 at the top (the image stands upright); TILE in tiles up the profile
    // (negative going up, so each tile's top is its upper edge; it repeats).
    int next = (edge + 1) % m->count;
    bool tile = face->mapping == EXTRUSION_TEXTURE_TILE && face->tile_size > 0.0f;
    bool wrap = face->mapping == EXTRUSION_TEXTURE_WRAP && m->perimeter > 0.0f;
    float edge_length = (next == 0 ? m->perimeter : m->perimeter_start[next]) - m->perimeter_start[edge];
    float u0 = 0.0f;
    float u1 = 1.0f;
    if (tile)
    {
        u0 = m->perimeter_start[edge] / face->tile_size;
        u1 = (m->perimeter_start[edge] + edge_length) / face->tile_size;
    }
    else if (wrap)
    {
        u0 = m->perimeter_start[edge] / m->perimeter;
        u1 = (m->perimeter_start[edge] + edge_length) / m->perimeter;
    }
    float v0 = tile ? -m->arc[ring] / face->tile_size : 1.0f - (m->arc[ring] / m->arc_total);
    float v1 = tile ? -m->arc[ring + 1] / face->tile_size : 1.0f - (m->arc[ring + 1] / m->arc_total);
    out_uv[0] = (Vector2d){u0, v0};
    out_uv[1] = (Vector2d){u1, v0};
    out_uv[2] = (Vector2d){u1, v1};
    out_uv[3] = (Vector2d){u0, v1};
}
void DrawExtrudedProfile(const Vector2d *vertices, int count, const ExtrusionRing *rings, int ring_count,
                         Matrix3x3 matrix, Vector3d up_column, const ExtrusionLook *look)
{
    ProfileMesh *mesh = &s_profile_mesh;
    if (!look || !look->light || !BuildProfileMesh(mesh, vertices, count, rings, ring_count, matrix, up_column))
    {
        return; // Flat top-down (or nothing to draw): the caller draws the plain footprint.
    }

    // How textures lie on the walls (shared with the 3D view: ExtrusionTexCoords_*).
    ExtrusionTexCoords tex_coords;
    ExtrusionTexCoords_Measure(vertices, count, rings, ring_count, &tex_coords);

    // Queue every front face, then draw far to near. With back faces culled a convex solid is exact. Which faces are
    // front is also kept for the outline pass below.
    int face_count = 0;
    for (int r = 0; r + 1 < ring_count; r++)
    {
        for (int i = 0; i < count; i++)
        {
            Vector2d corners[4];
            s_profile_front[r][i] = ProfileFaceIsFront(mesh, r, i, corners);
            if (!s_profile_front[r][i])
            {
                continue;
            }
            int next = (i + 1) % count;
            s_profile_faces[face_count++] = (ProfileFace){
                .depth = (mesh->depth[r][i] + mesh->depth[r][next] + mesh->depth[r + 1][next] + mesh->depth[r + 1][i]) *
                         0.25f,
                .ring = r,
                .edge = i};
        }
    }
    if (face_count > 1)
    {
        qsort(s_profile_faces, (size_t)face_count, sizeof s_profile_faces[0], CompareProfileFaceDepth);
    }

    // Lit per pixel by the shader when it is available (the sun, the world's darkness and its point lights); otherwise
    // each face is flat-shaded by the sun and the darkness only.
    const bool lit = Gfx_BeginLitSolid(look->light);
    for (int k = 0; k < face_count; k++)
    {
        int r = s_profile_faces[k].ring;
        int i = s_profile_faces[k].edge;
        int next = (i + 1) % count;
        Vector2d corners[4] = {mesh->pixel[r][i], mesh->pixel[r][next], mesh->pixel[r + 1][next], mesh->pixel[r + 1][i]};

        // The face's texture coordinates. u: STRETCH 0 .. 1 across the column; TILE in tiles along the perimeter; WRAP
        // the fraction of the perimeter walked. v: STRETCH / WRAP 1 at the ground to 0 at the top (the image stands
        // upright); TILE in tiles up the profile (negative going up, so each tile's top is its upper edge; it repeats).
        const ExtrusionFace *texture = look->wall_faces ? look->wall_faces[i] : NULL;
        const bool textured = texture && texture->texture_id != INVALID_TEXTURE_ID;
        Vector2d uv[4] = {{0.0f, 0.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}};
        if (textured)
        {
            ExtrusionTexCoords_Face(&tex_coords, texture, r, i, uv);
        }
        // A textured face is tinted; a face with its own colour (an untextured material slot) is painted in it,
        // otherwise in the solid's fill.
        ColourRgba base = textured ? texture->tint : ((texture && texture->colour.a > 0) ? texture->colour : look->fill);

        if (lit)
        {
            Gfx_SetLitCellVariety(texture ? texture->cell_variety : 0.0f); // A matter wall's cells differ in brightness
            DrawLitProfileFace(mesh, r, i, textured ? texture->texture_id : INVALID_TEXTURE_ID, uv, base, matrix,
                               up_column);
        }
        else
        {
            // Flat: the sun's shade for the face's normal, times the world's ambient light (its darkness).
            float shade = ProfileFaceShade(ProfileFaceNormal(mesh, r, i), look->light);
            ColourRgba shaded = {ShadeChannel(base.r, shade * look->light->ambient_red),
                                 ShadeChannel(base.g, shade * look->light->ambient_green),
                                 ShadeChannel(base.b, shade * look->light->ambient_blue), base.a};
            if (textured)
            {
                Vector2d world[4] = {mesh->world[r][i], mesh->world[r][next], mesh->world[r + 1][next],
                                     mesh->world[r + 1][i]};
                float heights[4] = {mesh->height[r], mesh->height[r], mesh->height[r + 1], mesh->height[r + 1]};
                float depths[4] = {mesh->depth[r][i], mesh->depth[r][next], mesh->depth[r + 1][next],
                                   mesh->depth[r + 1][i]};
                DrawTexturedProfileFace(texture, world, heights, uv, depths, matrix, up_column, shaded);
            }
            else
            {
                FillScreenPolygon(corners, 4, shaded);
            }
        }
        // The wall lights itself, so the light map's ground pool is kept off it (an emissive wall gives off its own
        // brightness instead).
        LightMap_AddMask(corners, 4, look->emissive > 0.0f ? look->emissive : 1.0f);
    }
    if (lit)
    {
        Gfx_SetLitCellVariety(0.0f); // The outline edges are not cells
        Gfx_BeginLitOutline();       // The edges below are rim-lit by the same lights
    }

    DrawProfileEdges(mesh, false, lit, look->line, look->line_width);
    if (lit)
    {
        Gfx_EndLitSolid();
    }
}

bool ExtrudedProfileHitTest(const Vector2d *vertices, int count, const ExtrusionRing *rings, int ring_count,
                            Matrix3x3 matrix, Vector3d up_column, Vector2d pixel, float *out_depth)
{
    ProfileMesh *mesh = &s_profile_mesh;
    if (!BuildProfileMesh(mesh, vertices, count, rings, ring_count, matrix, up_column))
    {
        return false;
    }

    bool hit = false;
    // The roof (the top ring, when it has any size): every corner must project, otherwise part of it is behind the
    // camera and it is skipped.
    int top = ring_count - 1;
    if (rings[top].scale > 0.0f)
    {
        bool all_visible = true;
        for (int i = 0; i < count; i++)
        {
            all_visible = all_visible && mesh->visible[top][i];
        }
        hit = all_visible && IsPointInPolygon(pixel, mesh->pixel[top], ZERO_VECTOR_2D, count);
    }
    // Each front face: the shape picked is exactly the shape drawn.
    for (int r = 0; r + 1 < ring_count && !hit; r++)
    {
        for (int i = 0; i < count && !hit; i++)
        {
            Vector2d corners[4];
            hit = ProfileFaceIsFront(mesh, r, i, corners) && IsPointInPolygon(pixel, corners, ZERO_VECTOR_2D, 4);
        }
    }

    if (hit && out_depth)
    {
        // The average ground depth (smaller is nearer), as the box hit test always reported.
        float depth_sum = 0.0f;
        for (int i = 0; i < count; i++)
        {
            depth_sum += MatrixW_3x3_Vector2d(matrix, vertices[i]);
        }
        *out_depth = depth_sum / (float)count;
    }
    return hit;
}
