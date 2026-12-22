/**********************************************************************************************
*
*   GFX3D (raylib implementation)
*
*   Implements gfx3d.h with raylib's rlgl, like the 2D view's lit solids (gfx2d_raylib.c): one vertex buffer with an
*   explicit layout, drawn with the 3D shader (lit_solid3d.vs + lit_solid.fs). The engine hands over its own matrices;
*   this file only folds in the frame's current 2D pixel transform (screen or post-process layer) and turns depth
*   testing on for the pass. It is the only 3D drawing file that needs to change with the graphics library.
*
**********************************************************************************************/
#include "raylib.h"
#include "rlgl.h"
#include <math.h>   // fmaxf
#include <stddef.h> // offsetof
#include "system/gfx2d.h" // Gfx_GetMinLineWidth (the line floor in a low-res layer)
#include "system/gfx3d.h"
#include "raymath.h" // MatrixMultiply (the frame's 2D transform); after the engine headers, whose EPSILON it then keeps
#include "common/log.h"
#include "system/shaders.h"      // SHADER_PATH (the source tree's files in a debug build)
#include "render_image_raylib.h" // RenderImage_ShaderLoaded / DiscardShader
#include "world/sun_shadow.h"    // SUN_SHADOW_MAP_SIZE, SUN_SHADOW_SLOPE_CLAMP (the map's size and bias, one source for C and the shader)

#define SUN_DEPTH_VS_PATH SHADER_PATH("sun_depth.vs")
#define SUN_DEPTH_FS_PATH SHADER_PATH("sun_depth.fs")
#define LIT3D_VS_PATH SHADER_PATH("lit_solid3d.vs")
#define LIT3D_FS_PATH SHADER_PATH("lit_solid.fs") // The 2D view's lighting, shared
#define LIT3D_MAX_VERTICES 6144                   // Buffered before a draw (a full buffer is drawn and refilled)
#define LINE3D_VS_PATH SHADER_PATH("line3d.vs")
#define LINE3D_FS_PATH SHADER_PATH("line3d.fs")
#define LINE3D_MAX_VERTICES 6144                  // Six per line
// Lines are cut where their w (depth in camera distances) drops below this: the near plane of Camera_ViewProjection
// (CAMERA_NEAR_DEPTH_RATIO), so a cut end is still a sensible pixel and the depth test keeps it.
#define LINE3D_MIN_W 0.11f // A little inside the near plane (0.1), so the line's depth pull keeps it in front of it
// Clip depth (of 2) shadow marks are drawn nearer than the ground they lie on, so the depth test lets them over it
// without fighting it: the lines' pull (line3d.vs DEPTH_PULL).
#define SHADOW_MARK_DEPTH_PULL 0.0004f

// One vertex as the shader reads it (vertexPosition, vertexTexCoord, vertexColor, vertexNormal).
typedef struct Lit3dVertex
{
    float x, y, z;                      // World-local position
    float u, v;                         // Texture coordinate
    unsigned char r, g, b, a;           // Surface colour
    float normal_x, normal_y, normal_z; // Outward unit normal
} Lit3dVertex;

static Shader lit3d_shader = {0};
static bool lit3d_tried = false; // Loading was attempted (once; a failure is not retried every frame)
static bool lit3d_ready = false;
static bool lit3d_in_pass = false;
static unsigned int lit3d_vao = 0;
static unsigned int lit3d_vbo = 0;
static Lit3dVertex lit3d_vertices[LIT3D_MAX_VERTICES];
static int lit3d_count = 0;
static Matrix4x4 lit3d_transform;  // World-local to pixels (homogeneous), from the engine
static Matrix lit3d_frame_mvp;     // The frame's 2D pixel transform when the pass began
static SceneLight lit3d_light;
static bool lit3d_depth_write = true;  // Whether the pending draws write depth (Gfx3d_SetDepthWrite)
static Gfx3dBlend lit3d_blend = GFX3D_BLEND_NORMAL; // How the pending triangles blend (Gfx3d_SetBlend)
static unsigned int lit3d_texture = 0; // GPU texture of the buffered triangles (the default white one when plain)

// The sun shadow map (Gfx3d_BeginSunShadow): a fixed-size depth texture on its own framebuffer, made on first use.
static Shader sun_shader = {0};            // Depth-only shader (sun_depth.vs / .fs)
static int sun_u_transform = -1;           // Its uTransform location
static bool sun_shader_tried = false;      // Loading was attempted (not retried every frame; F5 retries)
static bool sun_shader_ready = false;
static bool sun_map_tried = false;         // Making the framebuffer was attempted (once per run)
static unsigned int sun_fbo = 0;
static unsigned int sun_depth_texture = 0; // The sampled depth map
static unsigned int sun_colour_texture = 0; // Only when the driver wants a colour attachment to call the framebuffer complete
static bool sun_map_ready = false;         // A map has been rendered (persistent: cleared only by Gfx3d_BeginSunShadow)
static bool lit3d_sun_pass = false;        // Between Gfx3d_BeginSunShadow and Gfx3d_EndSunShadow
static bool lit3d_sun_shadow_on = false;   // The colour pass's current receiver (Gfx3d_SetSunShadow)
static Gfx3dSunShadow lit3d_sun_shadow;

