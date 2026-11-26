/**********************************************************************************************
*
DRAW PRIMITIVES MODULE
*
**********************************************************************************************/
#include "system/draw_primitives.h"

#include <math.h> // atan2f

#include "raylib.h"
#include "camera/camera.h"
#include "math/geometry.h"
#include "system/texture_registry.h" // TextureRegistry_Get
#include "system/gfx2d.h"           // Gfx_* world drawing API (no direct raylib draw calls here)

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

void DrawTransformedLineEx(Vector2d start, Vector2d end, Matrix3x3 tfrm_mtx, float line_width, ColourRgba line_colour)
{
    Vector2d line_pixel_origin = {0};
    Vector2d line_pixel_end = {0};
    if (!TransformLineEndpoints(start, end, tfrm_mtx, &line_pixel_origin, &line_pixel_end))
    {
        return; // Entirely behind the camera.
    }

    Gfx_DrawLine(line_pixel_origin, line_pixel_end, line_width, line_colour);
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
static void DrawTexturedGroundQuad(TextureId texture_id, Vector2d top_left, Vector2d top_right,
                                   Vector2d bottom_left, Matrix3x3 tfrm_mtx, ColourRgba tint)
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

            float u0 = (float)col / (float)cells;
            float u1 = (float)(col + 1) / (float)cells;
            float v0 = (float)row / (float)cells;
            float v1 = (float)(row + 1) / (float)cells;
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
        DrawTexturedGroundQuad(texture_id, top_left, top_right, bottom_left, space_to_pixel_mtx, tint);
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
    float angle_deg = (atan2f(basis_u.y, basis_u.x) + world_rotation_radians) * (180.0f / PI);

    // Whole texture, centred on the pixel centre and rotating about it. The gfx2d layer resolves the
    // handle and silently skips an unset/unknown texture (its load failure was logged once already).
    Gfx_DrawTexture(texture_id, pixel_centre, (Vector2d){pixel_w, pixel_h}, angle_deg, tint);
}

// Work out where a standing sprite lands on screen under a PROJECTIVE (tilted camera) matrix: the
// projected feet, the sprite's pixel size and its depth. Returns false for an affine matrix (no
// depth, nothing stands up) or a sprite on/behind the near plane. Shared by drawing and picking so
// the two can never disagree about where a sprite is.
//
// Pixels per world unit at depth: along an ISO-DEPTH ground direction (one perpendicular to the
// gradient of w, which is the screen-horizontal direction) the projection is just a scale of 1/w, so
// the screen distance between two ground points a unit apart on that line is the scale we want.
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

    // Unit vector along the iso-depth line: perpendicular to the w gradient (col1.z, col2.z).
    Vector2d gradient = {space_to_pixel_mtx.col1.z, space_to_pixel_mtx.col2.z};
    float gradient_length = VectorMagnitude_2d(gradient);
    Vector2d iso_direction = gradient_length > 0.000001f
                                 ? (Vector2d){-gradient.y / gradient_length, gradient.x / gradient_length}
                                 : (Vector2d){1.0f, 0.0f};

    Vector2d side_a = TransformCoordinates(space_to_pixel_mtx,
                                           VectorSum_2d(ground_position, VectorScale_2d(iso_direction, 0.5f)));
    Vector2d side_b = TransformCoordinates(space_to_pixel_mtx,
                                           VectorSum_2d(ground_position, VectorScale_2d(iso_direction, -0.5f)));
    float pixels_per_unit = VectorMagnitude_2d(VectorDiff_2d(side_a, side_b));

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

