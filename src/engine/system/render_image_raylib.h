/**********************************************************************************************
*
RENDER IMAGE (raylib, internal)
*
The off-screen images the raylib backends draw into (the light map, bloom): made at a size and remade
only when that size changes, smoothly filtered and clamped at their edges (a blur near the edge reads the
edge, not the opposite side). Internal to the *_raylib.c files, which are the only ones that see raylib.
*
**********************************************************************************************/
#ifndef RENDER_IMAGE_RAYLIB_H
#define RENDER_IMAGE_RAYLIB_H

#include <stdbool.h>
#include "raylib.h"

// Make `image` a width x height render texture, reusing it when it is already that size. False when it cannot be made.
static inline bool RenderImage_Ensure(RenderTexture2D *image, int width, int height)
{
    if (IsRenderTextureValid(*image) && image->texture.width == width && image->texture.height == height)
    {
        return true;
    }
    if (IsRenderTextureValid(*image))
    {
        UnloadRenderTexture(*image);
    }
    *image = LoadRenderTexture(width, height);
    if (!IsRenderTextureValid(*image))
    {
        return false;
    }
    SetTextureFilter(image->texture, TEXTURE_FILTER_BILINEAR);
    SetTextureWrap(image->texture, TEXTURE_WRAP_CLAMP);
    return true;
}

// Release `image` (safe when it was never made).
static inline void RenderImage_Unload(RenderTexture2D *image)
{
    if (IsRenderTextureValid(*image))
    {
        UnloadRenderTexture(*image);
    }
    *image = (RenderTexture2D){0};
}

// Draw the whole of `image` (width x height texels) into the rectangle at `x, y`, `width_out` x `height_out`. Render
// textures are stored upside down, so the source height is negated to show them the right way up.
static inline void RenderImage_Draw(RenderTexture2D image, float x, float y, float width_out, float height_out,
                                    Color tint)
{
    DrawTexturePro(image.texture, (Rectangle){0.0f, 0.0f, (float)image.texture.width, -(float)image.texture.height},
                   (Rectangle){x, y, width_out, height_out}, (Vector2){0.0f, 0.0f}, 0.0f, tint);
}

#endif // RENDER_IMAGE_RAYLIB_H
