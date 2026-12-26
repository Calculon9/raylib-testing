/**********************************************************************************************
*
CUSTOM FILTER (raylib implementation)
*
Implements custom_filter.h: compiles the shader on first use and on request (keeping the running version
if the new one fails), copies the lit viewport from the screen and draws it back through the shader.
*
**********************************************************************************************/
#include "system/custom_filter.h"

#include <stdbool.h>
#include "raylib.h"
#include "common/log.h"            // LOG_INFO / LOG_WARN
#include "system/gfx2d.h"          // Gfx2d_SuspendClip / Gfx2d_ResumeClip around the screen copy
#include "system/shaders.h"        // SHADER_PATH (the source tree's file in a debug build)
#include "render_image_raylib.h"   // RenderImage_CopyScreen / Draw / Unload / ShaderLoaded / DiscardShader

#define CUSTOM_SHADER_PATH SHADER_PATH("custom.fs")
_Static_assert(CUSTOM_FILTER_PARAMS == 4, "uParams is a vec4: change the shader's type and SHADER_UNIFORM_VEC4 too");

static Shader s_shader = {0};
static bool s_loaded = false;          // s_shader holds a version that compiled
static bool s_tried = false;           // A first load was attempted (a failure is not retried every frame)
static int s_loc_tex_size = -1;
static int s_loc_time = -1;
static int s_loc_params = -1;
static RenderTexture2D s_scene = {0};  // The lit viewport, copied from the screen

// Compile the shader file. A version that compiles replaces the running one; one that does not is discarded and the
// running one is kept (raylib logs the GLSL compiler's message, with line numbers, itself). True when it compiled.
static bool CustomFilter_Load(void)
{
    s_tried = true;
    Shader fresh = LoadShader(NULL, CUSTOM_SHADER_PATH); // NULL vertex shader: raylib's default
    if (!RenderImage_ShaderLoaded(fresh))
    {
        RenderImage_DiscardShader(fresh);
        return false;
    }
    if (s_loaded)
    {
        UnloadShader(s_shader);
    }
    s_shader = fresh;
    s_loaded = true;
    s_loc_tex_size = GetShaderLocation(s_shader, "uTexSize");
    s_loc_time = GetShaderLocation(s_shader, "uTime");
    s_loc_params = GetShaderLocation(s_shader, "uParams");
    LOG_INFO("Custom filter: loaded %s\n", CUSTOM_SHADER_PATH);
    return true;
}

bool CustomFilter_ReloadShader(void)
{
    return CustomFilter_Load();
}

void CustomFilter_Apply(Vector2d origin, Vector2d size, const float *params)
{
    if (!s_tried && !CustomFilter_Load())
    {
        LOG_WARN("Custom filter: %s did not compile; fix it and press F5\n", CUSTOM_SHADER_PATH);
    }
    if (!s_loaded || !params)
    {
        return;
    }

    // Copy the lit viewport (with the clip lifted: see RenderImage_CopyScreen), then draw it back through the shader,
    // over itself, inside the clip. Uniforms the shader does not declare are skipped (their location is -1).
    Gfx2d_SuspendClip();
    bool copied = RenderImage_CopyScreen(&s_scene, origin, size);
    Gfx2d_ResumeClip();
    if (!copied)
    {
        return;
    }
    float tex_size[2] = {(float)s_scene.texture.width, (float)s_scene.texture.height};
    float time = (float)GetTime();
    BeginShaderMode(s_shader);
    SetShaderValue(s_shader, s_loc_tex_size, tex_size, SHADER_UNIFORM_VEC2);
    SetShaderValue(s_shader, s_loc_time, &time, SHADER_UNIFORM_FLOAT);
    SetShaderValue(s_shader, s_loc_params, params, SHADER_UNIFORM_VEC4);
    RenderImage_Draw(s_scene, (float)origin.x, (float)origin.y, (float)size.x, (float)size.y, WHITE);
    EndShaderMode();
}

void CustomFilter_Shutdown(void)
{
    RenderImage_Unload(&s_scene);
    if (s_loaded)
    {
        UnloadShader(s_shader);
    }
    s_shader = (Shader){0};
    s_loaded = false;
    s_tried = false;
}