// Project every footprint vertex at ground level and at the roof (the matrix raised by height). A vertex is visible
// only when both of its projections are in front of the near plane. Fills ground, top, depth (the ground w) and
// visible, one entry per vertex, and returns true when every vertex is visible.
static bool ProjectExtrudedFootprint(const Vector2d *vertices, int count, float height, Matrix3x3 matrix,
                                     Vector3d up_column, Vector2d *ground, Vector2d *top, float *depth, bool *visible)
{
    Matrix3x3 roof = RaiseMatrix(matrix, up_column, height);
    bool all_visible = true;
    for (int i = 0; i < count; i++)
    {
        float top_depth = 0.0f;
        visible[i] = ProjectExtrudedPoint(matrix, vertices[i], &ground[i], &depth[i]) &&
                     ProjectExtrudedPoint(roof, vertices[i], &top[i], &top_depth);
        all_visible = all_visible && visible[i];
    }
    return all_visible;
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

// Draw one wall with a texture: the wall from footprint point `start` to `end`, ground to `height`, is cut into an
// n x n grid in (along the edge, up the wall) and every grid point is projected on its own (a point at height h
// projects through the matrix raised by h), so the texture stays perspective-correct. n grows with the depth change
// across the wall, as for DrawTexturedGroundQuad. u runs from u_start to u_end along the edge and v from v_ground at
// the ground to v_top at the top. Callers have already rejected walls with a corner behind the near plane.
static void DrawTexturedWall(const ExtrusionTexture *texture, Vector2d start, Vector2d end, float height, Matrix3x3 matrix,
                             Vector3d up_column, float u_start, float u_end, float v_ground, float v_top, ColourRgba tint)
{
    const int max_subdivisions = 8;
    Matrix3x3 roof = RaiseMatrix(matrix, up_column, height);
    float w[4] = {MatrixW_3x3_Vector2d(matrix, start), MatrixW_3x3_Vector2d(matrix, end),
                  MatrixW_3x3_Vector2d(roof, start), MatrixW_3x3_Vector2d(roof, end)};
    float w_min = fminf(fminf(w[0], w[1]), fminf(w[2], w[3]));
    float w_max = fmaxf(fmaxf(w[0], w[1]), fmaxf(w[2], w[3]));
    int n = (w_min > 0.0f) ? 1 + (int)(((w_max - w_min) / w_min) * 6.0f) : max_subdivisions;
    if (n > max_subdivisions)
    {
        n = max_subdivisions;
    }

    // Grid points: column c along the edge, row r up the wall, projected through the matrix raised to that row's height.
    Vector2d pixels[9][9];
    for (int r = 0; r <= n; r++)
    {
        Matrix3x3 row_matrix = RaiseMatrix(matrix, up_column, height * (float)r / (float)n);
        for (int c = 0; c <= n; c++)
        {
            float t = (float)c / (float)n;
            Vector2d point = {start.x + ((end.x - start.x) * t), start.y + ((end.y - start.y) * t)};
            pixels[r][c] = TransformCoordinates(row_matrix, point);
        }
    }
    for (int r = 0; r < n; r++)
    {
        float v0 = v_ground + ((v_top - v_ground) * (float)r / (float)n);
        float v1 = v_ground + ((v_top - v_ground) * (float)(r + 1) / (float)n);
        for (int c = 0; c < n; c++)
        {
            float u0 = u_start + ((u_end - u_start) * (float)c / (float)n);
            float u1 = u_start + ((u_end - u_start) * (float)(c + 1) / (float)n);
            // Two triangles per cell: (bottom-left, bottom-right, top-right) and (bottom-left, top-right, top-left).
            SubmitPixelTexturedTriangle(texture->texture_id, pixels[r][c], pixels[r][c + 1], pixels[r + 1][c + 1],
                                        (Vector2d){u0, v0}, (Vector2d){u1, v0}, (Vector2d){u1, v1}, tint);
            SubmitPixelTexturedTriangle(texture->texture_id, pixels[r][c], pixels[r + 1][c + 1], pixels[r + 1][c],
                                        (Vector2d){u0, v0}, (Vector2d){u1, v1}, (Vector2d){u0, v1}, tint);
        }
    }
}

void DrawExtrudedWalls(const Vector2d *vertices, int count, float height, Matrix3x3 matrix, Vector3d up_column,
                       ColourRgba fill, ColourRgba line, const SceneLight *light,
                       const ExtrusionTexture *const *wall_textures)
{
    if (!vertices || count < 3 || count > MAX_SHAPE_VERTICES || !(height > 0.0f) || !MatrixIsProjective(matrix))
    {
        return; // Flat top-down (or nothing to draw): the caller draws the plain footprint.
    }

    Vector2d ground[MAX_SHAPE_VERTICES];
    Vector2d top[MAX_SHAPE_VERTICES];
    float depth[MAX_SHAPE_VERTICES] = {0};
    bool visible[MAX_SHAPE_VERTICES];
    ProjectExtrudedFootprint(vertices, count, height, matrix, up_column, ground, top, depth, visible);

    // Walls far to near (the nearest drawn last). For a convex footprint the roof and the near walls then cover every
    // wall that faces away, so no back-face test is needed; the roof itself is drawn by the caller afterwards.
    int order[MAX_SHAPE_VERTICES];
    for (int i = 0; i < count; i++)
    {
        order[i] = i;
    }
    for (int i = 1; i < count; i++) // Insertion sort, descending by the average depth of the wall's ground ends.
    {
        int wall = order[i];
        float wall_depth = depth[wall] + depth[(wall + 1) % count];
        int j = i - 1;
        while (j >= 0 && (depth[order[j]] + depth[(order[j] + 1) % count]) < wall_depth)
        {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = wall;
    }

    // The footprint's winding (the sign of its area) tells which side of each edge is outside.
    float orientation = Polygon_SignedArea(vertices, count) >= 0.0f ? 1.0f : -1.0f;

    // Where each wall starts along the perimeter (world units), so TILE and WRAP stay continuous round the corners,
    // even when neighbouring walls use different textures.
    float perimeter_start[MAX_SHAPE_VERTICES];
    float perimeter = 0.0f;
    for (int i = 0; i < count; i++)
    {
        perimeter_start[i] = perimeter;
        int next = (i + 1) % count;
        perimeter += sqrtf(((vertices[next].x - vertices[i].x) * (vertices[next].x - vertices[i].x)) +
                           ((vertices[next].y - vertices[i].y) * (vertices[next].y - vertices[i].y)));
    }
    float line_width = 1.0f;
    for (int k = 0; k < count; k++)
    {
        int i = order[k];
        int next = (i + 1) % count;
        if (!visible[i] || !visible[next])
        {
            continue;
        }

        // Outward edge normal (for either winding), then a simple one-light shade.
        float edge_x = vertices[next].x - vertices[i].x;
        float edge_y = vertices[next].y - vertices[i].y;
        float edge_length = sqrtf((edge_x * edge_x) + (edge_y * edge_y));
        float facing = 0.0f;
        if (edge_length > 0.000001f)
        {
            float normal_x = orientation * edge_y / edge_length;
            float normal_y = -orientation * edge_x / edge_length;
            facing = (normal_x * light->toward_sun.x) + (normal_y * light->toward_sun.y);
        }
        // One directional light: a wall facing away gets the ambient level, a wall facing the sun gains strength.
        float shade = light->ambient + (light->strength * fmaxf(0.0f, facing));
        ColourRgba wall_colour = {ShadeChannel(fill.r, shade), ShadeChannel(fill.g, shade), ShadeChannel(fill.b, shade),
                                  fill.a};

        // This wall's texture, if any (wall_textures[i] NULL, or no array at all, is the plain fill colour).
        const ExtrusionTexture *texture = wall_textures ? wall_textures[i] : NULL;
        bool textured = texture && texture->texture_id != INVALID_TEXTURE_ID;
        bool tile = textured && texture->mapping == EXTRUSION_TEXTURE_TILE && texture->tile_size > 0.0f;
        bool wrap = textured && texture->mapping == EXTRUSION_TEXTURE_WRAP;
        if (textured)
        {
            // The texture, darkened by the same shade a plain wall gets. STRETCH: one copy per wall (u 0..1, v 1 at
            // the ground to 0 at the top, so the image stands upright). TILE: u in tiles along the perimeter and v in
            // tiles up from the ground (negative going up, so each tile's top is its upper edge; the texture repeats).
            // WRAP: u is the fraction of the perimeter walked, so one copy goes round the building; v as STRETCH.
            ColourRgba tint = {ShadeChannel(texture->tint.r, shade), ShadeChannel(texture->tint.g, shade),
                               ShadeChannel(texture->tint.b, shade), texture->tint.a};
            float u_start = 0.0f;
            float u_end = 1.0f;
            if (tile)
            {
                u_start = perimeter_start[i] / texture->tile_size;
                u_end = (perimeter_start[i] + edge_length) / texture->tile_size;
            }
            else if (wrap && perimeter > 0.0f)
            {
                u_start = perimeter_start[i] / perimeter;
                u_end = (perimeter_start[i] + edge_length) / perimeter;
            }
            float v_ground = tile ? 0.0f : 1.0f;
            float v_top = tile ? -height / texture->tile_size : 0.0f;
            DrawTexturedWall(texture, vertices[i], vertices[next], height, matrix, up_column, u_start, u_end, v_ground,
                             v_top, tint);
        }
        else
        {
            Vector2d quad[4] = {ground[i], ground[next], top[next], top[i]};
            FillScreenPolygon(quad, 4, wall_colour);
        }

        // Outline: the base of the wall and its near vertical edge, in the entity's line colour.
        Gfx_DrawLine(ground[i], ground[next], line_width, line);
        Gfx_DrawLine(ground[i], top[i], line_width, line);
    }
}

bool ExtrudedPolygonHitTest(const Vector2d *vertices, int count, float height, Matrix3x3 matrix, Vector3d up_column,
                            Vector2d pixel, float *out_depth)
{
    if (!vertices || count < 3 || count > MAX_SHAPE_VERTICES || !(height > 0.0f) || !MatrixIsProjective(matrix))
    {
        return false;
    }

    Vector2d ground[MAX_SHAPE_VERTICES];
    Vector2d top[MAX_SHAPE_VERTICES];
    float depth[MAX_SHAPE_VERTICES] = {0};
    bool visible[MAX_SHAPE_VERTICES];
    bool all_visible = ProjectExtrudedFootprint(vertices, count, height, matrix, up_column, ground, top, depth, visible);
    float depth_sum = 0.0f;
    for (int i = 0; i < count; i++)
    {
        depth_sum += depth[i];
    }

    bool hit = false;
    // The roof: every vertex must project, otherwise part of the building is behind the camera and is skipped.
    if (all_visible && IsPointInPolygon(pixel, top, ZERO_VECTOR_2D, count))
    {
        hit = true;
    }
    // Each wall quad.
    for (int i = 0; i < count && !hit; i++)
    {
        int next = (i + 1) % count;
        if (!visible[i] || !visible[next])
        {
            continue;
        }
        Vector2d quad[4] = {ground[i], ground[next], top[next], top[i]};
        hit = IsPointInPolygon(pixel, quad, ZERO_VECTOR_2D, 4);
    }

    if (hit && out_depth)
    {
        *out_depth = depth_sum / (float)count;
    }
    return hit;
}
