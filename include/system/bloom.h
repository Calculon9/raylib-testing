/**********************************************************************************************
*
BLOOM MODULE
*
Makes very bright parts of the world layer glow softly into their surroundings, as a bright light does
in a camera or the eye. It works on the finished, lit image: after the light map has been applied, the
game viewport is copied into an image, its bright parts (luminance above the threshold, easing in) are
kept at a quarter of the size, blurred, and added back over the viewport. So everything bright glows: a
brightly emissive body, an overbright pool on a pale floor, a brightly lit wall; and whatever covers a
bright thing hides its glow too, because only what is on screen is used.
*
bloom_raylib.c is the only implementation file (the only one that includes raylib), in the same way as
the light map. The shader is resources/shaders/bloom.fs (GLSL 330, desktop); without it there is no bloom.
*
**********************************************************************************************/
#ifndef BLOOM_H
#define BLOOM_H

#include <stdbool.h>
#include "math/cvectors2d.h" // Vector2d

// Add bloom to the window-pixel region at `origin`, `size` across (the game viewport), at `strength` (0 = none, 1 =
// the blurred glow added at full brightness), blurred `blur_passes` times (at least 1; each pass widens the glow, its
// width growing as the square root of the passes). Call after the light map and before the editor overlays, so the
// overlays stay crisp. Pixels glow above luminance `threshold` (0 .. 1; the effects default, 0.9, is high, so ordinary
// pale colours such as the parchment cell fill, about 0.87, do not glow, and only what is close to white does: light
// sources and overbright light). Does nothing at strength 0 or when the shader is unavailable.
void Bloom_Apply(Vector2d origin, Vector2d size, float strength, int blur_passes, float threshold);

// Recompile the shader from its file. True when it compiled (and now runs); false keeps the running version.
bool Bloom_ReloadShader(void);

// Release the shader and images. Call before CloseWindow; safe when nothing was made.
void Bloom_Shutdown(void);

#endif // BLOOM_H
