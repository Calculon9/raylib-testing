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
#include "system/gfx2d.h" // Gfx_SuspendClip / Gfx_ResumeClip around the off-screen target

// A few render targets are kept, one per distinct size, because a scene can present several layers a frame at different
// pixel sizes (a world with its own style). Recreating a target every layer would allocate GPU memory every frame.
#define BACKEND_TARGET_SLOTS 4
static Shader backend_shader = {0};
static RenderTexture2D backend_targets[BACKEND_TARGET_SLOTS] = {0};
static int backend_current_slot = -1;  // The target the open (or last presented) layer draws into
static int backend_next_evict = 0;     // Round-robin slot to recycle when every slot holds another size
static bool backend_shader_loaded = false;

// Cached uniform locations (looked up once at load).
static int loc_tex_size = -1;
static int loc_levels = -1;
static int loc_dither = -1;
static int loc_palette = -1;      // uPalette[16] (vec3)
static int loc_palette_size = -1; // uPaletteSize: colours in use, 0 = no palette
static int loc_palette_mode = -1; // uPaletteMode: 0 nearest, 1 ramp
static int loc_crt = -1;          // uCrt: the CRT effect strengths (curve, scanline, grille, vignette)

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
    loc_palette = GetShaderLocation(backend_shader, "uPalette");
    loc_palette_size = GetShaderLocation(backend_shader, "uPaletteSize");
    loc_palette_mode = GetShaderLocation(backend_shader, "uPaletteMode");
    loc_crt = GetShaderLocation(backend_shader, "uCrt");
    backend_shader_loaded = true;
    return true;
}

void PostFXBackend_Shutdown(void)
{
    for (int i = 0; i < BACKEND_TARGET_SLOTS; i++)
    {
        if (IsRenderTextureValid(backend_targets[i]))
        {
            UnloadRenderTexture(backend_targets[i]);
        }
        backend_targets[i] = (RenderTexture2D){0};
    }
    backend_current_slot = -1;
    backend_next_evict = 0;

    if (backend_shader_loaded)
    {
        UnloadShader(backend_shader);
    }
    backend_shader = (Shader){0};
    backend_shader_loaded = false;
}

// Find or create the render target of exactly this size and make it the current one. A slot already holding that size is
// reused; otherwise an empty slot is filled, or (when every slot holds another size) the next slot in turn is recycled.
static void EnsureTarget(int width, int height)
{
    int empty_slot = -1;
    for (int i = 0; i < BACKEND_TARGET_SLOTS; i++)
    {
        if (!IsRenderTextureValid(backend_targets[i]))
        {
            if (empty_slot < 0)
            {
                empty_slot = i;
            }
            continue;
        }
        if (backend_targets[i].texture.width == width && backend_targets[i].texture.height == height)
        {
            backend_current_slot = i;
            return;
        }
    }

    int slot = empty_slot;
    if (slot < 0)
    {
        slot = backend_next_evict;
        backend_next_evict = (backend_next_evict + 1) % BACKEND_TARGET_SLOTS;
        UnloadRenderTexture(backend_targets[slot]);
    }
    backend_targets[slot] = LoadRenderTexture(width, height);
    // Clamping stops edge rows wrapping round; the filter is set per layer in BeginTarget.
    SetTextureWrap(backend_targets[slot].texture, TEXTURE_WRAP_CLAMP);
    backend_current_slot = slot;
}

