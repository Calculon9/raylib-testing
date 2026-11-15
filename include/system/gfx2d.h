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

// A line of `width` pixels from `start` to `end`.
void Gfx_DrawLine(Vector2d start, Vector2d end, float width, ColourRgba colour);

// A filled triangle. Winding matters: vertices must be counter-clockwise on screen (y down) or the
// triangle is culled, exactly as the underlying rasteriser behaves. Callers already order theirs.
void Gfx_DrawTriangle(Vector2d a, Vector2d b, Vector2d c, ColourRgba colour);

// An axis-aligned filled rectangle with its top-left corner at `origin`.
void Gfx_DrawRect(Vector2d origin, Vector2d size, ColourRgba colour);

// The outline of an axis-aligned rectangle, `thickness` pixels wide, drawn inside the rectangle.
void Gfx_DrawRectOutline(Vector2d origin, Vector2d size, float thickness, ColourRgba colour);

// A filled circle, and a one-pixel circle outline.
void Gfx_DrawCircle(Vector2d centre, float radius, ColourRgba colour);
void Gfx_DrawCircleOutline(Vector2d centre, float radius, ColourRgba colour);

// A whole texture centred on `centre`, `size` pixels across, rotated about its centre by
// `rotation_degrees` (counter-clockwise positive, as DrawTextureInWorld composes it) and modulated by
// `tint` ({255,255,255,255} = untinted). Silently does nothing when `texture` is unset or unknown.
void Gfx_DrawTexture(TextureId texture, Vector2d centre, Vector2d size, float rotation_degrees, ColourRgba tint);

// Debug text in the engine's default font with its top-left at `position`. `size` is the glyph
// height in pixels and `spacing` the extra gap between glyphs. Embedded '\n' starts a new line.
void Gfx_DrawText(const char *text, Vector2d position, float size, float spacing, ColourRgba colour);

#endif // GFX2D_H
