/**********************************************************************************************
*
GFX3D MODULE
*
The 3D drawing interface, the counterpart of gfx2d.h: lit triangles in 3D with a depth buffer. Engine code builds
geometry and matrices with its own types (cvectors3d.h); only the backend (gfx3d_raylib.c) talks to the graphics
library, as for 2D.
*
A pass: Gfx3d_Begin, then for each world Gfx3d_SetTransform (its local space to pixels, from
Camera_PixelProjection) and Gfx3d_SetLight, its triangles, and Gfx3d_End. Triangles are lit per pixel by the same
lighting as the 2D view's walls (lit_solid.fs: sun, ambient, point lights, cel bands) from their world-local position
and normal, and depth-tested against everything drawn in the pass. The pass draws into whatever the frame is drawing
into (the screen, or a post-process layer), whose 2D pixel transform the backend folds into the final matrix.
*
**********************************************************************************************/
#ifndef GFX3D_H
#define GFX3D_H

#include <stdbool.h>
#include "common/common.h"     // ColourRgba
#include "entities/light.h"    // SceneLight
#include "math/cvectors3d.h"   // Matrix4x4, Vector3d
#include "system/texture_registry.h" // TextureId

// One vertex: a world-local position (z up), the outward normal of its surface, its colour (the tint when textured) and
// its texture coordinate (unused without a texture).
typedef struct Gfx3dVertex
{
    Vector3d position;
    Vector3d normal;
    ColourRgba colour;
    Vector2d uv;
} Gfx3dVertex;

// Start a 3D pass (depth testing and writing on; the depth buffer is the one the frame cleared). False when the 3D
// shader is unavailable (loaded on first use); nothing is then drawn until Gfx3d_End.
bool Gfx3d_Begin(void);

// The transform of the triangles that follow: world-local (x, y, z, 1) to (px * w, py * w, depth, w) in window pixels
// (Camera_PixelProjection times the world's local-to-source matrix).
void Gfx3d_SetTransform(Matrix4x4 local_to_pixel);

// The lighting of the triangles that follow (point lights in the same world-local space as the positions).
void Gfx3d_SetLight(const SceneLight *light);

// Whether the triangles and lines that follow write depth (on by default). Off draws an underlay that is depth-tested
// but leaves the depth buffer alone, so whatever is drawn after paints over it (the universe grid under the worlds).
void Gfx3d_SetDepthWrite(bool enabled);

// How the triangles that follow are combined with what is drawn. The three shadow modes cut one light out of the
// ground where something blocks it, as multi-pass lighting: the ground is drawn lit without that light, its shadow
// regions are marked, the ground is drawn again with only that light (ADD_UNSHADOWED adds it outside the marks), then
// the marks are cleared. The marks live in the target's alpha, so overlapping regions mark a pixel once and the light
// is never taken away twice. Marks are drawn a hair nearer than the ground they lie on (as lines are), and no shadow
// mode writes depth.
typedef enum Gfx3dBlend
{
    GFX3D_BLEND_NORMAL = 0,     // Drawn over what is there (the default)
    GFX3D_BLEND_MARK_SHADOW,    // Colours untouched; the covered pixels are marked as shadowed
    GFX3D_BLEND_ADD_UNSHADOWED, // The colour is added to what is there, except on marked pixels
    GFX3D_BLEND_CLEAR_SHADOW    // Colours untouched; the covered pixels' marks are cleared (opaque again)
} Gfx3dBlend;

// Set the blending of the triangles that follow (GFX3D_BLEND_NORMAL at the start of each pass).
void Gfx3d_SetBlend(Gfx3dBlend blend);

// One triangle (either winding; both sides are drawn), textured from `texture` (modulated by the vertex colours) or plain
// with INVALID_TEXTURE_ID.
void Gfx3d_DrawTriangle(TextureId texture, const Gfx3dVertex *a, const Gfx3dVertex *b, const Gfx3dVertex *c);

// One line (world-local ends) `width` window pixels wide, in its own colour (unlit), depth-tested like the triangles and
// drawn a hair nearer than the surface it lies on, as the 2D view's outlines and grid lines. A line that passes behind
// the camera is cut where it does, so its visible part still shows.
void Gfx3d_DrawLine(Vector3d start, Vector3d end, float width, ColourRgba colour);

// Draw what is pending and end the pass (depth testing off again, so 2D drawing is unaffected).
void Gfx3d_End(void);

// Recompile the 3D shaders (surfaces and lines) from their files (F5). True when both compiled; one that does not keeps
// its running version.
bool Gfx3d_Reload(void);

// Release the shader and its vertex buffer. Call before CloseWindow; safe when nothing was loaded.
void Gfx3d_Shutdown(void);

#endif // GFX3D_H
