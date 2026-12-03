/**********************************************************************************************
*
LIGHT MAP MODULE
*
An off-screen image the size of the game viewport that holds how much light reaches each pixel
of the world layer. A frame fills it (cleared to the ambient brightness, then every point light
added into it as a soft disc) and then multiplies the viewport by it, so unlit areas darken and
lit areas take the lights' colour and brighten (up to 2x, see LIGHT_MAP_SCALE). Drawing between LightMap_Begin and LightMap_End keeps using
window-pixel coordinates (they are mapped onto the image) and is added, not painted over.
*
light_map_raylib.c is the only implementation file (the only one that includes raylib), in the
same way as the post-process backend.
*
**********************************************************************************************/
#ifndef LIGHT_MAP_H
#define LIGHT_MAP_H

#include <stdbool.h>
#include "math/cvectors.h" // Vector2d
#include "colour/colour.h" // ColourRgba

// The light map stores light at half scale ("overbright"): a stored level of 128 leaves a pixel unchanged, 0 makes it
// black and 255 doubles it. LightMap_Apply doubles while it multiplies, so lights can brighten a fully lit world up to
// 2x as well as lift a dark one. Every colour drawn into the map (the ambient, a world's ambience, each light) is scaled
// by LIGHT_MAP_SCALE first; LightMap_Encode does that for a full-scale colour.
#define LIGHT_MAP_SCALE 0.5f

// A full-scale light colour (white = normal brightness) as the light map stores it: each channel times
// LIGHT_MAP_SCALE, rounded, alpha opaque.
ColourRgba LightMap_Encode(ColourRgba light);

// Start filling the light map for the window-pixel region at `origin`, `size` across: the image is (re)made at that
// size and cleared to `ambient` (the light every pixel gets with no light nearby, already encoded: LightMap_Encode). Draws then REPLACE what is under
// them (to lay down a world's own ambience) until LightMap_BeginLights. The viewport clip is lifted while drawing into
// the image. Returns false (and nothing should be drawn) when the region is empty or the image cannot be made.
bool LightMap_Begin(Vector2d origin, Vector2d size, ColourRgba ambient);

// From here until LightMap_End, draws are ADDED to the light map (lights add up where they overlap; each channel
// saturates at full brightness).
void LightMap_BeginLights(void);

// A light that casts shadows, drawn between these two (after LightMap_BeginLights): its light, then its shadows in
// black, each replacing what is under it in a scratch image cleared to black; LightMap_EndShadowedLight then adds that
// image to the map. So a shadow takes away only this light, never the ambient or the other lights. Costs one clear and
// one full-region draw per shadowed light.
void LightMap_BeginShadowedLight(void);
void LightMap_EndShadowedLight(void);

// Stop drawing into the light map and restore the viewport clip.
void LightMap_End(void);

// Multiply the region by twice the light map (a pixel's colour times the light at that pixel, decoded).
void LightMap_Apply(void);

// Release the image. Call before CloseWindow; safe when nothing was made.
void LightMap_Shutdown(void);

// Wall masks: window-pixel polygons (the drawn walls of solids) where the light map is left at "unchanged", so the
// ground's pool of light behind a wall does not show on it. The walls light themselves instead (their shading takes the
// world's darkness and the point lights; see DrawExtrudedProfile). The world draw adds them (LightMap_AddMask, convex
// polygons of up to LIGHT_MAP_MASK_MAX_POINTS points), LightMap_End lays them into the map, and LightMap_ClearMasks
// empties the list at the start of each frame's world draw. Masks past the capacity are dropped.
#define LIGHT_MAP_MASK_MAX_POINTS 16 // Points in one mask (a wall face has 4, a light's glow core GLOW_SEGMENTS)
void LightMap_ClearMasks(void);
void LightMap_AddMask(const Vector2d *points, int count);

#endif // LIGHT_MAP_H