// Uniform locations, looked up once per load.
enum
{
    LIT3D_U_TRANSFORM,
    LIT3D_U_MODE,
    LIT3D_U_TOWARD_SUN,
    LIT3D_U_SUN_STRENGTH,
    LIT3D_U_SUN_AMBIENT,
    LIT3D_U_BANDS,
    LIT3D_U_AMBIENT,
    LIT3D_U_LIGHT_COUNT,
    LIT3D_U_LIGHTS,
    LIT3D_U_LIGHT_COLOURS,
    LIT3D_U_DEPTH_PULL,
    LIT3D_U_SUN_MODEL,
    LIT3D_U_SUN_ELEVATION,
    LIT3D_U_SUN_SHADOW,
    LIT3D_U_SHADOW_MAP,
    LIT3D_U_SHADOW_MATRIX,
    LIT3D_U_SHADOW_PARAMS,
    LIT3D_U_COUNT
};
static int lit3d_uniforms[LIT3D_U_COUNT];

// Lines: their own shader (line3d.vs / .fs) and buffer. Each vertex is a line corner (vertexPosition, vertexNormal,
// vertexTexCoord, vertexColor).
typedef struct Line3dVertex
{
    float x, y, z;                // This end
    float other_x, other_y, other_z; // The other end
    float side, width;            // -1 or 1; width in window pixels
    unsigned char r, g, b, a;
} Line3dVertex;

static Shader line3d_shader = {0};
static bool line3d_tried = false;
static bool line3d_ready = false;
static unsigned int line3d_vao = 0;
static unsigned int line3d_vbo = 0;
static Line3dVertex line3d_vertices[LINE3D_MAX_VERTICES];
static int line3d_count = 0;
static int line3d_u_pixel = -1;
static int line3d_u_frame = -1;

// Compile the shader files and build the vertex array for them. A version that compiles replaces the running one (and
// its vertex array, as the attribute locations come from the shader); one that does not is discarded. True on success.
static bool Lit3d_Load(void)
{
    lit3d_tried = true;
    Shader fresh = LoadShader(LIT3D_VS_PATH, LIT3D_FS_PATH);
    if (!RenderImage_ShaderLoaded(fresh) || GetShaderLocation(fresh, "uTransform") < 0)
    {
        RenderImage_DiscardShader(fresh);
        return false;
    }
    if (lit3d_ready)
    {
        rlUnloadVertexArray(lit3d_vao);
        rlUnloadVertexBuffer(lit3d_vbo);
        UnloadShader(lit3d_shader);
    }
    lit3d_shader = fresh;
    static const char *const names[LIT3D_U_COUNT] = {"uTransform", "uMode",       "uTowardSun", "uSunStrength",
                                                     "uSunAmbient", "uBands",     "uAmbient",   "uLightCount",
                                                     "uLights",    "uLightColours", "uDepthPull",
                                                     "uSunModel",  "uSunElevation", "uSunShadow",
                                                     "uShadowMap", "uShadowMatrix", "uShadowParams"};
    for (int i = 0; i < LIT3D_U_COUNT; i++)
    {
        lit3d_uniforms[i] = GetShaderLocation(lit3d_shader, names[i]);
    }

    // One interleaved buffer, its four attributes at the shader's locations.
    lit3d_vao = rlLoadVertexArray();
    rlEnableVertexArray(lit3d_vao);
    lit3d_vbo = rlLoadVertexBuffer(NULL, (int)sizeof(lit3d_vertices), true);
    const int stride = (int)sizeof(Lit3dVertex);
    const int attributes[4][4] = {
        // location, components, type, byte offset
        {lit3d_shader.locs[SHADER_LOC_VERTEX_POSITION], 3, RL_FLOAT, (int)offsetof(Lit3dVertex, x)},
        {lit3d_shader.locs[SHADER_LOC_VERTEX_TEXCOORD01], 2, RL_FLOAT, (int)offsetof(Lit3dVertex, u)},
        {lit3d_shader.locs[SHADER_LOC_VERTEX_COLOR], 4, RL_UNSIGNED_BYTE, (int)offsetof(Lit3dVertex, r)},
        {lit3d_shader.locs[SHADER_LOC_VERTEX_NORMAL], 3, RL_FLOAT, (int)offsetof(Lit3dVertex, normal_x)},
    };
    for (int i = 0; i < 4; i++)
    {
        if (attributes[i][0] >= 0)
        {
            // Colours are bytes read as 0..1 (normalised); the rest are plain floats.
            rlSetVertexAttribute((unsigned int)attributes[i][0], attributes[i][1], attributes[i][2],
                                 attributes[i][2] == RL_UNSIGNED_BYTE, stride, attributes[i][3]);
            rlEnableVertexAttribute((unsigned int)attributes[i][0]);
        }
    }
    rlDisableVertexArray();
    lit3d_ready = true;
    return true;
}

