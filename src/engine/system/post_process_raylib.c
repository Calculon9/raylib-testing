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
#include "render_image_raylib.h" // RenderImage_ShaderLoaded / DiscardShader (a failed compile is not used)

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
static int loc_pattern = -1;      // uPattern: pattern type, spacing, thickness, darkness
static int loc_screen = -1;       // uScreen: pattern angle (radians), mask type, mask width, mask strength
static int loc_vignette = -1;     // uVignette: strength, radius, falloff, roundness
static int loc_warp = -1;         // uWarp: curve, corner radius
// The look's other settings, packed four to a vec4 (see post_process.fs for what each component is).
static int loc_pixel = -1;       // uPixel: aspect, texels per retro pixel, chroma, soft
static int loc_tone = -1;        // uTone: exposure, brightness, contrast, gamma
static int loc_tone2 = -1;       // uTone2: toe, shoulder, saturation, vibrance
static int loc_colour = -1;      // uColour: hue (radians), temperature, tint, split
static int loc_shadow = -1;      // uShadow: shadow colour, split balance
static int loc_highlight = -1;   // uHighlight: highlight colour, haze
static int loc_haze = -1;        // uHazeColour: haze colour, quantise
static int loc_levels_rgb = -1;  // uLevelsRgb: red, green, blue levels, grain colour
static int loc_dither_set = -1;  // uDitherSet: type, scale, rate, angle (radians)
static int loc_dither_grid = -1; // uDitherGrid: 0 cells of retro pixels, 1 of window pixels
static int loc_edge = -1;        // uEdge: edge colour, edge strength
static int loc_finish = -1;      // uFinish: edge threshold, grain, grain size, grain rate
static int loc_time = -1;        // uTime: seconds since start (animated dither and grain)

// Build the full fragment shader (platform header + body) and compile it into `out`. The header declares the version,
// the in/out variables and the FRAG_TEXCOORD / OUT_COLOUR #defines the body is written against, so one body serves
// GLSL 330 (desktop) and GLSL ES 100 (web). False (with nothing left to release) when it does not compile.
static bool CompileBackendShader(const char *shader_body, Shader *out)
{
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

    Shader fresh = LoadShaderFromMemory(NULL, source); // NULL vertex shader = raylib's default
    Deallocate((void **)&source, source_bytes);
    if (!RenderImage_ShaderLoaded(fresh))
    {
        RenderImage_DiscardShader(fresh);
        return false;
    }
    *out = fresh;
    return true;
}

// Make `shader` the backend's shader (releasing the one it replaces) and look its uniforms up.
static void UseBackendShader(Shader shader)
{
    if (backend_shader_loaded)
    {
        UnloadShader(backend_shader);
    }
    backend_shader = shader;
    loc_tex_size = GetShaderLocation(backend_shader, "uTexSize");
    loc_levels = GetShaderLocation(backend_shader, "uLevels");
    loc_dither = GetShaderLocation(backend_shader, "uDither");
    loc_palette = GetShaderLocation(backend_shader, "uPalette");
    loc_palette_size = GetShaderLocation(backend_shader, "uPaletteSize");
    loc_palette_mode = GetShaderLocation(backend_shader, "uPaletteMode");
    loc_pattern = GetShaderLocation(backend_shader, "uPattern");
    loc_screen = GetShaderLocation(backend_shader, "uScreen");
    loc_vignette = GetShaderLocation(backend_shader, "uVignette");
    loc_warp = GetShaderLocation(backend_shader, "uWarp");
    loc_pixel = GetShaderLocation(backend_shader, "uPixel");
    loc_tone = GetShaderLocation(backend_shader, "uTone");
    loc_tone2 = GetShaderLocation(backend_shader, "uTone2");
    loc_colour = GetShaderLocation(backend_shader, "uColour");
    loc_shadow = GetShaderLocation(backend_shader, "uShadow");
    loc_highlight = GetShaderLocation(backend_shader, "uHighlight");
    loc_haze = GetShaderLocation(backend_shader, "uHazeColour");
    loc_levels_rgb = GetShaderLocation(backend_shader, "uLevelsRgb");
    loc_dither_set = GetShaderLocation(backend_shader, "uDitherSet");
    loc_dither_grid = GetShaderLocation(backend_shader, "uDitherGrid");
    loc_edge = GetShaderLocation(backend_shader, "uEdge");
    loc_finish = GetShaderLocation(backend_shader, "uFinish");
    loc_time = GetShaderLocation(backend_shader, "uTime");
    backend_shader_loaded = true;
}

bool PostFXBackend_Init(const char *shader_body)
{
    if (backend_shader_loaded)
    {
        return true;
    }
    Shader shader;
    if (!CompileBackendShader(shader_body, &shader))
    {
        LOG_ERROR("POSTFX: shader failed to compile");
        return false;
    }
    UseBackendShader(shader);
    return true;
}

