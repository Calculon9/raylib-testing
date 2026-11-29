/**********************************************************************************************
*
LIGHT MAP MODULE
*
An off-screen image the size of the game viewport that holds how much light reaches each pixel
of the world layer. A frame fills it (cleared to the ambient brightness, then every point light
added into it as a soft disc) and then multiplies the viewport by it, so unlit areas darken and
lit areas take the lights' colour. Drawing between LightMap_Begin and LightMap_End keeps using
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

// Start filling the light map for the window-pixel region at `origin`, `size` across: the image is (re)made at that
// size and cleared to `ambient` (the light every pixel gets with no light nearby). Draws then REPLACE what is under
// them (to lay down a world's own ambience) until LightMap_BeginLights. The viewport clip is lifted while drawing into
// the image. Returns false (and nothing should be drawn) when the region is empty or the image cannot be made.
bool LightMap_Begin(Vector2d origin, Vector2d size, ColourRgba ambient);

// From here until LightMap_End, draws are ADDED to the light map (lights add up where they overlap; each channel
// saturates at full brightness).
void LightMap_BeginLights(void);

// Stop drawing into the light map and restore the viewport clip.
void LightMap_End(void);

// Multiply the region by the light map (a pixel's colour times the light at that pixel).
void LightMap_Apply(void);

// Release the image. Call before CloseWindow; safe when nothing was made.
void LightMap_Shutdown(void);

#endif // LIGHT_MAP_H
