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
#include "system/post_process.h"    // PostFX_LineWidth (keeps thin lines visible in the low-res scene)
#include "system/gfx2d.h"           // Gfx_* world drawing API (no direct raylib draw calls here)

Color ToRaylibColor(ColourRgba colour)
{
    return (Color){colour.r, colour.g, colour.b, colour.a};
}

static void TransformLineEndpoints(Vector2d start, Vector2d end, Matrix3x3 tfrm_mtx, Vector2d *out_start, Vector2d *out_end)
{
    // Convert the segment endpoints into pixel space once.
    if (out_start != NULL)
    {
        *out_start = TransformCoordinates(tfrm_mtx, start);
    }

    if (out_end != NULL)
    {
        *out_end = TransformCoordinates(tfrm_mtx, end);
    }
}

void DrawTransformedLineEx(Vector2d start, Vector2d end, Matrix3x3 tfrm_mtx, float line_width, ColourRgba line_colour)
{
    Vector2d line_pixel_origin = {0};
    Vector2d line_pixel_end = {0};
    TransformLineEndpoints(start, end, tfrm_mtx, &line_pixel_origin, &line_pixel_end);

    Gfx_DrawLine(line_pixel_origin, line_pixel_end, PostFX_LineWidth(line_width), line_colour);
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
    TransformLineEndpoints(start, end, tfrm_mtx, &line_pixel_origin, &line_pixel_end);

    // Clip the pixel-space segment to the axis-aligned viewport rectangle. Correct
    // under camera rotation because the clip rect is axis-aligned in pixel space.
    if (!ClipSegmentToRect(&line_pixel_origin, &line_pixel_end, clip_min, clip_max))
    {
        return; // Segment lies entirely outside the viewport; nothing to draw.
    }

    Gfx_DrawLine(line_pixel_origin, line_pixel_end, PostFX_LineWidth(line_width), line_colour);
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
    TransformLineEndpoints(start, end, tfrm_mtx, &line_pixel_origin, &line_pixel_end);

    // Build the arrow geometry in screen space so it stays visible at any zoom.
    Vector2d delta = VectorDiff_2d(line_pixel_end, line_pixel_origin);
    float delta_length = VectorMagnitude_2d(delta);
    if (delta_length < 0.0001f)
    {
        Gfx_DrawLine(line_pixel_origin, line_pixel_end, PostFX_LineWidth(1.0f), line_colour);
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

    // Shaft and the two head strokes, each 2 px (widened to one retro pixel in a low-res scene).
    float stroke_width = PostFX_LineWidth(2.0f);
    Gfx_DrawLine(line_pixel_origin, arrow_base_pixel, stroke_width, line_colour);
    Gfx_DrawLine(line_pixel_end, arrow_left_pixel, stroke_width, line_colour);
    Gfx_DrawLine(line_pixel_end, arrow_right_pixel, stroke_width, line_colour);
}

// Draw a whole texture as a world-space quad (see the A3-limitation note on the declaration in
// draw_primitives.h). Decomposes the affine world->pixel matrix into the position + per-axis size +
// single-rotation model Gfx_DrawTexture understands, then issues one Gfx_DrawTexture call. The gfx2d
// layer is the floor here, exactly as Gfx_DrawLine is for the vector primitives above.
void DrawTextureInWorld(TextureId texture_id, Vector2d world_centre, Vector2d world_size,
                        Matrix3x3 space_to_pixel_mtx, ColourRgba tint, float world_rotation_radians)
{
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