// Compile the line shader and build its vertex array, as Lit3d_Load does for surfaces. True on success.
static bool Line3d_Load(void)
{
    line3d_tried = true;
    Shader fresh = LoadShader(LINE3D_VS_PATH, LINE3D_FS_PATH);
    if (!RenderImage_ShaderLoaded(fresh) || GetShaderLocation(fresh, "uPixel") < 0)
    {
        RenderImage_DiscardShader(fresh);
        return false;
    }
    if (line3d_ready)
    {
        rlUnloadVertexArray(line3d_vao);
        rlUnloadVertexBuffer(line3d_vbo);
        UnloadShader(line3d_shader);
    }
    line3d_shader = fresh;
    line3d_u_pixel = GetShaderLocation(line3d_shader, "uPixel");
    line3d_u_frame = GetShaderLocation(line3d_shader, "uFrame");

    line3d_vao = rlLoadVertexArray();
    rlEnableVertexArray(line3d_vao);
    line3d_vbo = rlLoadVertexBuffer(NULL, (int)sizeof(line3d_vertices), true);
    const int stride = (int)sizeof(Line3dVertex);
    const int attributes[4][4] = {
        {line3d_shader.locs[SHADER_LOC_VERTEX_POSITION], 3, RL_FLOAT, (int)offsetof(Line3dVertex, x)},
        {line3d_shader.locs[SHADER_LOC_VERTEX_NORMAL], 3, RL_FLOAT, (int)offsetof(Line3dVertex, other_x)},
        {line3d_shader.locs[SHADER_LOC_VERTEX_TEXCOORD01], 2, RL_FLOAT, (int)offsetof(Line3dVertex, side)},
        {line3d_shader.locs[SHADER_LOC_VERTEX_COLOR], 4, RL_UNSIGNED_BYTE, (int)offsetof(Line3dVertex, r)},
    };
    for (int i = 0; i < 4; i++)
    {
        if (attributes[i][0] >= 0)
        {
            rlSetVertexAttribute((unsigned int)attributes[i][0], attributes[i][1], attributes[i][2],
                                 attributes[i][2] == RL_UNSIGNED_BYTE, stride, attributes[i][3]);
            rlEnableVertexAttribute((unsigned int)attributes[i][0]);
        }
    }
    rlDisableVertexArray();
    line3d_ready = true;
    return true;
}

// The shader and vertex array, made on first use. False (and a warning, once) when they are unavailable.
static bool Lit3d_Ready(void)
{
    if (!lit3d_tried && !Lit3d_Load())
    {
        LOG_WARN("3D view unavailable (%s): nothing is drawn in it\n", LIT3D_VS_PATH);
    }
    return lit3d_ready;
}

// Our column-major matrix as raylib's (whose m0 .. m15 are also stored column by column).
static Matrix ToRaylibMatrix(Matrix4x4 m)
{
    return (Matrix){m.col1.x, m.col2.x, m.col3.x, m.col4.x, m.col1.y, m.col2.y, m.col3.y, m.col4.y,
                    m.col1.z, m.col2.z, m.col3.z, m.col4.z, m.col1.w, m.col2.w, m.col3.w, m.col4.w};
}

// The full clip transform: the engine's world-local to pixel (homogeneous) matrix, then the frame's 2D pixel transform
// applied to its pixel rows. The 2D transform is affine in x and y (an orthographic projection, possibly with a
// layer's scale), so on the homogeneous pixel (px w, py w, depth, w) it gives clip x and y times w; depth and w pass
// through for the GPU's divide and depth test.
static Matrix4x4 Lit3d_ClipTransform(void)
{
    const Matrix f = lit3d_frame_mvp; // raylib layout: row r is m(r), m(r + 4), m(r + 8), m(r + 12)
    Matrix4x4 frame = {(Vector4d){f.m0, f.m1, 0.0f, 0.0f}, (Vector4d){f.m4, f.m5, 0.0f, 0.0f},
                       (Vector4d){0.0f, 0.0f, 1.0f, 0.0f}, (Vector4d){f.m12, f.m13, 0.0f, 1.0f}};
    return Matrix4x4_Multiply(frame, lit3d_transform);
}

