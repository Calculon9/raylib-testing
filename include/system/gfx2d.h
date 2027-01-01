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
#include "math/cvectors2d.h"           // Vector2d
#include "resources/texture_registry.h" // TextureId
#include "entities/light.h"          // SceneLight (the lighting of a lit solid)

// A line of `width` pixels from `start` to `end`; inside a low-res layer its width follows the rule in math/line_raster.h
// (a whole number of retro pixels along its dominant axis, never fewer than one), set up by Gfx2d_SetLineSampling.
void Gfx2d_DrawLine(Vector2d start, Vector2d end, float width, ColourRgba colour);

// As Gfx2d_DrawLine, plus a round join: a filled dot as wide as the line at each end. A thick line is a flat-ended
// rectangle, so where two of them meet at an angle the outside of the corner is left open; the dots fill it whatever
// the angle and whichever pass drew the neighbouring line. Lines thinner than GFX_ROUND_JOIN_MIN_WIDTH get no dots
// (the gap is not visible there). For outlines; a translucent colour would show the overlaps darker.
#define GFX_ROUND_JOIN_MIN_WIDTH 1.5f
void Gfx2d_DrawJoinedLine(Vector2d start, Vector2d end, float width, ColourRgba colour);

// A filled triangle. Winding matters: vertices must be counter-clockwise on screen (y down) or the
// triangle is culled, exactly as the underlying rasteriser behaves. Callers already order theirs.
void Gfx2d_DrawTriangle(Vector2d a, Vector2d b, Vector2d c, ColourRgba colour);

// A filled triangle whose colour blends smoothly between the colours at its three corners. Either winding is accepted
// (a clockwise triangle is turned round), so callers need not order the corners.
void Gfx2d_DrawTriangleColours(Vector2d a, Vector2d b, Vector2d c, ColourRgba colour_a, ColourRgba colour_b,
                             ColourRgba colour_c);

// An axis-aligned filled rectangle with its top-left corner at `origin`.
void Gfx2d_DrawRect(Vector2d origin, Vector2d size, ColourRgba colour);

// The outline of an axis-aligned rectangle, `thickness` pixels wide (never thinner than the line
// floor), drawn inside the rectangle.
void Gfx2d_DrawRectOutline(Vector2d origin, Vector2d size, float thickness, ColourRgba colour);

// A filled circle, and a one-pixel circle outline.
void Gfx2d_DrawCircle(Vector2d centre, float radius, ColourRgba colour);
void Gfx2d_DrawCircleOutline(Vector2d centre, float radius, ColourRgba colour);

// A whole texture centred on `centre`, `size` pixels across, rotated about its centre by
// `rotation_degrees` (counter-clockwise positive, as DrawTextureInWorld composes it) and modulated by
// `tint` ({255,255,255,255} = untinted). Silently does nothing when `texture` is unset or unknown.
void Gfx2d_DrawTexture(TextureId texture, Vector2d centre, Vector2d size, float rotation_degrees, ColourRgba tint);

// A textured quad with arbitrary pixel corners, for surfaces that are not an upright rotated
// rectangle (e.g. ground seen in perspective). The corners are given in the order top-left,
// bottom-left, bottom-right, top-right as they appear ON SCREEN for an unmirrored image: that order
// must stay counter-clockwise on screen (y down) or the quad is culled, as with Gfx2d_DrawTriangle.
// (u0, v0) - (u1, v1) selects the part of the texture to map, in 0..1 texture coordinates, with
// v0 at the top. Texture coordinates are interpolated linearly across the quad (no perspective
// correction), so callers draw a strongly foreshortened surface as several small quads.
// Silently does nothing when `texture` is unset or unknown.
void Gfx2d_DrawTexturedQuad(TextureId texture, Vector2d top_left, Vector2d bottom_left,
                          Vector2d bottom_right, Vector2d top_right,
                          float u0, float v0, float u1, float v1, ColourRgba tint);

// A textured triangle with pixel corners a, b, c and their texture coordinates uv_a, uv_b, uv_c (0..1 covers the
// texture once; values outside repeat it, as the texture wraps). Winding matters exactly as for Gfx2d_DrawTriangle:
// counter-clockwise on screen (y down) or it is culled. Texture coordinates interpolate linearly across the triangle,
// so callers split a strongly foreshortened surface into smaller triangles. Silently does nothing when `texture` is
// unset or unknown.
void Gfx2d_DrawTexturedTriangle(TextureId texture, Vector2d a, Vector2d b, Vector2d c,
                              Vector2d uv_a, Vector2d uv_b, Vector2d uv_c, ColourRgba tint);

