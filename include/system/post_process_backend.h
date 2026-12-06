/**********************************************************************************************
*
*   POST PROCESS BACKEND
*
*   The only layer of the post-process pass that talks to the graphics library. post_process.c owns
*   the policy (presets, live parameters, scale maths, the line-width floor) and calls these functions to do
*   the drawing. Swapping graphics libraries means re-implementing this one small file
*   (post_process_raylib.c is the current implementation); nothing else in the pass changes.
*
**********************************************************************************************/
#ifndef POST_PROCESS_BACKEND_H
#define POST_PROCESS_BACKEND_H

#include <stdbool.h>
#include "math/cvectors.h"
#include "system/post_process.h" // PostFxParams

// Compile the fragment shader from its source `body` (the platform header is added here).
// Returns false when the shader cannot be built; the pass then stays disabled.
bool PostFXBackend_Init(const char *shader_body);

// Recompile from a new source `body`. True when it compiled (and now runs); false keeps the running shader.
bool PostFXBackend_Reload(const char *shader_body);

// Release the shader and the render target. Safe to call when nothing was created.
void PostFXBackend_Shutdown(void);

// Start drawing into an off-screen target of `width` x `height` (recreated if the size changed) and
// clear it to transparent. Subsequent drawing keeps using window-pixel coordinates: they are mapped
// onto the target by translating by -region_origin and dividing by `scale` (window pixels per texel: a whole number
// above 1 for a low-res layer, a fraction below 1 for a supersampled one). `smooth` selects bilinear filtering when the
// target is presented (supersampling) instead of point filtering (sharp retro pixels).
void PostFXBackend_BeginTarget(int width, int height, float scale, Vector2d region_origin, bool smooth);

// Stop drawing into the target and restore normal drawing.
void PostFXBackend_EndTarget(void);

// Draw the finished target resized `scale` times from `region_origin`, cropped to the region of `region_size` (window
// pixels). Through the shader when there are retro `params` or screen effects (`effects` non-NULL; NULL params with
// effects: colours unchanged, only the effects); otherwise a plain copy. `block` is target texels per retro pixel each
// way (2 with SOFT sampling, which the shader averages; 1 for sharp retro pixels; 0 for a layer with no retro style,
// which the shader reads as it is).
void PostFXBackend_Present(Vector2d region_origin, Vector2d region_size, float scale, float block,
                           const PostFxParams *params, const PostFxEffects *effects);

#endif // POST_PROCESS_BACKEND_H
