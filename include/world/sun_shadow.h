/**********************************************************************************************
*
SUN SHADOW MODULE
*
The maths of the 3D view's sun shadow map: fitting one orthographic view from the sun to the visible ground, and the
rule for which worlds can share it. Pure maths (no graphics library), so it can be checked at start-up
(SunShadow_Verify). The map itself is rendered by world_renderer3d.c through the Gfx3d_*SunShadow functions (gfx3d.h).
*
Frame: root space, z up. The sun's direction D (from a point toward the sun) is the heading tilted up by the elevation.
The map's axes are R (sideways, horizontal), U (up the screen of the sun's view, = D x R) and D (depth). Clip x and y of
a point stay the same all along a ray toward the sun, so a caster and the surface it shades land on the same texel.
*
**********************************************************************************************/
#ifndef SUN_SHADOW_H
#define SUN_SHADOW_H

#include <stdbool.h>
#include "math/cvectors2d.h"   // Vector2d
#include "math/cvectors3d.h" // Matrix4x4

#define SUN_SHADOW_MAP_SIZE 2048          // Texels each way
#define SUN_SHADOW_MIN_ELEVATION 0.1396f  // 8 degrees: at or below it the sun casts no shadow
#define SUN_SHADOW_SLOPE_CLAMP 7.2f       // Largest slope-to-light the depth bias widens for: 1 / tan(8 degrees) = 7.115, rounded up
#define SUN_SHADOW_MAX_HALF_RANGE 128.0f  // Root units either side of the camera focus that receive shadows
#define SUN_SHADOW_MAX_HEIGHT 256.0f      // Tallest solid considered (root units)
#define SUN_SHADOW_QUANTUM 8.0f           // The scene's height is rounded up to a multiple of this (it only moves the depth range)
#define SUN_SHADOW_MIN_HEIGHT 0.05f       // A scene with nothing taller than this casts no shadow
#define SUN_SHADOW_TEXEL_MIN 0.0625f      // Finest texel (root units): the map then spans 128 units
#define SUN_SHADOW_TEXEL_STEP 1.189207f   // 2^(1/4): each ladder level is 19 percent coarser
#define SUN_SHADOW_NORMAL_TEXELS 1.5f     // Horizontal push of a wall's lookup point, in texels
#define SUN_SHADOW_MIN_CASTER_TEXELS 1.5f // A 3D body whose farthest point is within this many map texels of its centre casts no sun
                                          // shadow: it would be a few texels wide, a speck that costs as much to draw as a crate
#define SUN_SHADOW_MESH_MARGIN 1.25f      // Safety factor on a render mesh's reach (it may exceed its collision pieces)

typedef struct SunShadowFit
{
    Matrix4x4 root_to_clip; // Root space (x, y, z) to the sun's clip space (OpenGL: x, y, z in -1 .. 1, w = 1)
    float texel_world;      // Root units one texel spans (the coarser axis)
    float depth_range;      // Root units the depth range 0 .. 1 spans along the light
} SunShadowFit;

// Fit an orthographic sun view to the ground rectangle min..max (root space), for receivers no lower than `min_height` (a root
// z at or below 0: a sunken world's floor; a positive value is taken as 0) and solids up to `max_height` tall (root z). The
// depth and the up extents cover z from min_height to max_height. False (nothing to render) when the sun is at or below the
// horizon limit, has no direction, or the region or either height is empty or not finite.
bool SunShadow_Fit(Vector2d toward_sun, float elevation, Vector2d min, Vector2d max, float min_height, float max_height,
                   SunShadowFit *out);

// The scene's tallest solid rounded up to a multiple of SUN_SHADOW_QUANTUM and capped at SUN_SHADOW_MAX_HEIGHT, or 0 when
// nothing stands up (below SUN_SHADOW_MIN_HEIGHT, tested before the rounding so flat scenes render no map).
float SunShadow_QuantiseHeight(float height);

// Whether a world placed by `local_to_root` (World3d_LocalToRootMatrix) may share the map, and by what uniform scale. A
// translation (a z translation too: a raised or sunken world sees the same local sun) plus a positive uniform scale does;
// rotation, mirroring or stretching does not, and neither does a z scale that differs from the x and y scale (tolerance 1e-4
// relative).
bool SunShadow_PlacementShares(const Matrix4x4 *local_to_root, float *out_scale);

// Start-up self-check, as Camera_VerifyProjection: logs "SUN SHADOW: ..." with the largest error of a ray test and returns
// it (root units; 0 is perfect).
float SunShadow_Verify(void);

#endif // SUN_SHADOW_H
