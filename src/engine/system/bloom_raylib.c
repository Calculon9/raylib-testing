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
#include "common/log.h"           // LOG_WARN
#include "system/gfx2d.h"         // Gfx2d_SuspendClip / Gfx2d_ResumeClip around the off-screen images
#include "system/shaders.h"       // SHADER_PATH (the source tree's file in a debug build)
#include "render_image_raylib.h"  // RenderImage_CopyScreen / Ensure / Draw / Unload / ShaderLoaded / DiscardShader

#define BLOOM_SHADER_PATH SHADER_PATH("bloom.fs")
#define BLOOM_DOWNSAMPLE 4               // The glow is worked out at a quarter of the viewport's size (cheap, and soft)

static Shader s_shader = {0};
static bool s_tried = false; // Loading was attempted (once; a failure is not retried every frame)
static bool s_ready = false;
static int s_loc_mode = -1;
static int s_loc_texel = -1;
static int s_loc_direction = -1;
static int s_loc_threshold = -1;

static RenderTexture2D s_scene = {0};   // The lit viewport, copied from the screen
static RenderTexture2D s_glow[2] = {0}; // Quarter size: the bright pass, then the blur back and forth between the two

// Compile the shader file. A version that compiles replaces the running one; one that does not is discarded and the
// running one (if any) is kept. True when it compiled.
static bool Bloom_Load(void)
{
    s_tried = true;
    Shader fresh = LoadShader(NULL, BLOOM_SHADER_PATH); // NULL vertex shader: raylib's default
    if (!RenderImage_ShaderLoaded(fresh))
    {
        RenderImage_DiscardShader(fresh);
        return false;
    }
    if (s_ready)
    {
        UnloadShader(s_shader);
    }
    s_shader = fresh;
    s_loc_mode = GetShaderLocation(s_shader, "uMode");
    s_loc_texel = GetShaderLocation(s_shader, "uTexel");
    s_loc_direction = GetShaderLocation(s_shader, "uDirection");
    s_loc_threshold = GetShaderLocation(s_shader, "uThreshold");
    s_ready = true;
    return true;
}

// The shader, loaded on first use. False (and a warning, once) when it is unavailable.
static bool Bloom_Ready(void)
{
    if (!s_tried && !Bloom_Load())
    {
        LOG_WARN("Bloom unavailable (%s)\n", BLOOM_SHADER_PATH);
    }
    return s_ready;
}

bool Bloom_ReloadShader(void)
{
    return Bloom_Load();
}

// Draw `source` into the whole of `target` through the shader in `mode`, reading `source` one of its texels at a time
// (`direction` for the blur; `threshold` for the bright pass).
static void Bloom_Pass(RenderTexture2D target, RenderTexture2D source, int mode, Vector2 direction, float threshold)
{
    float texel[2] = {1.0f / (float)source.texture.width, 1.0f / (float)source.texture.height};
    float step[2] = {direction.x, direction.y};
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

void Bloom_Apply(Vector2d origin, Vector2d size, float strength, int blur_passes, float threshold)
{
    if (strength <= 0.0f || size.x < 1.0f || size.y < 1.0f || !Bloom_Ready())
    {
        return;
    }

    // 1. Copy the lit viewport into the scene image (with the clip lifted: see RenderImage_CopyScreen), then make the
    // two quarter-size images.
    Gfx2d_SuspendClip();
    bool copied = RenderImage_CopyScreen(&s_scene, origin, size);
    int small_width = s_scene.texture.width / BLOOM_DOWNSAMPLE > 0 ? s_scene.texture.width / BLOOM_DOWNSAMPLE : 1;
    int small_height = s_scene.texture.height / BLOOM_DOWNSAMPLE > 0 ? s_scene.texture.height / BLOOM_DOWNSAMPLE : 1;
    if (!copied || !RenderImage_Ensure(&s_glow[0], small_width, small_height) ||
        !RenderImage_Ensure(&s_glow[1], small_width, small_height))
    {
        Gfx2d_ResumeClip();
        return;
    }
    // 2. Bright pass into a quarter-size image, then blur it across and down, `blur_passes` times (at least once).
    // Blurring a blur widens it (two Gaussians make a wider Gaussian), so the glow spreads further and fades more softly.
    Bloom_Pass(s_glow[0], s_scene, 0, (Vector2){0.0f, 0.0f}, threshold);
    for (int pass = 0; pass < (blur_passes > 1 ? blur_passes : 1); pass++)
    {
        Bloom_Pass(s_glow[1], s_glow[0], 1, (Vector2){1.0f, 0.0f}, threshold);
        Bloom_Pass(s_glow[0], s_glow[1], 1, (Vector2){0.0f, 1.0f}, threshold);
    }

    // 3. Add the glow over the viewport (smoothly filtered back up to full size), scaled by the strength.
    Gfx2d_ResumeClip();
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