// Compile the sun's depth shader. A version that compiles replaces the running one; one that does not is discarded. The
// vertex array belongs to the lit shader, so the depth shader's attributes must sit at the same locations (raylib binds
// the default attribute names to fixed locations before linking, so they do); a mismatch makes the map unavailable. True
// on success.
static bool Sun_LoadShader(void)
{
    sun_shader_tried = true;
    if (!lit3d_ready)
    {
        return false;
    }
    Shader fresh = LoadShader(SUN_DEPTH_VS_PATH, SUN_DEPTH_FS_PATH);
    if (!RenderImage_ShaderLoaded(fresh) || GetShaderLocation(fresh, "uTransform") < 0 ||
        fresh.locs[SHADER_LOC_VERTEX_POSITION] != lit3d_shader.locs[SHADER_LOC_VERTEX_POSITION] ||
        fresh.locs[SHADER_LOC_VERTEX_TEXCOORD01] != lit3d_shader.locs[SHADER_LOC_VERTEX_TEXCOORD01] ||
        fresh.locs[SHADER_LOC_VERTEX_COLOR] != lit3d_shader.locs[SHADER_LOC_VERTEX_COLOR])
    {
        RenderImage_DiscardShader(fresh);
        LOG_WARN("sun shadows unavailable (depth shader %s did not compile or its attributes differ)\n",
                 SUN_DEPTH_VS_PATH);
        return false;
    }
    if (sun_shader_ready)
    {
        UnloadShader(sun_shader);
    }
    sun_shader = fresh;
    sun_u_transform = GetShaderLocation(sun_shader, "uTransform");
    sun_shader_ready = true;
    return true;
}

// Free the map's framebuffer and textures (safe when none exist).
static void Sun_FreeMap(void)
{
    if (sun_fbo)
    {
        rlUnloadFramebuffer(sun_fbo);
    }
    if (sun_depth_texture)
    {
        rlUnloadTexture(sun_depth_texture);
    }
    if (sun_colour_texture)
    {
        rlUnloadTexture(sun_colour_texture);
    }
    sun_fbo = sun_depth_texture = sun_colour_texture = 0;
    sun_map_ready = false;
}

// Make the map's framebuffer once, as raylib's own shadow-map example does: a depth texture attached alone (rlLoadTextureDepth
// gives a sampleable, nearest-filtered, edge-clamped texture on GL 3.3). A driver that will not call a framebuffer with no
// colour attachment complete gets a small unused colour texture as well (logged once). False (and a warning, once)
// leaves the run without sun shadows.
static bool Sun_MakeMap(void)
{
    sun_map_tried = true;
    sun_fbo = rlLoadFramebuffer();
    sun_depth_texture = rlLoadTextureDepth(SUN_SHADOW_MAP_SIZE, SUN_SHADOW_MAP_SIZE, false);
    if (sun_fbo && sun_depth_texture)
    {
        rlFramebufferAttach(sun_fbo, sun_depth_texture, RL_ATTACHMENT_DEPTH, RL_ATTACHMENT_TEXTURE2D, 0);
        if (rlFramebufferComplete(sun_fbo))
        {
            return true;
        }
        // Retry with a colour attachment the shader never writes meaningfully.
        sun_colour_texture = rlLoadTexture(NULL, SUN_SHADOW_MAP_SIZE, SUN_SHADOW_MAP_SIZE,
                                           RL_PIXELFORMAT_UNCOMPRESSED_R8G8B8A8, 1);
        if (sun_colour_texture)
        {
            rlFramebufferAttach(sun_fbo, sun_colour_texture, RL_ATTACHMENT_COLOR_CHANNEL0, RL_ATTACHMENT_TEXTURE2D, 0);
            if (rlFramebufferComplete(sun_fbo))
            {
                LOG_WARN("sun shadow map: a depth-only framebuffer is incomplete on this driver, using a colour attachment too\n");
                return true;
            }
        }
    }
    LOG_WARN("sun shadows unavailable (the %d x %d depth map could not be made, even with a colour attachment)\n",
             SUN_SHADOW_MAP_SIZE, SUN_SHADOW_MAP_SIZE);
    Sun_FreeMap();
    return false;
}

// Draw the buffered casters' triangles into the sun's map: the depth shader with the (sun clip) transform as it is, both
// sides of every triangle, the triangle's texture bound for the alpha cut-off. Empties the buffer.
static void SunDepth_Flush(void)
{
    rlUpdateVertexBuffer(lit3d_vbo, lit3d_vertices, lit3d_count * (int)sizeof(Lit3dVertex), 0);
    rlEnableShader(sun_shader.id);
    rlSetUniformMatrix(sun_u_transform, ToRaylibMatrix(lit3d_transform));
    int texture_unit = 0;
    rlSetUniform(sun_shader.locs[SHADER_LOC_MAP_DIFFUSE], &texture_unit, RL_SHADER_UNIFORM_INT, 1);
    rlActiveTextureSlot(0);
    rlEnableTexture(lit3d_texture);
    rlDisableBackfaceCulling();
    rlEnableVertexArray(lit3d_vao);
    rlDrawVertexArray(0, lit3d_count);
    rlDisableVertexArray();
    rlEnableBackfaceCulling();
    rlDisableTexture();
    rlDisableShader();
    lit3d_count = 0;
}