void PostFXBackend_BeginTarget(int width, int height, float scale, Vector2d region_origin, bool smooth)
{
    EnsureTarget(width, height);
    // Point filtering keeps enlarged retro pixels sharp; bilinear averages a supersampled target's texels as it is
    // shrunk (at 2x, each window pixel samples exactly between four texels, so it is their mean).
    SetTextureFilter(backend_targets[backend_current_slot].texture, smooth ? TEXTURE_FILTER_BILINEAR : TEXTURE_FILTER_POINT);
    // The scissor stays on across a render-target switch, and the viewport clip is in window pixels,
    // which do not line up with the smaller target. So lift it while drawing into the target (the target
    // is sized to the region, which bounds the drawing anyway); Present puts it back.
    Gfx_SuspendClip();
    BeginTextureMode(backend_targets[backend_current_slot]);
    ClearBackground(BLANK); // Transparent: only the presented region is ever shown

    // Matrix calls apply to later vertices in reverse order, so this translates first, then scales.
    rlScalef(1.0f / scale, 1.0f / scale, 1.0f);
    rlTranslatef(-(float)region_origin.x, -(float)region_origin.y, 0.0f);
}
void PostFXBackend_EndTarget(void)
{
    EndTextureMode(); // Flushes the batch with the scale transform still applied, then resets it.
}

void PostFXBackend_Present(Vector2d region_origin, Vector2d region_size, float scale, const PostFxParams *params,
                           const PostFxCrt *crt)
{
    if (backend_current_slot < 0 || !IsRenderTextureValid(backend_targets[backend_current_slot]))
    {
        return; // Nothing was drawn into a target
    }
    const Texture2D *target_texture = &backend_targets[backend_current_slot].texture;
    float width = (float)target_texture->width;
    float height = (float)target_texture->height;

    // Resize the whole texture `scale` times from the region's top-left. Render textures are stored
    // upside down, so the source height is negated to flip it back. The resized image can overshoot
    // the region by up to one target texel on the right and bottom, so a scissor crops it.
    Rectangle source = {0.0f, 0.0f, width, -height};
    Rectangle dest = {(float)region_origin.x, (float)region_origin.y, width * scale, height * scale};
    BeginScissorMode((int)region_origin.x, (int)region_origin.y, (int)region_size.x, (int)region_size.y);
    static const PostFxParams neutral = {0}; // No levels, palette or dither: the shader leaves the colours alone
    if (params || crt)
    {
        // Retro layer and / or the CRT effect: through the shader.
        params = params ? params : &neutral;
        float crt_value[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        if (crt)
        {
            crt_value[0] = crt->curve;
            crt_value[1] = crt->scanline;
            crt_value[2] = crt->grille;
            crt_value[3] = crt->vignette;
        }
        float tex_size[2] = {width, height};
        SetShaderValue(backend_shader, loc_tex_size, tex_size, SHADER_UNIFORM_VEC2);
        SetShaderValue(backend_shader, loc_levels, &params->colour_levels, SHADER_UNIFORM_FLOAT);
        SetShaderValue(backend_shader, loc_dither, &params->dither_strength, SHADER_UNIFORM_FLOAT);
        float palette_size = (float)params->palette_count;
        float palette_mode = (float)params->palette_mode;
        SetShaderValue(backend_shader, loc_palette_size, &palette_size, SHADER_UNIFORM_FLOAT);
        SetShaderValue(backend_shader, loc_palette_mode, &palette_mode, SHADER_UNIFORM_FLOAT);
        SetShaderValue(backend_shader, loc_crt, crt_value, SHADER_UNIFORM_VEC4);
        if (params->palette_count > 0)
        {
            // The array is sent as consecutive vec3 values from element 0 (only the colours in use).
            SetShaderValueV(backend_shader, loc_palette, params->palette, SHADER_UNIFORM_VEC3, params->palette_count);
        }
        BeginShaderMode(backend_shader);
        DrawTexturePro(*target_texture, source, dest, (Vector2){0.0f, 0.0f}, 0.0f, WHITE);
        EndShaderMode();
    }
    else
    {
        // Supersampled layer: a plain filtered copy.
        DrawTexturePro(*target_texture, source, dest, (Vector2){0.0f, 0.0f}, 0.0f, WHITE);
    }
    EndScissorMode();
    Gfx_ResumeClip(); // Restore the viewport clip lifted in BeginTarget (or replaced by the crop above).
}