bool PostFXBackend_Reload(const char *shader_body)
{
    Shader shader;
    if (!CompileBackendShader(shader_body, &shader))
    {
        return false; // The running shader stays
    }
    UseBackendShader(shader);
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

// Send the look's settings beyond the classic three (packed four to a vec4; post_process.fs unpacks them).
static void SetLookUniforms(const PostFxParams *p, float block)
{
    const float degrees_to_radians = PI / 180.0f;
    float pixel[4] = {p->pixel_aspect, block, p->chroma, p->sampling == POSTFX_SAMPLING_SOFT ? 1.0f : 0.0f};
    float tone[4] = {p->exposure, p->brightness, p->contrast, p->gamma};
    float tone2[4] = {p->toe, p->shoulder, p->saturation, p->vibrance};
    float colour[4] = {p->hue * degrees_to_radians, p->temperature, p->tint, p->split};
    float shadow[4] = {p->shadow_colour[0], p->shadow_colour[1], p->shadow_colour[2], p->split_balance};
    float highlight[4] = {p->highlight_colour[0], p->highlight_colour[1], p->highlight_colour[2], p->haze};
    float haze[4] = {p->haze_colour[0], p->haze_colour[1], p->haze_colour[2], (float)p->quantise};
    float levels_rgb[4] = {p->levels_rgb[0], p->levels_rgb[1], p->levels_rgb[2], (float)p->grain_colour};
    // The shader numbers its patterns 0 bayer2, 1 bayer4, 2 bayer8, 3 noise ..: BAYER picks one of the first three by its
    // grid size (log2 of 2, 4, 8 is 1, 2, 3), and every later pattern sits two places further on.
    float shader_dither = (p->dither_type == POSTFX_DITHER_BAYER) ? log2f(p->dither_matrix) - 1.0f
                                                                  : (float)(p->dither_type + 2);
    float dither_set[4] = {shader_dither, p->dither_scale, p->dither_rate, p->dither_angle * degrees_to_radians};
    float edge[4] = {p->edge_colour[0], p->edge_colour[1], p->edge_colour[2], p->edge};
    float finish[4] = {p->edge_threshold, p->grain, p->grain_size, p->grain_rate};
    float time = (float)GetTime();
    SetShaderValue(backend_shader, loc_pixel, pixel, SHADER_UNIFORM_VEC4);
    SetShaderValue(backend_shader, loc_tone, tone, SHADER_UNIFORM_VEC4);
    SetShaderValue(backend_shader, loc_tone2, tone2, SHADER_UNIFORM_VEC4);
    SetShaderValue(backend_shader, loc_colour, colour, SHADER_UNIFORM_VEC4);
    SetShaderValue(backend_shader, loc_shadow, shadow, SHADER_UNIFORM_VEC4);
    SetShaderValue(backend_shader, loc_highlight, highlight, SHADER_UNIFORM_VEC4);
    SetShaderValue(backend_shader, loc_haze, haze, SHADER_UNIFORM_VEC4);
    SetShaderValue(backend_shader, loc_levels_rgb, levels_rgb, SHADER_UNIFORM_VEC4);
    SetShaderValue(backend_shader, loc_dither_set, dither_set, SHADER_UNIFORM_VEC4);
    const float dither_grid = (p->dither_grid == POSTFX_DITHER_GRID_SCREEN) ? 1.0f : 0.0f;
    SetShaderValue(backend_shader, loc_dither_grid, &dither_grid, SHADER_UNIFORM_FLOAT);
    SetShaderValue(backend_shader, loc_edge, edge, SHADER_UNIFORM_VEC4);
    SetShaderValue(backend_shader, loc_finish, finish, SHADER_UNIFORM_VEC4);
    SetShaderValue(backend_shader, loc_time, &time, SHADER_UNIFORM_FLOAT);
}
// Send the screen effects (packed as post_process.fs reads them).
static void SetEffectsUniforms(const PostFxEffects *e)
{
    const float degrees_to_radians = PI / 180.0f;
    float pattern[4] = {(float)e->pattern, e->pattern_spacing, e->pattern_thickness, e->pattern_dark};
    float screen[4] = {e->pattern_angle * degrees_to_radians, (float)e->mask, e->mask_width, e->mask_strength};
    float vignette[4] = {e->vignette, e->vignette_radius, e->vignette_falloff, e->vignette_roundness};
    float warp[2] = {e->curve, e->corner};
    SetShaderValue(backend_shader, loc_pattern, pattern, SHADER_UNIFORM_VEC4);
    SetShaderValue(backend_shader, loc_screen, screen, SHADER_UNIFORM_VEC4);
    SetShaderValue(backend_shader, loc_vignette, vignette, SHADER_UNIFORM_VEC4);
    SetShaderValue(backend_shader, loc_warp, warp, SHADER_UNIFORM_VEC2);
}

void PostFXBackend_Present(Vector2d region_origin, Vector2d region_size, float scale, float block,
                           const PostFxParams *params, const PostFxEffects *effects)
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
    static const PostFxParams neutral = POSTFX_PARAMS_NEUTRAL; // Every setting neutral: the shader leaves the colours alone
    static const PostFxEffects no_effects = POSTFX_EFFECTS_NEUTRAL; // Every effect off
    if (params || effects)
    {
        // Retro layer and / or the screen effects: through the shader.
        params = params ? params : &neutral;
        SetEffectsUniforms(effects ? effects : &no_effects);
        float tex_size[2] = {width, height};
        SetShaderValue(backend_shader, loc_tex_size, tex_size, SHADER_UNIFORM_VEC2);
        SetShaderValue(backend_shader, loc_levels, &params->colour_levels, SHADER_UNIFORM_FLOAT);
        SetShaderValue(backend_shader, loc_dither, &params->dither_strength, SHADER_UNIFORM_FLOAT);
        float palette_size = (float)params->palette_count;
        float palette_mode = (float)params->quantise; // Match by colour = nearest, by brightness = ramp
        SetShaderValue(backend_shader, loc_palette_size, &palette_size, SHADER_UNIFORM_FLOAT);
        SetShaderValue(backend_shader, loc_palette_mode, &palette_mode, SHADER_UNIFORM_FLOAT);
        SetLookUniforms(params, block);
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