// Set the GPU blending and depth writing for `blend`. The shadow modes use separate colour and alpha factors (result =
// source x first + target x second, per channel group): MARK keeps the colour (0, 1) and zeroes the alpha (0, 0);
// CLEAR keeps the colour and writes the source's alpha, which is 1 (1, 0); ADD_UNSHADOWED adds the source colour scaled
// by the target's alpha (target alpha, 1), so a marked pixel (alpha 0) gains nothing, and keeps the alpha (0, 1). None of
// them writes depth: the ground under them keeps its own. NORMAL is the 2D drawing's alpha blending and the pass's
// depth writing (Gfx3d_SetDepthWrite).
static void Lit3d_ApplyBlend(Gfx3dBlend blend)
{
    switch (blend)
    {
    case GFX3D_BLEND_MARK_SHADOW:
        rlSetBlendFactorsSeparate(RL_ZERO, RL_ONE, RL_ZERO, RL_ZERO, RL_FUNC_ADD, RL_FUNC_ADD);
        break;
    case GFX3D_BLEND_CLEAR_SHADOW:
        rlSetBlendFactorsSeparate(RL_ZERO, RL_ONE, RL_ONE, RL_ZERO, RL_FUNC_ADD, RL_FUNC_ADD);
        break;
    case GFX3D_BLEND_ADD_UNSHADOWED:
        rlSetBlendFactorsSeparate(RL_DST_ALPHA, RL_ONE, RL_ZERO, RL_ONE, RL_FUNC_ADD, RL_FUNC_ADD);
        break;
    case GFX3D_BLEND_NORMAL:
    default:
        rlSetBlendMode(RL_BLEND_ALPHA);
        if (lit3d_depth_write)
        {
            rlEnableDepthMask();
        }
        return;
    }
    rlSetBlendMode(RL_BLEND_CUSTOM_SEPARATE);
    rlDisableDepthMask();
}

// Draw the buffered triangles with the current transform, lighting and blending, then empty the buffer.
static void Lit3d_Flush(void)
{
    if (lit3d_count == 0)
    {
        return;
    }
    if (lit3d_sun_pass)
    {
        SunDepth_Flush(); // The sun's map takes depth only: no lighting, blending or lines
        return;
    }
    rlUpdateVertexBuffer(lit3d_vbo, lit3d_vertices, lit3d_count * (int)sizeof(Lit3dVertex), 0);
    // Blending first: a blend change makes rlgl draw its own (empty) batch, which may switch shaders.
    Lit3d_ApplyBlend(lit3d_blend);
    rlEnableShader(lit3d_shader.id);
    rlSetUniformMatrix(lit3d_uniforms[LIT3D_U_TRANSFORM], ToRaylibMatrix(Lit3d_ClipTransform()));
    int texture_unit = 0;
    rlSetUniform(lit3d_shader.locs[SHADER_LOC_MAP_DIFFUSE], &texture_unit, RL_SHADER_UNIFORM_INT, 1);

    // The lighting, packed as the shader's arrays (as the 2D view's lit solids do).
    float lights[SCENE_MAX_POINT_LIGHTS][4] = {0};
    float colours[SCENE_MAX_POINT_LIGHTS][4] = {0}; // rgb = colour x intensity, w = the light's falloff
    int light_count = lit3d_light.point_count < SCENE_MAX_POINT_LIGHTS ? lit3d_light.point_count : SCENE_MAX_POINT_LIGHTS;
    for (int i = 0; i < light_count; i++)
    {
        const ScenePointLight *point = &lit3d_light.points[i];
        lights[i][0] = point->position.x;
        lights[i][1] = point->position.y;
        lights[i][2] = point->radius;
        lights[i][3] = point->height;
        colours[i][0] = point->red;
        colours[i][1] = point->green;
        colours[i][2] = point->blue;
        colours[i][3] = point->falloff;
    }
    int mode = 0; // Surfaces (the shader's wall mode)
    float toward_sun[2] = {lit3d_light.toward_sun.x, lit3d_light.toward_sun.y};
    float ambient[3] = {lit3d_light.ambient_red, lit3d_light.ambient_green, lit3d_light.ambient_blue};
    rlSetUniform(lit3d_uniforms[LIT3D_U_MODE], &mode, RL_SHADER_UNIFORM_INT, 1);
    rlSetUniform(lit3d_uniforms[LIT3D_U_TOWARD_SUN], toward_sun, RL_SHADER_UNIFORM_VEC2, 1);
    rlSetUniform(lit3d_uniforms[LIT3D_U_SUN_STRENGTH], &lit3d_light.strength, RL_SHADER_UNIFORM_FLOAT, 1);
    rlSetUniform(lit3d_uniforms[LIT3D_U_SUN_AMBIENT], &lit3d_light.ambient, RL_SHADER_UNIFORM_FLOAT, 1);
    rlSetUniform(lit3d_uniforms[LIT3D_U_BANDS], &lit3d_light.shade_bands, RL_SHADER_UNIFORM_INT, 1);
    rlSetUniform(lit3d_uniforms[LIT3D_U_AMBIENT], ambient, RL_SHADER_UNIFORM_VEC3, 1);
    rlSetUniform(lit3d_uniforms[LIT3D_U_LIGHT_COUNT], &light_count, RL_SHADER_UNIFORM_INT, 1);
    rlSetUniform(lit3d_uniforms[LIT3D_U_LIGHTS], lights, RL_SHADER_UNIFORM_VEC4, SCENE_MAX_POINT_LIGHTS);
    rlSetUniform(lit3d_uniforms[LIT3D_U_LIGHT_COLOURS], colours, RL_SHADER_UNIFORM_VEC4, SCENE_MAX_POINT_LIGHTS);
    const bool marking = lit3d_blend == GFX3D_BLEND_MARK_SHADOW || lit3d_blend == GFX3D_BLEND_CLEAR_SHADOW;
    float depth_pull = marking ? SHADOW_MARK_DEPTH_PULL : 0.0f;
    rlSetUniform(lit3d_uniforms[LIT3D_U_DEPTH_PULL], &depth_pull, RL_SHADER_UNIFORM_FLOAT, 1);

    // The sun: this backend alone sets the elevation model, so the 2D view (which never does) keeps the flat sun.
    int sun_model = 1;
    float sun_elevation[2] = {cosf(lit3d_light.sun_elevation), sinf(lit3d_light.sun_elevation)};
    const bool sun_shadow_lookup = lit3d_sun_shadow_on && sun_map_ready;
    int sun_shadow = sun_shadow_lookup ? 1 : 0;
    int shadow_unit = 1; // The map sits on texture unit 1, beside the surface's texture on unit 0
    rlSetUniform(lit3d_uniforms[LIT3D_U_SUN_MODEL], &sun_model, RL_SHADER_UNIFORM_INT, 1);
    rlSetUniform(lit3d_uniforms[LIT3D_U_SUN_ELEVATION], sun_elevation, RL_SHADER_UNIFORM_VEC2, 1);
    rlSetUniform(lit3d_uniforms[LIT3D_U_SUN_SHADOW], &sun_shadow, RL_SHADER_UNIFORM_INT, 1);
    rlSetUniform(lit3d_uniforms[LIT3D_U_SHADOW_MAP], &shadow_unit, RL_SHADER_UNIFORM_INT, 1);
    if (sun_shadow_lookup)
    {
        const float params[4] = {(float)SUN_SHADOW_MAP_SIZE, lit3d_sun_shadow.depth_per_texel,
                                 lit3d_sun_shadow.normal_offset, SUN_SHADOW_SLOPE_CLAMP};
        rlSetUniformMatrix(lit3d_uniforms[LIT3D_U_SHADOW_MATRIX], ToRaylibMatrix(lit3d_sun_shadow.local_to_sun));
        rlSetUniform(lit3d_uniforms[LIT3D_U_SHADOW_PARAMS], params, RL_SHADER_UNIFORM_VEC4, 1);
        rlActiveTextureSlot(1);
        rlEnableTexture(sun_depth_texture);
    }

    // Both sides of every triangle are drawn (either winding is accepted).
    rlActiveTextureSlot(0);
    rlEnableTexture(lit3d_texture);
    rlDisableBackfaceCulling();
    rlEnableVertexArray(lit3d_vao);
    rlDrawVertexArray(0, lit3d_count);
    rlDisableVertexArray();
    rlEnableBackfaceCulling();
    rlDisableTexture();
    if (sun_shadow_lookup)
    {
        rlActiveTextureSlot(1); // Unbind the map again and put the active slot back for the 2D drawing
        rlDisableTexture();
        rlActiveTextureSlot(0);
    }
    rlDisableShader();
    Lit3d_ApplyBlend(GFX3D_BLEND_NORMAL); // Lines and 2D drawing keep the usual blending
    lit3d_count = 0;
}

