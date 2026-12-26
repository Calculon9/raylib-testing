/**********************************************************************************************
*
POINT SHADOW MODULE
*
The maths of the 3D view's point-light shadow maps: one 2D depth atlas holds six 90 degree views (a cube's faces) for each
of up to POINT_SHADOW_MAX_LIGHTS lights. Pure maths (no graphics library), so it can be checked at start-up
(PointShadow_Verify). The atlas is rendered by world_renderer3d.c through the Gfx3d_*PointShadow* functions (gfx3d.h) and
read by lit_solid.fs, which gets the same constants and the same face table from here, so map and lookup cannot disagree.
*
Frame: a light's own world-local space, z up (the space its position, its height and the surfaces' positions are in).
Face f looks along +X, -X, +Y, -Y, +Z, -Z (f = 0 .. 5) with its own right and up axes. Face f of slot s occupies the texel
square at PointShadow_FaceOrigin(s, f) in an atlas POINT_SHADOW_ATLAS_WIDTH x POINT_SHADOW_ATLAS_HEIGHT texels. A face's
90 degree square of directions covers texels GUARD .. SIZE - GUARD, so the four taps of a bilinear lookup never leave it.
*
**********************************************************************************************/
#ifndef POINT_SHADOW_H
#define POINT_SHADOW_H

#include <stdbool.h>
#include "math/cvectors2d.h"   // Vector2d
#include "math/cvectors3d.h" // Matrix4x4, Vector3d

#define POINT_SHADOW_MAX_LIGHTS 4             // Mapped lights per frame (the atlas holds this many slots)
#define POINT_SHADOW_FACE_SIZE 256            // Texels per face side
#define POINT_SHADOW_FACES 6                  // Faces of a cube
#define POINT_SHADOW_FACES_ACROSS 3           // A slot is 3 faces wide ...
#define POINT_SHADOW_FACES_DOWN 2             // ... and 2 high
#define POINT_SHADOW_ATLAS_WIDTH (POINT_SHADOW_FACE_SIZE * POINT_SHADOW_FACES_ACROSS)
#define POINT_SHADOW_ATLAS_HEIGHT (POINT_SHADOW_FACE_SIZE * POINT_SHADOW_FACES_DOWN * POINT_SHADOW_MAX_LIGHTS)
#define POINT_SHADOW_GUARD_TEXELS 1           // Border texels per face edge so a lookup's taps never leave the face
#define POINT_SHADOW_NEAR 0.2f                // Near plane (world units): closer casters are clipped
#define POINT_SHADOW_BIAS_TEXELS 1.0f         // Constant depth bias, in texels at the receiver's depth
#define POINT_SHADOW_SLOPE_FACTOR 1.5f        // Multiplier of the depth change per texel along the receiving plane
#define POINT_SHADOW_SLOPE_CLAMP_TEXELS 8.0f  // Cap on that slope term, in texels
#define POINT_SHADOW_NORMAL_TEXELS 1.5f       // Horizontal push of a lookup point along a wall's normal, in texels
#define POINT_SHADOW_KEEP_FACTOR 0.8f         // Distance multiplier of last frame's mapped lights (the selection hysteresis)

// The face table for the shader: per face its right, up and forward axes (3 vectors of 3 floats), 18 vectors, 54 floats.
const float *PointShadow_FaceAxes(void);

// The clip transform of one face for a light at `light` with reach `radius` (the far plane): world-local (x, y, z, 1) to
// clip space, with w the depth along the face's forward axis. False for a face outside 0 .. 5, or a radius not finite or
// not above the near plane.
bool PointShadow_FaceClip(Vector3d light, float radius, int face, Matrix4x4 *out);

// The atlas texel origin (bottom-left corner) of a slot's face.
Vector2d PointShadow_FaceOrigin(int slot, int face);

// Whether a sphere (centre, reach) can put a triangle into the face: it reaches into the light's radius and is not wholly
// outside the face's four side planes or behind it. Conservative (the guard band is ignored, so it never says no wrongly).
bool PointShadow_SphereTouchesFace(Vector3d light, float radius, int face, Vector3d centre, float reach);

// The face and atlas-free face texel (0 .. SIZE) a world-local point falls on (the shader's maths in C), and its depth along
// the face's forward axis. False when the point is at or beyond the light's radius or not in front of the near plane.
bool PointShadow_Lookup(Vector3d light, float radius, Vector3d point, int *face, Vector2d *texel, float *depth);

// Start-up self-check, as SunShadow_Verify: logs "POINT SHADOW: ..." and returns the largest error (0 is perfect).
float PointShadow_Verify(void);

#endif // POINT_SHADOW_H
