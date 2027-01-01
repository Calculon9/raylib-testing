/**********************************************************************************************
*
GFX3D MODULE
*
The 3D drawing interface, the counterpart of gfx2d.h: lit triangles in 3D with a depth buffer. Engine code builds
geometry and matrices with its own types (cvectors3d.h); only the backend (gfx3d_raylib.c) talks to the graphics
library, as for 2D.
*
The sun's shadow map is a separate depth-only pass before the frame's passes (Gfx3d_BeginSunShadow, below); a pass then
reads it through Gfx3d_SetSunShadow. The shader's new sun uniforms (elevation shading, shadow lookup) are set only by
this backend, so the 2D view's use of lit_solid.fs is unchanged. The point lights' shadow maps (Gfx3d_BeginPointShadows) are
a second pass of the same kind, run just after it.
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
#include "resources/texture_registry.h" // TextureId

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
// Set the matter-cell variety of the triangles that follow (0 at the start of each pass): above 0, each cell (the whole
// part of the texture coordinates, which a matter quad counts in cells) is brightened or darkened by up to half of it,
// by a hash of the cell, fading out where a cell is near a pixel on screen. 0 draws as before.
void Gfx3d_SetCellVariety(float amount);

// One triangle (either winding; both sides are drawn), textured from `texture` (modulated by the vertex colours) or plain
// with INVALID_TEXTURE_ID.
void Gfx3d_DrawTriangle(TextureId texture, const Gfx3dVertex *a, const Gfx3dVertex *b, const Gfx3dVertex *c);

// ---- Retained meshes ----------------------------------------------------------------------------------------------------
// Gfx3d_DrawTriangle builds and uploads a body's triangles every frame, in every pass (the colour pass, the sun's map and
// each face of a point light's atlas). A body whose shape rarely changes is better drawn from a RETAINED mesh: its triangles,
// in the body's own space, are built and uploaded once (and again only when the shape, the look or the colours change), then
// drawn each time with one matrix that places the body in its world. The mesh draws in the colour pass and in both shadow
// passes exactly as the same triangles through Gfx3d_DrawTriangle would (lighting, blending, shadows, cell variety and the
// texture are the same), so the caller keeps its own outlines, selection and culling.
typedef struct Gfx3dMesh Gfx3dMesh;
// A new, empty mesh (it makes its GPU buffers on the first Gfx3dMesh_End). NULL when out of memory.
Gfx3dMesh *Gfx3dMesh_Create(void);
// Free the mesh and its GPU buffers (NULL is ignored). Call before the window closes.
void Gfx3dMesh_Destroy(Gfx3dMesh *mesh);
// Start (re)building: the mesh's triangles are emptied. The mesh is not drawn until Gfx3dMesh_End.
void Gfx3dMesh_Begin(Gfx3dMesh *mesh);
// Start a section: the triangles added next with this `texture` are drawn with the matter-cell variety `cell_variety` (see
// Gfx3d_SetCellVariety). Only needed for a variety above 0 (AddTriangle starts a plain section when the texture changes).
void Gfx3dMesh_Section(Gfx3dMesh *mesh, TextureId texture, float cell_variety);
// One triangle in the mesh's own space, as Gfx3d_DrawTriangle takes it (`texture` INVALID_TEXTURE_ID for a plain one; positions
// and normals in the body's space). It joins the current section when that has the same texture, else starts a plain one.
// Ignored when out of memory.
void Gfx3dMesh_AddTriangle(Gfx3dMesh *mesh, TextureId texture, const Gfx3dVertex *a, const Gfx3dVertex *b, const Gfx3dVertex *c);
// Finish building and upload. False (the mesh then draws nothing) when it holds no triangle or its buffers could not be made.
bool Gfx3dMesh_End(Gfx3dMesh *mesh);
// The triangles the mesh draws (0 before Gfx3dMesh_End or when empty).
int Gfx3dMesh_TriangleCount(const Gfx3dMesh *mesh);
// Draw the mesh inside a pass, in the pass's current transform, lighting, blending and shadow receiver, placed by `model`
// (the mesh's space to the world-local space: a rotation and a translation, no scale). In a shadow pass it is a caster.
void Gfx3d_DrawMesh(Gfx3dMesh *mesh, Matrix4x4 model);
// One line (world-local ends) `width` window pixels wide, in its own colour (unlit), depth-tested like the triangles and
// drawn a hair nearer than the surface it lies on, as the 2D view's outlines and grid lines. A line that passes behind
// the camera is cut where it does, so its visible part still shows.
void Gfx3d_DrawLine(Vector3d start, Vector3d end, float width, ColourRgba colour);

// Draw what is pending and end the pass (depth testing off again, so 2D drawing is unaffected).
void Gfx3d_End(void);

// The sun shadow map: one orthographic depth map rendered from the sun each frame, read by the lit shader as a shadow on
// everything it lights (see world/sun_shadow.h for the fit). A frame first renders it, BEFORE the world layer's pass and
// outside any post-process layer: Gfx3d_BeginSunShadow, then the casters' triangles (Gfx3d_SetTransform takes world-local
// to the SUN's clip space in this pass; lines, lights, blends and depth-write changes are ignored), then
// Gfx3d_EndSunShadow. The colour passes then name the receiver of each world with Gfx3d_SetSunShadow.
typedef struct Gfx3dSunShadow
{
    Matrix4x4 local_to_sun; // This draw's world-local space to the sun's clip space
    float depth_per_texel;  // Map depth (0 .. 1) one texel of ground spans along the light (the depth bias unit)
    float normal_offset;    // World-local units a wall's lookup point is pushed out along its normal
} Gfx3dSunShadow;

// Start rendering the sun's map. False when the map or its shader is unavailable (nothing may be drawn then).
bool Gfx3d_BeginSunShadow(void);
// Draw what is pending, return to the screen framebuffer and mark the map ready for the colour passes.
void Gfx3d_EndSunShadow(void);
// True while a depth-only caster pass is open: between Gfx3d_BeginSunShadow and Gfx3d_EndSunShadow, or between
// Gfx3d_BeginPointShadows and Gfx3d_EndPointShadows (casters skip billboards and outlines then).
bool Gfx3d_InShadowPass(void);
// The receiver of the triangles that follow in the colour pass (NULL turns the lookup off). Ignored until a map has been
// rendered; each Gfx3d_Begin clears it.
void Gfx3d_SetSunShadow(const Gfx3dSunShadow *shadow);

// The point-light shadow maps (world/point_shadow.h): one depth atlas holding six 90 degree views (a cube) for each of up to
// POINT_SHADOW_MAX_LIGHTS lights, rendered each frame BEFORE the colour passes, after the sun's map and outside any
// post-process layer: Gfx3d_BeginPointShadows, then per slot and face Gfx3d_BeginPointShadowFace (its clip transform
// from PointShadow_FaceClip, world-local to the face's clip space; lights, blends and lines are ignored as in the sun's
// pass), the casters' triangles and Gfx3d_EndPointShadowFace, then Gfx3d_EndPointShadows. The colour passes turn the
// lookup on per world with Gfx3d_UsePointShadows; a light then found in the map's id table is shadowed by it.
// Start the atlas pass and clear its depth. False when the atlas or its shader is unavailable (nothing may be drawn then).
bool Gfx3d_BeginPointShadows(void);
// Start one face of one slot: the viewport and scissor are set to its square and `local_to_clip` is the transform of the
// triangles that follow. False for a slot or face out of range (nothing may be drawn for that face).
bool Gfx3d_BeginPointShadowFace(int slot, int face, Matrix4x4 local_to_clip);
// Draw what is pending for the face. Returns the number of triangles the face drew.
int Gfx3d_EndPointShadowFace(void);
// End the atlas pass, return to the screen framebuffer and publish the map. `slot_ids[s]` is the light mapped into slot s
// (INVALID_ENTITY_ID for an empty slot or one that drew no triangles); NULL or a count under 1 is an empty table, and a
// count above POINT_SHADOW_MAX_LIGHTS is cut to it.
void Gfx3d_EndPointShadows(const EntityId *slot_ids, int slot_count);
// Forget every mapped light (no map this frame). Call each frame before deciding which lights get one.
void Gfx3d_ClearPointShadows(void);
// Whether the colour pass that follows looks the point maps up (off at each Gfx3d_Begin and Gfx3d_End; the 3D view's world
// draw turns it on per world, beside Gfx3d_SetSunShadow).
void Gfx3d_UsePointShadows(bool enable);
// The atlas slot of the light with this entity id when the colour pass looks maps up and the light has one, else -1.
int Gfx3d_PointShadowSlot(EntityId light_id);

// Recompile the 3D shaders (surfaces and lines) from their files (F5). True when both compiled; one that does not keeps
// its running version.
bool Gfx3d_Reload(void);

// Release the shader and its vertex buffer. Call before CloseWindow; safe when nothing was loaded.
void Gfx3d_Shutdown(void);

#endif // GFX3D_H