// Draw the buffered lines with the current transform, then empty the buffer. Lines without their shader are dropped.
static void Line3d_Flush(void)
{
    if (line3d_count == 0 || !line3d_ready || lit3d_sun_pass)
    {
        line3d_count = 0; // (Lines never cast: the sun's pass drops them)
        return;
    }
    rlUpdateVertexBuffer(line3d_vbo, line3d_vertices, line3d_count * (int)sizeof(Line3dVertex), 0);
    rlEnableShader(line3d_shader.id);
    rlSetUniformMatrix(line3d_u_pixel, ToRaylibMatrix(lit3d_transform));
    rlSetUniformMatrix(line3d_u_frame, lit3d_frame_mvp);
    rlDisableBackfaceCulling();
    rlEnableVertexArray(line3d_vao);
    rlDrawVertexArray(0, line3d_count);
    rlDisableVertexArray();
    rlEnableBackfaceCulling();
    rlDisableShader();
    line3d_count = 0;
}

// Draw everything pending (surfaces, then lines over them).
static void Gfx3d_FlushAll(void)
{
    Lit3d_Flush();
    Line3d_Flush();
}

void Gfx3d_DrawLine(Vector3d start, Vector3d end, float width, ColourRgba colour)
{
    if (!lit3d_in_pass || lit3d_sun_pass || width <= 0.0f || colour.a == 0)
    {
        return;
    }
    // Never thinner than the 2D view's floor: inside a low-res layer that is one retro pixel, without which a thin line
    // falls between pixel centres and breaks into dashes.
    width = fmaxf(width, Gfx_GetMinLineWidth());
    // Cut the line where it passes the near limit (w = LINE3D_MIN_W) instead of dropping it, so a long line running
    // toward and past the camera still shows its visible part; a line wholly behind is skipped. w is affine along the
    // segment, so the crossing is at t = (min - w0) / (w1 - w0).
    float w_start = 0.0f;
    float w_end = 0.0f;
    Matrix4x4_TransformPoint(lit3d_transform, start, &w_start);
    Matrix4x4_TransformPoint(lit3d_transform, end, &w_end);
    if (w_start < LINE3D_MIN_W && w_end < LINE3D_MIN_W)
    {
        return;
    }
    if (w_start < LINE3D_MIN_W || w_end < LINE3D_MIN_W)
    {
        float t = (LINE3D_MIN_W - w_start) / (w_end - w_start);
        Vector3d crossing = VectorSum_3d(start, VectorScale_3d(VectorDiff_3d(end, start), t));
        if (w_start < LINE3D_MIN_W)
        {
            start = crossing;
        }
        else
        {
            end = crossing;
        }
    }
    if (line3d_count + 6 > LINE3D_MAX_VERTICES)
    {
        Line3d_Flush();
    }
    // The quad: two corners at each end, one either side.
    Line3dVertex corners[4] = {
        {start.x, start.y, start.z, end.x, end.y, end.z, 1.0f, width, colour.r, colour.g, colour.b, colour.a},
        {start.x, start.y, start.z, end.x, end.y, end.z, -1.0f, width, colour.r, colour.g, colour.b, colour.a},
        // At the far end the "other end" is the start, so its across direction is reversed: the sides swap to match.
        {end.x, end.y, end.z, start.x, start.y, start.z, 1.0f, width, colour.r, colour.g, colour.b, colour.a},
        {end.x, end.y, end.z, start.x, start.y, start.z, -1.0f, width, colour.r, colour.g, colour.b, colour.a},
    };
    // Corner 2 sits on the same side as corner 1 (its across is reversed), corner 3 on the side of corner 0.
    line3d_vertices[line3d_count++] = corners[0];
    line3d_vertices[line3d_count++] = corners[1];
    line3d_vertices[line3d_count++] = corners[2];
    line3d_vertices[line3d_count++] = corners[0];
    line3d_vertices[line3d_count++] = corners[2];
    line3d_vertices[line3d_count++] = corners[3];
}

