/**********************************************************************************************
*
BLOOM (raylib implementation)
*
Implements bloom.h. The lit viewport is copied from the screen with a framebuffer blit (which also
resolves a multisampled screen), shrunk and bright-passed into a quarter-size image, blurred across and
then down (the Bloom size setting: how many times) between two quarter-size images, and added back over the
viewport.
*
**********************************************************************************************/
#include "system/bloom.h"

#include <math.h>
#include "raylib.h"
#include "rlgl.h"                 // The framebuffer blit, and flushing the batch before it
#include "common/log.h"           // LOG_WARN
#include "system/gfx2d.h"         // Gfx_SuspendClip / Gfx_ResumeClip around the off-screen images
#include "render_image_raylib.h"  // RenderImage_Ensure / Draw / Unload

#define BLOOM_SHADER_PATH "resources/shaders/bloom.fs"
#define BLOOM_DOWNSAMPLE 4               // The glow is worked out at a quarter of the viewport's size (cheap, and soft)
#define BLOOM_COLOUR_BUFFER_BIT 0x00004000 // GL_COLOR_BUFFER_BIT: the blit copies colour only

static Shader s_shader = {0};
static bool s_tried = false; // Loading was attempted (once; a failure is not retried every frame)
static bool s_ready = false;
static int s_loc_mode = -1;
static int s_loc_texel = -1;
static int s_loc_direction = -1;
static int s_loc_threshold = -1;

static RenderTexture2D s_scene = {0};   // The lit viewport, copied from the screen
static RenderTexture2D s_glow[2] = {0}; // Quarter size: the bright pass, then the blur back and forth between the two

// Load the shader, once. False (and a warning, once) when it is unavailable.
static bool Bloom_Ready(void)
{
    if (s_tried)
    {
        return s_ready;
    }
    s_tried = true;
    s_shader = LoadShader(NULL, BLOOM_SHADER_PATH); // NULL vertex shader: raylib's default
    if (!IsShaderValid(s_shader))
    {
        LOG_WARN("Bloom unavailable (%s)\n", BLOOM_SHADER_PATH);
        return false;
    }
    s_loc_mode = GetShaderLocation(s_shader, "uMode");
    s_loc_texel = GetShaderLocation(s_shader, "uTexel");
    s_loc_direction = GetShaderLocation(s_shader, "uDirection");
    s_loc_threshold = GetShaderLocation(s_shader, "uThreshold");
    s_ready = true;
    return true;
}

// Draw `source` into the whole of `target` through the shader in `mode`, reading `source` one of its texels at a time
// (`direction` for the blur).
static void Bloom_Pass(RenderTexture2D target, RenderTexture2D source, int mode, Vector2 direction)
{
    float texel[2] = {1.0f / (float)source.texture.width, 1.0f / (float)source.texture.height};
    float step[2] = {direction.x, direction.y};
    float threshold = BLOOM_THRESHOLD;
    BeginTextureMode(target);
    ClearBackground(BLACK);
    BeginShaderMode(s_shader);
    SetShaderValue(s_shader, s_loc_mode, &mode, SHADER_UNIFORM_INT);
    SetShaderValue(s_shader, s_loc_texel, texel, SHADER_UNIFORM_VEC2);
    SetShaderValue(s_shader, s_loc_direction, step, SHADER_UNIFORM_VEC2);
    SetShaderValue(s_shader, s_loc_threshold, &threshold, SHADER_UNIFORM_FLOAT);
    RenderImage_Draw(source, 0.0f, 0.0f, (float)target.texture.width, (float)target.texture.height, WHITE);
    EndShaderMode();
    EndTextureMode();
}

void Bloom_Apply(Vector2d origin, Vector2d size, float strength, int blur_passes)
{
    if (strength <= 0.0f || size.x < 1.0f || size.y < 1.0f || !Bloom_Ready())
    {
        return;
    }

    // The viewport in the screen's own pixels: the screen can be larger than the window's coordinates (a high-DPI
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
    int small_width = width / BLOOM_DOWNSAMPLE > 0 ? width / BLOOM_DOWNSAMPLE : 1;
    int small_height = height / BLOOM_DOWNSAMPLE > 0 ? height / BLOOM_DOWNSAMPLE : 1;
    if (width < 1 || height < 1 || !RenderImage_Ensure(&s_scene, width, height) ||
        !RenderImage_Ensure(&s_glow[0], small_width, small_height) ||
        !RenderImage_Ensure(&s_glow[1], small_width, small_height))
    {
        return;
    }

    // 1. Copy the lit viewport into the scene image. What is batched is drawn first, so the copy is complete; the clip
    // is lifted because the blit obeys it too, and it is in window pixels, not the image's. A multisampled screen is
    // resolved by the blit, which is why the copy is the same size (a resolve cannot scale). rlBlitFramebuffer passes
    // its arguments to glBlitFramebuffer as corners (x0, y0, x1, y1), whatever their names say.
    rlDrawRenderBatchActive();
    Gfx_SuspendClip();
    unsigned int screen = rlGetActiveFramebuffer();
    rlBindFramebuffer(RL_READ_FRAMEBUFFER, screen);
    rlBindFramebuffer(RL_DRAW_FRAMEBUFFER, s_scene.id);
    rlBlitFramebuffer(left, bottom, right, top, 0, 0, width, height, BLOOM_COLOUR_BUFFER_BIT);
    rlBindFramebuffer(RL_READ_FRAMEBUFFER, screen);
    rlBindFramebuffer(RL_DRAW_FRAMEBUFFER, screen);

    // 2. Bright pass into a quarter-size image, then blur it across and down, `blur_passes` times (at least once).
    // Blurring a blur widens it (two Gaussians make a wider Gaussian), so the glow spreads further and fades more softly.
    Bloom_Pass(s_glow[0], s_scene, 0, (Vector2){0.0f, 0.0f});
    for (int pass = 0; pass < (blur_passes > 1 ? blur_passes : 1); pass++)
    {
        Bloom_Pass(s_glow[1], s_glow[0], 1, (Vector2){1.0f, 0.0f});
        Bloom_Pass(s_glow[0], s_glow[1], 1, (Vector2){0.0f, 1.0f});
    }

    // 3. Add the glow over the viewport (smoothly filtered back up to full size), scaled by the strength.
    Gfx_ResumeClip();
    float level = fminf(strength, 1.0f) * 255.0f;
    unsigned char grey = (unsigned char)(level + 0.5f);
    BeginBlendMode(BLEND_ADDITIVE);
    RenderImage_Draw(s_glow[0], (float)origin.x, (float)origin.y, (float)size.x, (float)size.y,
                     (Color){grey, grey, grey, 255});
    EndBlendMode();
}

void Bloom_Shutdown(void)
{
    RenderImage_Unload(&s_scene);
    RenderImage_Unload(&s_glow[0]);
    RenderImage_Unload(&s_glow[1]);
    if (s_ready)
    {
        UnloadShader(s_shader);
    }
    s_shader = (Shader){0};
    s_ready = false;
    s_tried = false;
}
