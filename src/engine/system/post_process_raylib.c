/**********************************************************************************************
*
*   POST PROCESS BACKEND (raylib implementation)
*
*   Implements post_process_backend.h with raylib / rlgl. This is the only post-process file that
*   includes raylib; see the header for the contract.
*
**********************************************************************************************/
#include "raylib.h"
#include "rlgl.h" // rlScalef / rlTranslatef for the low-res scene transform
#include <stdio.h>
#include <string.h>
#include "common/common.h" // LOG_*
#include "memory/cmemory.h"
#include "system/post_process_backend.h"

static Shader backend_shader = {0};
static RenderTexture2D backend_target = {0};
static bool backend_shader_loaded = false;

// Cached uniform locations (looked up once at load).
static int loc_tex_size = -1;
static int loc_levels = -1;
static int loc_dither = -1;

// Build the full fragment shader (platform header + body) and compile it. The header declares the
// version, the in/out variables and the FRAG_TEXCOORD / OUT_COLOUR #defines the body is written
// against, so one body serves GLSL 330 (desktop) and GLSL ES 100 (web).
bool PostFXBackend_Init(const char *shader_body)
{
    if (backend_shader_loaded)
    {
        return true;
    }

#if defined(PLATFORM_WEB)
    const char *header =
        "#version 100\n"
        "precision mediump float;\n"
        "varying vec2 fragTexCoord;\n"
        "#define FRAG_TEXCOORD fragTexCoord\n"
        "#define OUT_COLOUR gl_FragColor\n";
#else
    const char *header =
        "#version 330\n"
        "in vec2 fragTexCoord;\n"
        "out vec4 finalColor;\n"
        "#define texture2D texture\n"
        "#define FRAG_TEXCOORD fragTexCoord\n"
        "#define OUT_COLOUR finalColor\n";
#endif

    // Join header + body into one heap string (sized exactly, so nothing is truncated).
    size_t source_bytes = strlen(header) + strlen(shader_body) + 1;
    char *source = (char *)AllocateBytes(source_bytes);
    snprintf(source, source_bytes, "%s%s", header, shader_body);

    backend_shader = LoadShaderFromMemory(NULL, source); // NULL vertex shader = raylib's default
    Deallocate((void **)&source, source_bytes);
    if (!IsShaderValid(backend_shader))
    {
        LOG_ERROR("POSTFX: shader failed to compile");
        backend_shader = (Shader){0};
        return false;
    }

    loc_tex_size = GetShaderLocation(backend_shader, "uTexSize");
    loc_levels = GetShaderLocation(backend_shader, "uLevels");
    loc_dither = GetShaderLocation(backend_shader, "uDither");
    backend_shader_loaded = true;
    return true;
}

void PostFXBackend_Shutdown(void)
{
    if (IsRenderTextureValid(backend_target))
    {
        UnloadRenderTexture(backend_target);
    }
    backend_target = (RenderTexture2D){0};

    if (backend_shader_loaded)
    {
        UnloadShader(backend_shader);
    }
    backend_shader = (Shader){0};
    backend_shader_loaded = false;
}

// (Re)create the render texture when it is missing or its size changed.
static void EnsureTarget(int width, int height)
{
    if (IsRenderTextureValid(backend_target) && backend_target.texture.width == width &&
        backend_target.texture.height == height)
    {
        return;
    }

    if (IsRenderTextureValid(backend_target))
    {
        UnloadRenderTexture(backend_target);
    }
    backend_target = LoadRenderTexture(width, height);
    // Point filtering keeps the enlarged pixels sharp; clamping stops edge rows wrapping round.
    SetTextureFilter(backend_target.texture, TEXTURE_FILTER_POINT);
    SetTextureWrap(backend_target.texture, TEXTURE_WRAP_CLAMP);
}

void PostFXBackend_BeginTarget(int width, int height, int scale, Vector2d region_origin)
{
    EnsureTarget(width, height);
    BeginTextureMode(backend_target);
    ClearBackground(BLANK); // Transparent: only the presented region is ever shown

    // Matrix calls apply to later vertices in reverse order, so this translates first, then scales.
    rlScalef(1.0f / (float)scale, 1.0f / (float)scale, 1.0f);
    rlTranslatef(-(float)region_origin.x, -(float)region_origin.y, 0.0f);
}

void PostFXBackend_EndTarget(void)
{
    EndTextureMode(); // Flushes the batch with the scale transform still applied, then resets it.
}

void PostFXBackend_Present(Vector2d region_origin, Vector2d region_size, int scale, const PostFxParams *params)
{
    float width = (float)backend_target.texture.width;
    float height = (float)backend_target.texture.height;

    float tex_size[2] = {width, height};
    SetShaderValue(backend_shader, loc_tex_size, tex_size, SHADER_UNIFORM_VEC2);
    SetShaderValue(backend_shader, loc_levels, &params->colour_levels, SHADER_UNIFORM_FLOAT);
    SetShaderValue(backend_shader, loc_dither, &params->dither_strength, SHADER_UNIFORM_FLOAT);

    // Enlarge the whole texture `scale` times from the region's top-left. Render textures are stored
    // upside down, so the source height is negated to flip it back. The enlarged image can overshoot
    // the region by up to scale-1 pixels on the right and bottom, so a scissor crops it.
    Rectangle source = {0.0f, 0.0f, width, -height};
    Rectangle dest = {(float)region_origin.x, (float)region_origin.y, width * (float)scale, height * (float)scale};
    BeginScissorMode((int)region_origin.x, (int)region_origin.y, (int)region_size.x, (int)region_size.y);
    BeginShaderMode(backend_shader);
    DrawTexturePro(backend_target.texture, source, dest, (Vector2){0.0f, 0.0f}, 0.0f, WHITE);
    EndShaderMode();
    EndScissorMode();
}