bool Gfx3d_Begin(void)
{
    lit3d_in_pass = false;
    if (!Lit3d_Ready())
    {
        return false;
    }
    if (!line3d_tried && !Line3d_Load())
    {
        LOG_WARN("3D view lines unavailable (%s): outlines are not drawn\n", LINE3D_VS_PATH);
    }
    line3d_count = 0;
    rlDrawRenderBatchActive(); // 2D drawing queued before the pass goes first
    lit3d_frame_mvp = MatrixMultiply(rlGetMatrixModelview(), rlGetMatrixProjection());
    lit3d_transform = IDENTITY_MATRIX_4x4;
    lit3d_light = SceneLight_Unlit();
    lit3d_texture = rlGetTextureIdDefault();
    lit3d_depth_write = true;
    lit3d_blend = GFX3D_BLEND_NORMAL;
    lit3d_sun_pass = false;
    lit3d_sun_shadow_on = false; // Each pass names its receivers afresh (the 2D view's bodies never have one)
    lit3d_count = 0;
    rlEnableDepthTest();
    rlEnableDepthMask();
    lit3d_in_pass = true;
    return true;
}

bool Gfx3d_BeginSunShadow(void)
{
    // The vertex array belongs to the lit shader; the map and its shader are made on first use, and a failure is final
    // for the run (F5 retries the shader).
    if (lit3d_in_pass || !Lit3d_Ready())
    {
        return false;
    }
    if (!sun_shader_tried && !Sun_LoadShader())
    {
        return false;
    }
    if (!sun_shader_ready || (!sun_map_tried && !Sun_MakeMap()) || !sun_fbo)
    {
        return false;
    }
    // BeginTextureMode (not raw rlgl) saves and restores the viewport, projection and scissor state; it also draws what
    // 2D drawing has queued. Its target only needs the framebuffer id and size.
    RenderTexture2D target = {0};
    target.id = sun_fbo;
    target.texture.width = SUN_SHADOW_MAP_SIZE;
    target.texture.height = SUN_SHADOW_MAP_SIZE;
    BeginTextureMode(target);
    rlEnableDepthMask(); // glClear honours the depth mask, so it must be on before the clear
    rlClearColor(0, 0, 0, 0);
    rlClearScreenBuffers(); // Depth to 1.0 (nothing between the sun and a point)
    rlEnableDepthTest();
    line3d_count = 0;
    lit3d_transform = IDENTITY_MATRIX_4x4;
    lit3d_texture = rlGetTextureIdDefault();
    lit3d_depth_write = true;
    lit3d_blend = GFX3D_BLEND_NORMAL;
    lit3d_count = 0;
    sun_map_ready = false; // Becomes true only when the pass ends
    lit3d_sun_shadow_on = false;
    lit3d_sun_pass = true;
    lit3d_in_pass = true;
    return true;
}

