/**********************************************************************************************
*
RENDER IMAGE (raylib, internal)
*
The off-screen images the raylib backends draw into (the light map, bloom, the custom filter): made at a
size and remade only when that size changes, smoothly filtered and clamped at their edges (a blur near the
edge reads the edge, not the opposite side); a copy of part of the screen into one; and the check that a
shader really loaded. Internal to the *_raylib.c files, which are the only ones that see raylib.
*
**********************************************************************************************/
#ifndef RENDER_IMAGE_RAYLIB_H
#define RENDER_IMAGE_RAYLIB_H

#include <math.h> // floorf / ceilf
#include <stdbool.h>
#include "raylib.h"
#include "rlgl.h"            // The framebuffer blit
#include "math/cvectors2d.h"   // Vector2d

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

// True when `shader` is a shader that actually loaded: a compile or link failure makes raylib hand back its default
// shader instead, which IsShaderValid still accepts.
static inline bool RenderImage_ShaderLoaded(Shader shader)
{
    return IsShaderValid(shader) && shader.id != rlGetShaderIdDefault();
}

// Release a shader whether or not it loaded. UnloadShader leaves a failed one's location table behind (it skips
// anything carrying raylib's default shader id), so that table is freed here; a failed compile would otherwise leak a
// little every time a shader is recompiled.
static inline void RenderImage_DiscardShader(Shader shader)
{
    if (RenderImage_ShaderLoaded(shader))
    {
        UnloadShader(shader);
    }
    else if (shader.locs)
    {
        MemFree(shader.locs);
    }
}

// Copy what has been drawn so far into the window-pixel region at `origin`, `size` across, into `image` (made or remade
// at that region's size in the screen's own pixels). The batch is drawn first, so the copy is complete. The caller lifts
// the clip around it (Gfx2d_SuspendClip): the blit obeys it too, and it is in window pixels, not the image's. A
// multisampled screen is resolved by the blit, which is why the copy is the same size (a resolve cannot scale).
// False when the region is empty or the image cannot be made.
static inline bool RenderImage_CopyScreen(RenderTexture2D *image, Vector2d origin, Vector2d size)
{
    // The region in the screen's own pixels: the screen can be larger than the window's coordinates (a high-DPI
    // screen), and its rows count up from the bottom. (GetRenderWidth / Height are the screen's; rlgl's framebuffer size
    // is whichever image was drawn into last.)
    const int screen_height = GetRenderHeight();
    float scale_x = (float)GetRenderWidth() / (float)GetScreenWidth();
    float scale_y = (float)screen_height / (float)GetScreenHeight();
    int left = (int)floorf(origin.x * scale_x);
    int right = (int)ceilf((origin.x + size.x) * scale_x);
    int bottom = screen_height - (int)ceilf((origin.y + size.y) * scale_y);
    int top = screen_height - (int)floorf(origin.y * scale_y);
    int width = right - left;
    int height = top - bottom;
    if (width < 1 || height < 1 || !RenderImage_Ensure(image, width, height))
    {
        return false;
    }
    // rlBlitFramebuffer passes its arguments to glBlitFramebuffer as corners (x0, y0, x1, y1), whatever their names say.
    rlDrawRenderBatchActive();
    unsigned int screen = rlGetActiveFramebuffer();
    rlBindFramebuffer(RL_READ_FRAMEBUFFER, screen);
    rlBindFramebuffer(RL_DRAW_FRAMEBUFFER, image->id);
    rlBlitFramebuffer(left, bottom, right, top, 0, 0, width, height, 0x00004000); // GL_COLOR_BUFFER_BIT: colour only
    rlBindFramebuffer(RL_READ_FRAMEBUFFER, screen);
    rlBindFramebuffer(RL_DRAW_FRAMEBUFFER, screen);
    return true;
}

#endif // RENDER_IMAGE_RAYLIB_H
