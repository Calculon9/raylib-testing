/**********************************************************************************************
*
*   GFX2D MODULE
*
*   The engine's own 2D drawing API for the world layer. Callers pass engine types only (Vector2d,
*   ColourRgba, TextureId) in window-pixel coordinates, and never touch the graphics library.
*   gfx2d_raylib.c implements it today; replacing the graphics library means re-implementing that one
*   file. Higher layers (draw_primitives.c, world_renderer.c, universe_renderer.c, the geometry
*   editor) draw through this API and carry no raylib draw calls.
*
*   Colours are straight (non-premultiplied) RGBA and alpha-blended over what is already drawn.
*
**********************************************************************************************/
#ifndef GFX2D_H
#define GFX2D_H

#include "common/common.h"           // ColourRgba
#include "math/cvectors.h"           // Vector2d
#include "system/texture_registry.h" // TextureId

// A line of `width` pixels from `start` to `end` (never thinner than the floor set by Gfx_SetMinLineWidth).
void Gfx_DrawLine(Vector2d start, Vector2d end, float width, ColourRgba colour);

// As Gfx_DrawLine, plus a round join: a filled dot as wide as the line at each end. A thick line is a flat-ended
// rectangle, so where two of them meet at an angle the outside of the corner is left open; the dots fill it whatever
// the angle and whichever pass drew the neighbouring line. Lines thinner than GFX_ROUND_JOIN_MIN_WIDTH get no dots
// (the gap is not visible there). For outlines; a translucent colour would show the overlaps darker.
#define GFX_ROUND_JOIN_MIN_WIDTH 1.5f
void Gfx_DrawJoinedLine(Vector2d start, Vector2d end, float width, ColourRgba colour);

// A filled triangle. Winding matters: vertices must be counter-clockwise on screen (y down) or the
// triangle is culled, exactly as the underlying rasteriser behaves. Callers already order theirs.
void Gfx_DrawTriangle(Vector2d a, Vector2d b, Vector2d c, ColourRgba colour);

// A filled triangle whose colour blends smoothly between the colours at its three corners. Either winding is accepted
// (a clockwise triangle is turned round), so callers need not order the corners.
void Gfx_DrawTriangleColours(Vector2d a, Vector2d b, Vector2d c, ColourRgba colour_a, ColourRgba colour_b,
                             ColourRgba colour_c);

// An axis-aligned filled rectangle with its top-left corner at `origin`.
void Gfx_DrawRect(Vector2d origin, Vector2d size, ColourRgba colour);

// The outline of an axis-aligned rectangle, `thickness` pixels wide (never thinner than the line
// floor), drawn inside the rectangle.
void Gfx_DrawRectOutline(Vector2d origin, Vector2d size, float thickness, ColourRgba colour);

// A filled circle, and a one-pixel circle outline.
void Gfx_DrawCircle(Vector2d centre, float radius, ColourRgba colour);
void Gfx_DrawCircleOutline(Vector2d centre, float radius, ColourRgba colour);

// A whole texture centred on `centre`, `size` pixels across, rotated about its centre by
// `rotation_degrees` (counter-clockwise positive, as DrawTextureInWorld composes it) and modulated by
// `tint` ({255,255,255,255} = untinted). Silently does nothing when `texture` is unset or unknown.
void Gfx_DrawTexture(TextureId texture, Vector2d centre, Vector2d size, float rotation_degrees, ColourRgba tint);

// A textured quad with arbitrary pixel corners, for surfaces that are not an upright rotated
// rectangle (e.g. ground seen in perspective). The corners are given in the order top-left,
// bottom-left, bottom-right, top-right as they appear ON SCREEN for an unmirrored image: that order
// must stay counter-clockwise on screen (y down) or the quad is culled, as with Gfx_DrawTriangle.
// (u0, v0) - (u1, v1) selects the part of the texture to map, in 0..1 texture coordinates, with
// v0 at the top. Texture coordinates are interpolated linearly across the quad (no perspective
// correction), so callers draw a strongly foreshortened surface as several small quads.
// Silently does nothing when `texture` is unset or unknown.
void Gfx_DrawTexturedQuad(TextureId texture, Vector2d top_left, Vector2d bottom_left,
                          Vector2d bottom_right, Vector2d top_right,
                          float u0, float v0, float u1, float v1, ColourRgba tint);

// A textured triangle with pixel corners a, b, c and their texture coordinates uv_a, uv_b, uv_c (0..1 covers the
// texture once; values outside repeat it, as the texture wraps). Winding matters exactly as for Gfx_DrawTriangle:
// counter-clockwise on screen (y down) or it is culled. Texture coordinates interpolate linearly across the triangle,
// so callers split a strongly foreshortened surface into smaller triangles. Silently does nothing when `texture` is
// unset or unknown.
void Gfx_DrawTexturedTriangle(TextureId texture, Vector2d a, Vector2d b, Vector2d c,
                              Vector2d uv_a, Vector2d uv_b, Vector2d uv_c, ColourRgba tint);

// Debug text in the engine's default font with its top-left at `position`. `size` is the glyph
// height in pixels and `spacing` the extra gap between glyphs. Embedded '\n' starts a new line.
void Gfx_DrawText(const char *text, Vector2d position, float size, float spacing, ColourRgba colour);

// The thinnest line, in pixels, that Gfx_DrawLine and Gfx_DrawRectOutline draw from now on; thinner requests are
// widened to it. The post-process pass raises it to one retro pixel inside a low-res layer, where a thinner line would
// fall between pixel centres and vanish, and sets it back to 0 (no floor) afterwards.
void Gfx_SetMinLineWidth(float width);

// Clip every later draw to the window-pixel rectangle at `origin`, `size` pixels across, until
// Gfx_EndClip. Used to keep the world layer inside the game viewport. One clip at a time (no nesting).
void Gfx_BeginClip(Vector2d origin, Vector2d size);
void Gfx_EndClip(void);

// Temporarily lift the active clip and put it back again, for code that draws into an off-screen
// target (whose pixels do not line up with the window) or sets its own clip. Both are no-ops when no
// clip is active, so callers need not know whether one is.
void Gfx_SuspendClip(void);
void Gfx_ResumeClip(void);

#endif // GFX2D_H