void Gfx3d_EndSunShadow(void)
{
    if (!lit3d_sun_pass)
    {
        return;
    }
    Lit3d_Flush();
    EndTextureMode();
    rlDisableDepthTest();
    lit3d_sun_pass = false;
    lit3d_in_pass = false;
    sun_map_ready = true;
}

bool Gfx3d_InSunShadow(void)
{
    return lit3d_sun_pass;
}

void Gfx3d_SetSunShadow(const Gfx3dSunShadow *shadow)
{
    if (!lit3d_in_pass || lit3d_sun_pass)
    {
        return;
    }
    Lit3d_Flush(); // The pending triangles belong to the previous receiver
    lit3d_sun_shadow_on = shadow != NULL;
    if (shadow)
    {
        lit3d_sun_shadow = *shadow;
    }
}

void Gfx3d_SetDepthWrite(bool enabled)
{
    if (lit3d_in_pass && !lit3d_sun_pass && enabled != lit3d_depth_write)
    {
        Gfx3d_FlushAll(); // The pending draws keep the setting they were made with
        lit3d_depth_write = enabled;
        if (enabled)
        {
            rlEnableDepthMask();
        }
        else
        {
            rlDisableDepthMask();
        }
    }
}

void Gfx3d_SetBlend(Gfx3dBlend blend)
{
    if (lit3d_in_pass && !lit3d_sun_pass && blend != lit3d_blend)
    {
        Lit3d_Flush(); // The pending triangles keep the blending they were made with
        lit3d_blend = blend;
    }
}

void Gfx3d_SetTransform(Matrix4x4 local_to_pixel)
{
    if (lit3d_in_pass)
    {
        Gfx3d_FlushAll(); // The pending triangles and lines belong to the previous transform
        lit3d_transform = local_to_pixel;
    }
}

void Gfx3d_SetLight(const SceneLight *light)
{
    if (lit3d_in_pass && !lit3d_sun_pass && light)
    {
        Lit3d_Flush(); // The pending triangles belong to the previous lighting
        lit3d_light = *light;
    }
}

// Append one vertex (the caller has made room).
static void Lit3d_Append(const Gfx3dVertex *vertex)
{
    lit3d_vertices[lit3d_count++] =
        (Lit3dVertex){vertex->position.x, vertex->position.y, vertex->position.z, (float)vertex->uv.x, (float)vertex->uv.y,
                      vertex->colour.r,   vertex->colour.g,   vertex->colour.b,   vertex->colour.a,
                      vertex->normal.x,   vertex->normal.y,   vertex->normal.z};
}

void Gfx3d_DrawTriangle(TextureId texture_id, const Gfx3dVertex *a, const Gfx3dVertex *b, const Gfx3dVertex *c)
{
    if (!lit3d_in_pass || !a || !b || !c)
    {
        return;
    }
    // A texture change or a full buffer draws what is pending first.
    const Texture2D *texture = (texture_id != INVALID_TEXTURE_ID) ? TextureRegistry_Get(texture_id) : NULL;
    unsigned int gpu_texture = texture ? texture->id : rlGetTextureIdDefault();
    if ((lit3d_count > 0 && gpu_texture != lit3d_texture) || lit3d_count + 3 > LIT3D_MAX_VERTICES)
    {
        Lit3d_Flush();
    }
    lit3d_texture = gpu_texture;
    Lit3d_Append(a);
    Lit3d_Append(b);
    Lit3d_Append(c);
}

void Gfx3d_End(void)
{
    if (!lit3d_in_pass)
    {
        return;
    }
    Gfx3d_FlushAll();
    rlEnableDepthMask(); // Back to the default for whatever draws next
    rlDisableDepthTest();
    lit3d_in_pass = false;
}

bool Gfx3d_Reload(void)
{
    bool surfaces = Lit3d_Load();
    bool lines = Line3d_Load();
    bool depth = Sun_LoadShader(); // After the lit shader: its attributes are checked against that one's
    return surfaces && lines && depth;
}

void Gfx3d_Shutdown(void)
{
    if (sun_shader_ready)
    {
        UnloadShader(sun_shader);
    }
    sun_shader_ready = false;
    sun_shader_tried = false;
    Sun_FreeMap();
    sun_map_tried = false;
    if (lit3d_ready)
    {
        rlUnloadVertexArray(lit3d_vao);
        rlUnloadVertexBuffer(lit3d_vbo);
        UnloadShader(lit3d_shader);
    }
    lit3d_ready = false;
    lit3d_tried = false;
    if (line3d_ready)
    {
        rlUnloadVertexArray(line3d_vao);
        rlUnloadVertexBuffer(line3d_vbo);
        UnloadShader(line3d_shader);
    }
    line3d_ready = false;
    line3d_tried = false;
}