// ---- Lit solids ------------------------------------------------------------------------------
// An extruded solid's walls and outline edges lit per pixel by a shader (resources/shaders/lit_solid.*): the sun, the
// world's ambient light and its point lights (SceneLight), so a lamp lights exactly the part of a wall it reaches.
// Every vertex carries its window pixel, the projective w of its point (its perspective divide, so positions and
// texture coordinates interpolate perspective-correctly), its world-local position (x, y, height) and the outward
// normal of its surface.
//
// Use: Gfx2d_BeginLitSolid, the wall triangles (Gfx2d_DrawLitTriangle), then Gfx2d_BeginLitOutline and its edges
// (Gfx2d_DrawLitLine), then Gfx2d_EndLitSolid. Each solid is one or two draw calls (one more per texture change). Either
// winding is accepted. Begin returns false when the shader is unavailable (it is loaded on first use; GLSL 330 desktop
// only); the caller then draws its plain flat-shaded form.
typedef struct GfxLitVertex
{
    Vector2d pixel;     // Window pixel
    float w;            // The projective w of the point (> 0: in front of the camera)
    Vector3d world;     // World-local x, y and height above the ground
    Vector3d normal;    // Outward unit normal of the surface: the face's, or for an outline edge its faces' average
    Vector2d uv;        // Texture coordinate (unused without a texture)
    ColourRgba colour;  // Surface colour: the wall's fill or texture tint, or the outline colour
} GfxLitVertex;

// Start a lit solid lit by `light` (its point lights must be in the solid's world, at most SCENE_MAX_POINT_LIGHTS = 8,
// the shader's array size).
bool Gfx2d_BeginLitSolid(const SceneLight *light);
// A wall triangle, textured from `texture` (modulated by the vertex colours) or plain with INVALID_TEXTURE_ID.
void Gfx2d_DrawLitTriangle(TextureId texture, const GfxLitVertex *a, const GfxLitVertex *b, const GfxLitVertex *c);
// Set the matter-cell variety of the wall triangles that follow (0 at the start of each solid): above 0, each cell (the
// whole part of the texture coordinates, which a matter wall tiles in cells) is brightened or darkened by up to half of
// it, as in the 3D view (lit_solid.fs). 0 draws as before.
void Gfx2d_SetLitCellVariety(float amount);
// From here the solid's outline edges: lit lines whose colour is rim-lit where they face a light.
void Gfx2d_BeginLitOutline(void);
// A rim-lit outline edge `width` pixels wide (never thinner than the line floor), with round joins as
// Gfx2d_DrawJoinedLine. Every pixel takes the position of the endpoint it is drawn from, interpolated along the line.
void Gfx2d_DrawLitLine(const GfxLitVertex *start, const GfxLitVertex *end, float width);
void Gfx2d_EndLitSolid(void);
// Recompile the lit-solid shader from its files. True when it compiled (and now runs); false keeps the running version.
// Call between frames' solids (not inside Gfx2d_BeginLitSolid .. Gfx2d_EndLitSolid).
bool Gfx2d_ReloadLitSolids(void);
// Release the shader and its vertex buffer. Call before CloseWindow; safe when nothing was loaded.
void Gfx2d_ShutdownLitSolids(void);

// Debug text in the engine's default font with its top-left at `position`. `size` is the glyph
// height in pixels and `spacing` the extra gap between glyphs. Embedded '\n' starts a new line.
void Gfx2d_DrawText(const char *text, Vector2d position, float size, float spacing, ColourRgba colour);

// The window pixels between the sample points of the layer being drawn (a retro pixel, along x and y) from now on, or 0
// (not a low-res layer: lines keep the width they ask for). Every line, in the 2D and the 3D view, takes its width from
// Gfx2d_LineWidthFor, which applies the rule in math/line_raster.h with this spacing. The post-process pass sets it when a
// low-res layer opens and back to 0 when it closes.
void Gfx2d_SetLineSampling(Vector2d sample_px);
// The width to draw a line of requested width `requested` at, between window-pixel points `start` and `end`.
float Gfx2d_LineWidthFor(float requested, Vector2d start, Vector2d end);
// The sample spacing set by Gfx2d_SetLineSampling (0 = not a low-res layer), for the 3D view's lines, which project their
// own ends and call LineRasterWidth with it.
Vector2d Gfx2d_GetLineSampling(void);

// Clip every later draw to the window-pixel rectangle at `origin`, `size` pixels across, until
// Gfx2d_EndClip. Used to keep the world layer inside the game viewport. One clip at a time (no nesting).
void Gfx2d_BeginClip(Vector2d origin, Vector2d size);
void Gfx2d_EndClip(void);

// Temporarily lift the active clip and put it back again, for code that draws into an off-screen
// target (whose pixels do not line up with the window) or sets its own clip. Both are no-ops when no
// clip is active, so callers need not know whether one is.
void Gfx2d_SuspendClip(void);
void Gfx2d_ResumeClip(void);

#endif // GFX2D_H
