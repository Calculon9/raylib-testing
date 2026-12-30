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
#include <string.h> // memcpy (a retained mesh grows)
#include "math/line_raster.h" // LineRasterWidth: the one rule for how wide a line is drawn in a low-res layer
#include "system/gfx2d.h" // Gfx2d_GetLineSampling (the layer's sample spacing)
#include "system/gfx3d.h"
#include "raymath.h" // MatrixMultiply (the frame's 2D transform); after the engine headers, whose EPSILON it then keeps
#include "common/log.h"
#include "memory/cmemory.h" // A retained mesh's CPU buffers
#include "system/shaders.h"      // SHADER_PATH (the source tree's files in a debug build)
#include "render_batch_raylib.h" // RenderBatch_*: the shader and vertex-array loader and the SceneLight upload, shared with 2D
#include "world/sun_shadow.h"    // SUN_SHADOW_MAP_SIZE, SUN_SHADOW_SLOPE_CLAMP (the map's size and bias, one source for C and the shader)
#include "world/point_shadow.h"  // The point-light atlas's size, bias and face table (one source for C and the shader)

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
static float lit3d_cell_variety = 0.0f; // The pending triangles' matter-cell variety (Gfx3d_SetCellVariety)
static unsigned int lit3d_texture = 0; // GPU texture of the buffered triangles (the default white one when plain)
static unsigned int lit3d_generation = 0; // Counts the lit shader's loads: a retained mesh's vertex array belongs to one (its attribute locations)

// A depth-only render target: a fixed-size depth texture on its own framebuffer, made on first use (DepthMap_Make). The sun's
// map and the point lights' atlas are both one.
typedef struct DepthMap
{
    unsigned int fbo;
    unsigned int depth_texture;  // The sampled depth map
    unsigned int colour_texture; // Only when the driver wants a colour attachment to call the framebuffer complete
    int width, height;
} DepthMap;

// The sun shadow map (Gfx3d_BeginSunShadow).
static Shader sun_shader = {0};            // Depth-only shader (sun_depth.vs / .fs), shared with the point-light atlas
static int sun_u_transform = -1;           // Its uTransform location
static int sun_u_model = -1;               // Its uModel location (a retained mesh's placement)
static bool sun_shader_tried = false;      // Loading was attempted (not retried every frame; F5 retries)
static bool sun_shader_ready = false;
static bool sun_map_tried = false;         // Making the framebuffer was attempted (once per run)
static DepthMap sun_map = {0};
static bool sun_map_ready = false;         // A map has been rendered (persistent: cleared only by Gfx3d_BeginSunShadow)
static bool lit3d_sun_pass = false;        // Between Gfx3d_BeginSunShadow and Gfx3d_EndSunShadow
static bool lit3d_sun_shadow_on = false;   // The colour pass's current receiver (Gfx3d_SetSunShadow)
static Gfx3dSunShadow lit3d_sun_shadow;

// The point-light shadow atlas (Gfx3d_BeginPointShadows): six faces for each of POINT_SHADOW_MAX_LIGHTS lights in one depth map.
static DepthMap point_map = {0};
static bool point_map_tried = false;       // Making the framebuffer was attempted (once per run)
static bool point_map_ready = false;       // An atlas has been rendered this frame (cleared by Gfx3d_BeginPointShadows)
static bool point_warned = false;          // The unusable-shader warning was logged (once per load)
static bool lit3d_point_pass = false;      // Between Gfx3d_BeginPointShadows and Gfx3d_EndPointShadows
static bool lit3d_point_shadow_on = false; // The colour pass looks the atlas up (Gfx3d_UsePointShadows)
static EntityId point_ids[POINT_SHADOW_MAX_LIGHTS]; // The light mapped into each slot (INVALID_ENTITY_ID: none)
static int lit3d_depth_triangles = 0;      // Triangles drawn into the current atlas face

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
    LIT3D_U_LIGHT_DIRS,
    LIT3D_U_LIGHT_CONES,
    LIT3D_U_DEPTH_PULL,
    LIT3D_U_SUN_MODEL,
    LIT3D_U_SUN_ELEVATION,
    LIT3D_U_SUN_SHADOW,
    LIT3D_U_SHADOW_MAP,
    LIT3D_U_SHADOW_MATRIX,
    LIT3D_U_SHADOW_PARAMS,
    LIT3D_U_POINT_MAP,
    LIT3D_U_POINT_SLOTS,
    LIT3D_U_POINT_PARAMS,
    LIT3D_U_POINT_BIAS,
    LIT3D_U_POINT_ATLAS,
    LIT3D_U_POINT_AXES,
    LIT3D_U_CELL_VARIETY,
    LIT3D_U_MODEL,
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

#define LIT3D_ATTRIBUTE_COUNT 4
// The four attributes of a Lit3dVertex at the lit shader's locations (for the shared dynamic array and every retained mesh).
static void Lit3d_VertexAttributes(RenderBatchAttribute out[LIT3D_ATTRIBUTE_COUNT])
{
    // location, components, type, byte offset
    out[0] = (RenderBatchAttribute){lit3d_shader.locs[SHADER_LOC_VERTEX_POSITION], 3, RL_FLOAT, (int)offsetof(Lit3dVertex, x)};
    out[1] = (RenderBatchAttribute){lit3d_shader.locs[SHADER_LOC_VERTEX_TEXCOORD01], 2, RL_FLOAT, (int)offsetof(Lit3dVertex, u)};
    out[2] = (RenderBatchAttribute){lit3d_shader.locs[SHADER_LOC_VERTEX_COLOR], 4, RL_UNSIGNED_BYTE, (int)offsetof(Lit3dVertex, r)};
    out[3] = (RenderBatchAttribute){lit3d_shader.locs[SHADER_LOC_VERTEX_NORMAL], 3, RL_FLOAT, (int)offsetof(Lit3dVertex, normal_x)};
}
// Compile the shader files and build the vertex array for them. A version that compiles replaces the running one (and
// its vertex array, as the attribute locations come from the shader); one that does not is discarded. True on success.
static bool Lit3d_Load(void)
{
    lit3d_tried = true;
    Shader fresh;
    if (!RenderBatch_Compile(LIT3D_VS_PATH, LIT3D_FS_PATH, "uTransform", false, &fresh))
    {
        return false;
    }
    RenderBatch_Unload(lit3d_ready, lit3d_shader, lit3d_vao, lit3d_vbo);
    lit3d_shader = fresh;
    static const char *const names[LIT3D_U_COUNT] = {"uTransform", "uMode",       "uTowardSun", "uSunStrength",
                                                     "uSunAmbient", "uBands",     "uAmbient",   "uLightCount",
                                                     "uLights",    "uLightColours", "uLightDirs", "uLightCones", "uDepthPull",
                                                     "uSunModel",  "uSunElevation", "uSunShadow",
                                                     "uShadowMap", "uShadowMatrix", "uShadowParams",
                                                     "uPointShadowMap", "uPointShadowSlot", "uPointShadowParams",
                                                     "uPointShadowBias", "uPointShadowAtlas", "uPointShadowAxes",
                                                     "uCellVariety", "uModel"};
    for (int i = 0; i < LIT3D_U_COUNT; i++)
    {
        lit3d_uniforms[i] = GetShaderLocation(lit3d_shader, names[i]);
    }
    point_warned = false; // A fresh shader may be usable for the atlas where the last one was not

    // One interleaved buffer, its four attributes at the shader's locations.
    RenderBatchAttribute attributes[LIT3D_ATTRIBUTE_COUNT];
    Lit3d_VertexAttributes(attributes);
    RenderBatch_BuildVertexArray(&lit3d_vao, &lit3d_vbo, (int)sizeof(lit3d_vertices), (int)sizeof(Lit3dVertex),
                                 attributes, LIT3D_ATTRIBUTE_COUNT);
    lit3d_generation++; // Any retained mesh's vertex array is now stale
    lit3d_ready = true;
    return true;
}

// Compile the line shader and build its vertex array, as Lit3d_Load does for surfaces. True on success.
static bool Line3d_Load(void)
{
    line3d_tried = true;
    Shader fresh;
    if (!RenderBatch_Compile(LINE3D_VS_PATH, LINE3D_FS_PATH, "uPixel", false, &fresh))
    {
        return false;
    }
    RenderBatch_Unload(line3d_ready, line3d_shader, line3d_vao, line3d_vbo);
    line3d_shader = fresh;
    line3d_u_pixel = GetShaderLocation(line3d_shader, "uPixel");
    line3d_u_frame = GetShaderLocation(line3d_shader, "uFrame");

    const RenderBatchAttribute attributes[] = {
        {line3d_shader.locs[SHADER_LOC_VERTEX_POSITION], 3, RL_FLOAT, (int)offsetof(Line3dVertex, x)},
        {line3d_shader.locs[SHADER_LOC_VERTEX_NORMAL], 3, RL_FLOAT, (int)offsetof(Line3dVertex, other_x)},
        {line3d_shader.locs[SHADER_LOC_VERTEX_TEXCOORD01], 2, RL_FLOAT, (int)offsetof(Line3dVertex, side)},
        {line3d_shader.locs[SHADER_LOC_VERTEX_COLOR], 4, RL_UNSIGNED_BYTE, (int)offsetof(Line3dVertex, r)},
    };
    RenderBatch_BuildVertexArray(&line3d_vao, &line3d_vbo, (int)sizeof(line3d_vertices), (int)sizeof(Line3dVertex),
                                 attributes, (int)(sizeof attributes / sizeof attributes[0]));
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
    sun_u_model = GetShaderLocation(sun_shader, "uModel");
    sun_shader_ready = true;
    return true;
}

// Free a depth map's framebuffer and textures (safe when none exist).
static void DepthMap_Free(DepthMap *map)
{
    if (map->fbo)
    {
        rlUnloadFramebuffer(map->fbo);
    }
    if (map->depth_texture)
    {
        rlUnloadTexture(map->depth_texture);
    }
    if (map->colour_texture)
    {
        rlUnloadTexture(map->colour_texture);
    }
    *map = (DepthMap){0};
}

// Make a depth map's framebuffer, as raylib's own shadow-map example does: a depth texture attached alone (rlLoadTextureDepth
// gives a sampleable, nearest-filtered, edge-clamped texture on GL 3.3). A driver that will not call a framebuffer with no
// colour attachment complete gets a small unused colour texture as well (logged once). False (and a warning, once)
// leaves the run without that map; `label` names it in the messages.
static bool DepthMap_Make(DepthMap *map, int width, int height, const char *label)
{
    map->width = width;
    map->height = height;
    map->fbo = rlLoadFramebuffer();
    map->depth_texture = rlLoadTextureDepth(width, height, false);
    if (map->fbo && map->depth_texture)
    {
        rlFramebufferAttach(map->fbo, map->depth_texture, RL_ATTACHMENT_DEPTH, RL_ATTACHMENT_TEXTURE2D, 0);
        if (rlFramebufferComplete(map->fbo))
        {
            return true;
        }
        // Retry with a colour attachment the shader never writes meaningfully.
        map->colour_texture = rlLoadTexture(NULL, width, height, RL_PIXELFORMAT_UNCOMPRESSED_R8G8B8A8, 1);
        if (map->colour_texture)
        {
            rlFramebufferAttach(map->fbo, map->colour_texture, RL_ATTACHMENT_COLOR_CHANNEL0, RL_ATTACHMENT_TEXTURE2D, 0);
            if (rlFramebufferComplete(map->fbo))
            {
                LOG_WARN("%s map: a depth-only framebuffer is incomplete on this driver, using a colour attachment too\n",
                         label);
                return true;
            }
        }
    }
    LOG_WARN("%s unavailable (the %d x %d depth map could not be made, even with a colour attachment)\n", label, width,
             height);
    DepthMap_Free(map);
    return false;
}

// Free the sun's map (safe when none exists).
static void Sun_FreeMap(void)
{
    DepthMap_Free(&sun_map);
    sun_map_ready = false;
}

// Make the sun's map once (SUN_SHADOW_MAP_SIZE square). False (and a warning, once) leaves the run without sun shadows.
static bool Sun_MakeMap(void)
{
    sun_map_tried = true;
    return DepthMap_Make(&sun_map, SUN_SHADOW_MAP_SIZE, SUN_SHADOW_MAP_SIZE, "sun shadows");
}

// Free the point-light atlas (safe when none exists).
static void Point_FreeMap(void)
{
    DepthMap_Free(&point_map);
    point_map_ready = false;
}

// Make the point-light atlas once. False (and a warning, once) leaves the run without point-light shadow maps.
static bool Point_MakeMap(void)
{
    point_map_tried = true;
    return DepthMap_Make(&point_map, POINT_SHADOW_ATLAS_WIDTH, POINT_SHADOW_ATLAS_HEIGHT, "point-light shadows");
}

// Whether a depth-only caster pass (the sun's map or the point-light atlas) is open: lights, blends and lines are ignored.
static bool Lit3d_InDepthPass(void)
{
    return lit3d_sun_pass || lit3d_point_pass;
}

// ---- Retained meshes (Gfx3dMesh, gfx3d.h) ---------------------------------------------------------------------------------
// A run of a mesh's triangles drawn with one texture and one cell variety.
typedef struct Lit3dMeshSection
{
    TextureId texture;
    float cell_variety;
    int first; // First vertex
    int count; // Vertices
} Lit3dMeshSection;
// The CPU copy of a mesh exists only while it is being built; the GPU buffer holds the triangles after Gfx3dMesh_End.
struct Gfx3dMesh
{
    Lit3dVertex *vertices; // Being built (freed by Gfx3dMesh_End)
    int vertex_count;
    int vertex_capacity;
    Lit3dMeshSection *sections;
    int section_count;
    int section_capacity;
    unsigned int vbo;            // The uploaded vertices
    int vbo_bytes;               // Its size
    unsigned int vao;            // The vertex array over vbo, for the lit shader's attribute locations
    unsigned int vao_generation; // The lit shader load vao was made for
    int gpu_vertex_count;        // Vertices in the buffer (0 until a successful Gfx3dMesh_End)
};
Gfx3dMesh *Gfx3dMesh_Create(void)
{
    return (Gfx3dMesh *)TryAllocateBytes(sizeof(Gfx3dMesh)); // Zeroed: empty, nothing on the GPU
}
void Gfx3dMesh_Destroy(Gfx3dMesh *mesh)
{
    if (!mesh)
    {
        return;
    }
    if (mesh->vao)
    {
        rlUnloadVertexArray(mesh->vao);
    }
    if (mesh->vbo)
    {
        rlUnloadVertexBuffer(mesh->vbo);
    }
    Deallocate((void **)&mesh->vertices, sizeof(Lit3dVertex) * (size_t)mesh->vertex_capacity);
    Deallocate((void **)&mesh->sections, sizeof(Lit3dMeshSection) * (size_t)mesh->section_capacity);
    Deallocate((void **)&mesh, sizeof(Gfx3dMesh));
}
void Gfx3dMesh_Begin(Gfx3dMesh *mesh)
{
    if (mesh)
    {
        mesh->vertex_count = 0;
        mesh->section_count = 0;
        mesh->gpu_vertex_count = 0; // Not drawn until Gfx3dMesh_End
    }
}
// Room for `extra` more vertices (doubling). False when out of memory.
static bool Mesh_ReserveVertices(Gfx3dMesh *mesh, int extra)
{
    if (mesh->vertex_count + extra <= mesh->vertex_capacity)
    {
        return true;
    }
    int capacity = mesh->vertex_capacity > 0 ? mesh->vertex_capacity : 256;
    while (capacity < mesh->vertex_count + extra)
    {
        capacity *= 2;
    }
    Lit3dVertex *grown = (Lit3dVertex *)TryAllocateBytes(sizeof(Lit3dVertex) * (size_t)capacity);
    if (!grown)
    {
        return false;
    }
    if (mesh->vertices)
    {
        memcpy(grown, mesh->vertices, sizeof(Lit3dVertex) * (size_t)mesh->vertex_count);
    }
    Deallocate((void **)&mesh->vertices, sizeof(Lit3dVertex) * (size_t)mesh->vertex_capacity);
    mesh->vertices = grown;
    mesh->vertex_capacity = capacity;
    return true;
}
// Start a section at the current end of the vertices. False when out of memory.
static bool Mesh_StartSection(Gfx3dMesh *mesh, TextureId texture, float cell_variety)
{
    if (mesh->section_count == mesh->section_capacity)
    {
        const int capacity = mesh->section_capacity > 0 ? mesh->section_capacity * 2 : 4;
        Lit3dMeshSection *grown = (Lit3dMeshSection *)TryAllocateBytes(sizeof(Lit3dMeshSection) * (size_t)capacity);
        if (!grown)
        {
            return false;
        }
        if (mesh->sections)
        {
            memcpy(grown, mesh->sections, sizeof(Lit3dMeshSection) * (size_t)mesh->section_count);
        }
        Deallocate((void **)&mesh->sections, sizeof(Lit3dMeshSection) * (size_t)mesh->section_capacity);
        mesh->sections = grown;
        mesh->section_capacity = capacity;
    }
    mesh->sections[mesh->section_count++] =
        (Lit3dMeshSection){.texture = texture, .cell_variety = cell_variety, .first = mesh->vertex_count, .count = 0};
    return true;
}
void Gfx3dMesh_Section(Gfx3dMesh *mesh, TextureId texture, float cell_variety)
{
    if (mesh)
    {
        const float variety = (isfinite(cell_variety) && cell_variety > 0.0f) ? cell_variety : 0.0f;
        Mesh_StartSection(mesh, texture, variety);
    }
}
void Gfx3dMesh_AddTriangle(Gfx3dMesh *mesh, TextureId texture, const Gfx3dVertex *a, const Gfx3dVertex *b, const Gfx3dVertex *c)
{
    if (!mesh || !a || !b || !c || !Mesh_ReserveVertices(mesh, 3) ||
        ((mesh->section_count == 0 || mesh->sections[mesh->section_count - 1].texture != texture) &&
         !Mesh_StartSection(mesh, texture, 0.0f)))
    {
        return;
    }
    const Gfx3dVertex *corners[3] = {a, b, c};
    for (int i = 0; i < 3; i++)
    {
        const Gfx3dVertex *v = corners[i];
        mesh->vertices[mesh->vertex_count++] =
            (Lit3dVertex){v->position.x, v->position.y, v->position.z, (float)v->uv.x, (float)v->uv.y,
                          v->colour.r,   v->colour.g,   v->colour.b,   v->colour.a,
                          v->normal.x,   v->normal.y,   v->normal.z};
    }
    mesh->sections[mesh->section_count - 1].count += 3;
}
bool Gfx3dMesh_End(Gfx3dMesh *mesh)
{
    if (!mesh)
    {
        return false;
    }
    mesh->gpu_vertex_count = 0;
    const int bytes = mesh->vertex_count * (int)sizeof(Lit3dVertex);
    if (mesh->vertex_count == 0 || !Lit3d_Ready())
    {
        Deallocate((void **)&mesh->vertices, sizeof(Lit3dVertex) * (size_t)mesh->vertex_capacity);
        mesh->vertex_capacity = 0;
        mesh->vertex_count = 0;
        return false;
    }
    if (mesh->vbo != 0 && bytes <= mesh->vbo_bytes)
    {
        rlUpdateVertexBuffer(mesh->vbo, mesh->vertices, bytes, 0); // Fits: reuse the buffer (and so the vertex array)
    }
    else
    {
        if (mesh->vao)
        {
            rlUnloadVertexArray(mesh->vao);
            mesh->vao = 0;
        }
        if (mesh->vbo)
        {
            rlUnloadVertexBuffer(mesh->vbo);
        }
        mesh->vbo = rlLoadVertexBuffer(mesh->vertices, bytes, false);
        mesh->vbo_bytes = mesh->vbo ? bytes : 0;
    }
    mesh->gpu_vertex_count = mesh->vbo ? mesh->vertex_count : 0;
    // The CPU copy is not kept: the buffer is the mesh now. The sections stay (they say what to draw).
    Deallocate((void **)&mesh->vertices, sizeof(Lit3dVertex) * (size_t)mesh->vertex_capacity);
    mesh->vertex_capacity = 0;
    mesh->vertex_count = 0;
    return mesh->gpu_vertex_count > 0;
}
int Gfx3dMesh_TriangleCount(const Gfx3dMesh *mesh)
{
    return mesh ? mesh->gpu_vertex_count / 3 : 0;
}
// Make sure the mesh's vertex array exists for the current lit shader load (the attribute locations come from the shader,
// so a reload makes a new one over the same buffer). False when the mesh has nothing to draw.
static bool Mesh_EnsureVertexArray(Gfx3dMesh *mesh)
{
    if (!mesh || mesh->gpu_vertex_count == 0 || !lit3d_ready)
    {
        return false;
    }
    if (mesh->vao == 0 || mesh->vao_generation != lit3d_generation)
    {
        if (mesh->vao)
        {
            rlUnloadVertexArray(mesh->vao);
        }
        RenderBatchAttribute attributes[LIT3D_ATTRIBUTE_COUNT];
        Lit3d_VertexAttributes(attributes);
        mesh->vao = rlLoadVertexArray();
        rlEnableVertexArray(mesh->vao);
        rlEnableVertexBuffer(mesh->vbo);
        for (int i = 0; i < LIT3D_ATTRIBUTE_COUNT; i++)
        {
            if (attributes[i].location >= 0)
            {
                rlSetVertexAttribute((unsigned int)attributes[i].location, attributes[i].components, attributes[i].type,
                                     attributes[i].type == RL_UNSIGNED_BYTE, (int)sizeof(Lit3dVertex), attributes[i].offset);
                rlEnableVertexAttribute((unsigned int)attributes[i].location);
            }
        }
        rlDisableVertexArray();
        mesh->vao_generation = lit3d_generation;
    }
    return mesh->vao != 0;
}
// The GPU texture of a section (the default white one when plain or not loaded).
static unsigned int Mesh_SectionTexture(const Lit3dMeshSection *section)
{
    const Texture2D *texture = (section->texture != INVALID_TEXTURE_ID) ? TextureRegistry_Get(section->texture) : NULL;
    return texture ? texture->id : rlGetTextureIdDefault();
}
// Draw the buffered casters' triangles into the open depth map (the sun's or the point-light atlas): the depth shader with
// the (light's clip) transform as it is, both sides of every triangle, the triangle's texture bound for the alpha cut-off.
// Empties the buffer.
static void DepthPass_Flush(void)
{
    rlUpdateVertexBuffer(lit3d_vbo, lit3d_vertices, lit3d_count * (int)sizeof(Lit3dVertex), 0);
    rlEnableShader(sun_shader.id);
    rlSetUniformMatrix(sun_u_transform, ToRaylibMatrix(lit3d_transform));
    rlSetUniformMatrix(sun_u_model, ToRaylibMatrix(IDENTITY_MATRIX_4x4)); // A mesh draw may have left its own placement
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

// Draw a retained mesh into the open depth map: as DepthPass_Flush draws the buffered triangles, from the mesh's own vertex
// array, placed by `model`, one draw per section (each with its texture for the alpha cut-off).
static void DepthPass_DrawMesh(Gfx3dMesh *mesh, Matrix4x4 model)
{
    rlEnableShader(sun_shader.id);
    rlSetUniformMatrix(sun_u_transform, ToRaylibMatrix(lit3d_transform));
    rlSetUniformMatrix(sun_u_model, ToRaylibMatrix(model));
    int texture_unit = 0;
    rlSetUniform(sun_shader.locs[SHADER_LOC_MAP_DIFFUSE], &texture_unit, RL_SHADER_UNIFORM_INT, 1);
    rlActiveTextureSlot(0);
    rlDisableBackfaceCulling();
    rlEnableVertexArray(mesh->vao);
    for (int s = 0; s < mesh->section_count; s++)
    {
        const Lit3dMeshSection *section = &mesh->sections[s];
        if (section->count == 0)
        {
            continue;
        }
        rlEnableTexture(Mesh_SectionTexture(section));
        rlDrawVertexArray(section->first, section->count);
    }
    rlDisableVertexArray();
    rlEnableBackfaceCulling();
    rlDisableTexture();
    rlSetUniformMatrix(sun_u_model, ToRaylibMatrix(IDENTITY_MATRIX_4x4)); // Whatever draws next is not placed
    rlDisableShader();
    if (lit3d_point_pass)
    {
        lit3d_depth_triangles += mesh->gpu_vertex_count / 3; // The atlas face's triangle count (Gfx3d_EndPointShadowFace)
    }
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

// Draw with the lit shader under the current transform, lighting, blending and shadow receivers: a retained `mesh` placed by
// `model`, or (`mesh` NULL, `model` identity) the buffered triangles, already uploaded. The caller empties the buffer.
static void Lit3d_DrawLit(Gfx3dMesh *mesh, Matrix4x4 model)
{
    // Blending first: a blend change makes rlgl draw its own (empty) batch, which may switch shaders.
    Lit3d_ApplyBlend(lit3d_blend);
    rlEnableShader(lit3d_shader.id);
    rlSetUniformMatrix(lit3d_uniforms[LIT3D_U_TRANSFORM], ToRaylibMatrix(Lit3d_ClipTransform()));
    rlSetUniformMatrix(lit3d_uniforms[LIT3D_U_MODEL], ToRaylibMatrix(model)); // Identity for the buffered triangles
    int texture_unit = 0;
    rlSetUniform(lit3d_shader.locs[SHADER_LOC_MAP_DIFFUSE], &texture_unit, RL_SHADER_UNIFORM_INT, 1);

    // The lighting, packed as the shader's arrays (as the 2D view's lit solids do).
    const RenderBatchLightUniforms light_uniforms = {
        lit3d_uniforms[LIT3D_U_TOWARD_SUN], lit3d_uniforms[LIT3D_U_SUN_STRENGTH], lit3d_uniforms[LIT3D_U_SUN_AMBIENT],
        lit3d_uniforms[LIT3D_U_BANDS],      lit3d_uniforms[LIT3D_U_AMBIENT],      lit3d_uniforms[LIT3D_U_LIGHT_COUNT],
        lit3d_uniforms[LIT3D_U_LIGHTS],     lit3d_uniforms[LIT3D_U_LIGHT_COLOURS], lit3d_uniforms[LIT3D_U_LIGHT_DIRS],
        lit3d_uniforms[LIT3D_U_LIGHT_CONES]};
    int mode = 0; // Surfaces (the shader's wall mode)
    rlSetUniform(lit3d_uniforms[LIT3D_U_MODE], &mode, RL_SHADER_UNIFORM_INT, 1);
    RenderBatch_UploadSceneLight(&lit3d_light, &light_uniforms);
    const bool marking = lit3d_blend == GFX3D_BLEND_MARK_SHADOW || lit3d_blend == GFX3D_BLEND_CLEAR_SHADOW;
    float depth_pull = marking ? SHADOW_MARK_DEPTH_PULL : 0.0f;
    rlSetUniform(lit3d_uniforms[LIT3D_U_DEPTH_PULL], &depth_pull, RL_SHADER_UNIFORM_FLOAT, 1);
    rlSetUniform(lit3d_uniforms[LIT3D_U_CELL_VARIETY], &lit3d_cell_variety, RL_SHADER_UNIFORM_FLOAT, 1);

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
        rlEnableTexture(sun_map.depth_texture);
    }

    // The point lights' shadow atlas on unit 2. uPointShadowSlot[i] is 0 for a light without a map, else its atlas slot + 1.
    // It is keyed by the light's entity id (not its index), because a carrier's draw has its own light removed
    // (SceneLight_WithoutPointLight) and that shifts the indices. Every flush writes the whole array: a program keeps its
    // uniform values between draws, and the 2D view (which never sets these) leaves them 0.
    const int light_count = lit3d_light.point_count < SCENE_MAX_POINT_LIGHTS ? lit3d_light.point_count : SCENE_MAX_POINT_LIGHTS;
    int point_slots[SCENE_MAX_POINT_LIGHTS] = {0};
    bool point_lookup = false;
    for (int i = 0; i < light_count; i++)
    {
        const int slot = Gfx3d_PointShadowSlot(lit3d_light.points[i].entity_id);
        point_slots[i] = slot + 1; // -1 (none) becomes 0
        point_lookup = point_lookup || slot >= 0;
    }
    rlSetUniform(lit3d_uniforms[LIT3D_U_POINT_SLOTS], point_slots, RL_SHADER_UNIFORM_INT, SCENE_MAX_POINT_LIGHTS);
    if (point_lookup)
    {
        const int atlas_unit = 2;
        const float point_params[4] = {(float)POINT_SHADOW_FACE_SIZE, (float)POINT_SHADOW_GUARD_TEXELS, POINT_SHADOW_NEAR,
                                       POINT_SHADOW_NORMAL_TEXELS};
        const float point_bias[4] = {POINT_SHADOW_BIAS_TEXELS, POINT_SHADOW_SLOPE_FACTOR, POINT_SHADOW_SLOPE_CLAMP_TEXELS,
                                     0.0f};
        const float point_atlas[2] = {(float)POINT_SHADOW_ATLAS_WIDTH, (float)POINT_SHADOW_ATLAS_HEIGHT};
        rlSetUniform(lit3d_uniforms[LIT3D_U_POINT_MAP], &atlas_unit, RL_SHADER_UNIFORM_INT, 1);
        rlSetUniform(lit3d_uniforms[LIT3D_U_POINT_PARAMS], point_params, RL_SHADER_UNIFORM_VEC4, 1);
        rlSetUniform(lit3d_uniforms[LIT3D_U_POINT_BIAS], point_bias, RL_SHADER_UNIFORM_VEC4, 1);
        rlSetUniform(lit3d_uniforms[LIT3D_U_POINT_ATLAS], point_atlas, RL_SHADER_UNIFORM_VEC2, 1);
        rlSetUniform(lit3d_uniforms[LIT3D_U_POINT_AXES], PointShadow_FaceAxes(), RL_SHADER_UNIFORM_VEC3,
                     POINT_SHADOW_FACES * 3);
        rlActiveTextureSlot(2);
        rlEnableTexture(point_map.depth_texture);
    }

    // Both sides of every triangle are drawn (either winding is accepted).
    rlActiveTextureSlot(0);
    rlDisableBackfaceCulling();
    if (mesh)
    {
        // A retained mesh: one draw per section, each with its texture and cell variety (the uniform the buffered
        // triangles take from Gfx3d_SetCellVariety).
        rlEnableVertexArray(mesh->vao);
        for (int s = 0; s < mesh->section_count; s++)
        {
            const Lit3dMeshSection *section = &mesh->sections[s];
            if (section->count == 0)
            {
                continue;
            }
            rlEnableTexture(Mesh_SectionTexture(section));
            rlSetUniform(lit3d_uniforms[LIT3D_U_CELL_VARIETY], &section->cell_variety, RL_SHADER_UNIFORM_FLOAT, 1);
            rlDrawVertexArray(section->first, section->count);
        }
    }
    else
    {
        rlEnableTexture(lit3d_texture);
        rlEnableVertexArray(lit3d_vao);
        rlDrawVertexArray(0, lit3d_count);
    }
    rlDisableVertexArray();
    rlEnableBackfaceCulling();
    rlDisableTexture();
    if (sun_shadow_lookup)
    {
        rlActiveTextureSlot(1); // Unbind the map again and put the active slot back for the 2D drawing
        rlDisableTexture();
        rlActiveTextureSlot(0);
    }
    if (point_lookup)
    {
        rlActiveTextureSlot(2); // Likewise the atlas
        rlDisableTexture();
        rlActiveTextureSlot(0);
    }
    rlDisableShader();
    Lit3d_ApplyBlend(GFX3D_BLEND_NORMAL); // Lines and 2D drawing keep the usual blending
}
// Draw the buffered triangles with the current transform, lighting and blending, then empty the buffer.
static void Lit3d_Flush(void)
{
    if (lit3d_count == 0)
    {
        return;
    }
    if (Lit3d_InDepthPass())
    {
        DepthPass_Flush(); // The shadow maps take depth only: no lighting, blending or lines
        return;
    }
    rlUpdateVertexBuffer(lit3d_vbo, lit3d_vertices, lit3d_count * (int)sizeof(Lit3dVertex), 0);
    Lit3d_DrawLit(NULL, IDENTITY_MATRIX_4x4);
    lit3d_count = 0;
}

// Draw the buffered lines with the current transform, then empty the buffer. Lines without their shader are dropped.
static void Line3d_Flush(void)
{
    if (line3d_count == 0 || !line3d_ready || Lit3d_InDepthPass())
    {
        line3d_count = 0; // (Lines never cast: the shadow passes drop them)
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
void Gfx3d_DrawMesh(Gfx3dMesh *mesh, Matrix4x4 model)
{
    if (!lit3d_in_pass || !Mesh_EnsureVertexArray(mesh) || (Lit3d_InDepthPass() && !sun_shader_ready))
    {
        return;
    }
    Gfx3d_FlushAll(); // What was drawn before goes first (the pass's transform, lighting and blending are as they were)
    if (Lit3d_InDepthPass())
    {
        DepthPass_DrawMesh(mesh, model);
    }
    else
    {
        Lit3d_DrawLit(mesh, model);
    }
}

void Gfx3d_DrawLine(Vector3d start, Vector3d end, float width, ColourRgba colour)
{
    if (!lit3d_in_pass || Lit3d_InDepthPass() || width <= 0.0f || colour.a == 0)
    {
        return;
    }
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
    // The width it is drawn at: the 2D view's rule (math/line_raster.h), from the line's direction in window pixels, so
    // inside a low-res layer a line is a whole number of retro pixels across its dominant axis and is neither lost
    // between sample points nor thicker at some positions than others. The ends are projected here (the same transform
    // the shader applies, on the near-cut ends), so the 2D and 3D lines share the one implementation.
    const Vector3d pixel_start = Matrix4x4_TransformPoint(lit3d_transform, start, NULL);
    const Vector3d pixel_end = Matrix4x4_TransformPoint(lit3d_transform, end, NULL);
    width = LineRasterWidth(width, (Vector2d){pixel_end.x - pixel_start.x, pixel_end.y - pixel_start.y},
                            Gfx2d_GetLineSampling());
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
    lit3d_cell_variety = 0.0f;
    lit3d_sun_pass = false;
    lit3d_point_pass = false;
    lit3d_sun_shadow_on = false; // Each pass names its receivers afresh (the 2D view's bodies never have one)
    lit3d_point_shadow_on = false; // ... and the world draw turns the atlas lookup on per world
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
    if (!sun_shader_ready || (!sun_map_tried && !Sun_MakeMap()) || !sun_map.fbo)
    {
        return false;
    }
    // BeginTextureMode (not raw rlgl) saves and restores the viewport, projection and scissor state; it also draws what
    // 2D drawing has queued. Its target only needs the framebuffer id and size.
    RenderTexture2D target = {0};
    target.id = sun_map.fbo;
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
    lit3d_cell_variety = 0.0f;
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

bool Gfx3d_InShadowPass(void)
{
    return Lit3d_InDepthPass();
}

bool Gfx3d_BeginPointShadows(void)
{
    // As the sun's map: the vertex array belongs to the lit shader, the atlas and the shared depth shader are made on first
    // use, and a failure is final for the run (F5 retries the shaders).
    if (lit3d_in_pass || !Lit3d_Ready())
    {
        return false;
    }
    // A lit shader without the atlas uniforms (an older file kept by a failed F5) would render maps nobody reads.
    if (lit3d_uniforms[LIT3D_U_POINT_SLOTS] < 0 || lit3d_uniforms[LIT3D_U_POINT_MAP] < 0 ||
        lit3d_uniforms[LIT3D_U_POINT_AXES] < 0)
    {
        if (!point_warned)
        {
            LOG_WARN("point-light shadows unavailable (%s has no uPointShadow* uniforms)\n", LIT3D_FS_PATH);
            point_warned = true;
        }
        return false;
    }
    if (!sun_shader_tried && !Sun_LoadShader())
    {
        return false;
    }
    if (!sun_shader_ready || (!point_map_tried && !Point_MakeMap()) || !point_map.fbo)
    {
        return false;
    }
    // BeginTextureMode saves and restores the viewport, projection and scissor state (see Gfx3d_BeginSunShadow). It begins
    // after the sun's pass has ended its own, so the two never nest.
    RenderTexture2D target = {0};
    target.id = point_map.fbo;
    target.texture.width = POINT_SHADOW_ATLAS_WIDTH;
    target.texture.height = POINT_SHADOW_ATLAS_HEIGHT;
    BeginTextureMode(target);
    rlEnableDepthMask(); // glClear honours the depth mask, so it must be on before the clear
    rlClearColor(0, 0, 0, 0);
    rlClearScreenBuffers(); // Depth to 1.0 in every slot (nothing between a light and a point)
    rlEnableDepthTest();
    line3d_count = 0;
    lit3d_transform = IDENTITY_MATRIX_4x4;
    lit3d_texture = rlGetTextureIdDefault();
    lit3d_depth_write = true;
    lit3d_blend = GFX3D_BLEND_NORMAL;
    lit3d_cell_variety = 0.0f;
    lit3d_count = 0;
    lit3d_depth_triangles = 0;
    point_map_ready = false; // Becomes true only when the pass ends
    lit3d_point_shadow_on = false;
    lit3d_point_pass = true;
    lit3d_in_pass = true;
    return true;
}

bool Gfx3d_BeginPointShadowFace(int slot, int face, Matrix4x4 local_to_clip)
{
    if (!lit3d_point_pass)
    {
        return false;
    }
    if (slot < 0 || slot >= POINT_SHADOW_MAX_LIGHTS || face < 0 || face >= POINT_SHADOW_FACES)
    {
        static bool warned = false; // Caller bug: logged once, the face is skipped
        if (!warned)
        {
            LOG_WARN("point-light shadow face (slot %d, face %d) is out of range: skipped\n", slot, face);
            warned = true;
        }
        return false;
    }
    Lit3d_Flush(); // Anything pending belongs to the previous face
    // The face's square of the atlas. The scissor keeps one face from ever writing into its neighbour, even where the guard
    // band widens clipping.
    const Vector2d origin = PointShadow_FaceOrigin(slot, face);
    rlViewport((int)origin.x, (int)origin.y, POINT_SHADOW_FACE_SIZE, POINT_SHADOW_FACE_SIZE);
    rlEnableScissorTest();
    rlScissor((int)origin.x, (int)origin.y, POINT_SHADOW_FACE_SIZE, POINT_SHADOW_FACE_SIZE);
    lit3d_transform = local_to_clip;
    lit3d_depth_triangles = 0;
    return true;
}

int Gfx3d_EndPointShadowFace(void)
{
    if (!lit3d_point_pass)
    {
        return 0;
    }
    Lit3d_Flush();
    return lit3d_depth_triangles;
}

void Gfx3d_EndPointShadows(const EntityId *slot_ids, int slot_count)
{
    if (!lit3d_point_pass)
    {
        return;
    }
    Lit3d_Flush();
    rlDisableScissorTest();
    EndTextureMode(); // Restores the screen's viewport
    rlDisableDepthTest();
    // Publish the id table: NULL is empty, a count past the atlas is cut, and an invalid id leaves its slot empty.
    if (!slot_ids || slot_count < 0)
    {
        slot_count = 0;
    }
    if (slot_count > POINT_SHADOW_MAX_LIGHTS)
    {
        slot_count = POINT_SHADOW_MAX_LIGHTS;
    }
    for (int s = 0; s < POINT_SHADOW_MAX_LIGHTS; s++)
    {
        point_ids[s] = s < slot_count ? slot_ids[s] : INVALID_ENTITY_ID;
    }
    lit3d_point_pass = false;
    lit3d_in_pass = false;
    point_map_ready = true;
}

void Gfx3d_ClearPointShadows(void)
{
    for (int s = 0; s < POINT_SHADOW_MAX_LIGHTS; s++)
    {
        point_ids[s] = INVALID_ENTITY_ID;
    }
    point_map_ready = false;
}

void Gfx3d_UsePointShadows(bool enable)
{
    if (!lit3d_in_pass || Lit3d_InDepthPass())
    {
        return;
    }
    Lit3d_Flush(); // The pending triangles belong to the previous setting
    lit3d_point_shadow_on = enable;
}

int Gfx3d_PointShadowSlot(EntityId light_id)
{
    if (!lit3d_point_shadow_on || !point_map_ready || light_id == INVALID_ENTITY_ID)
    {
        return -1;
    }
    for (int s = 0; s < POINT_SHADOW_MAX_LIGHTS; s++)
    {
        if (point_ids[s] == light_id)
        {
            return s;
        }
    }
    return -1;
}

void Gfx3d_SetSunShadow(const Gfx3dSunShadow *shadow)
{
    if (!lit3d_in_pass || Lit3d_InDepthPass())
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
    if (lit3d_in_pass && !Lit3d_InDepthPass() && enabled != lit3d_depth_write)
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
    if (lit3d_in_pass && !Lit3d_InDepthPass() && blend != lit3d_blend)
    {
        Lit3d_Flush(); // The pending triangles keep the blending they were made with
        lit3d_blend = blend;
    }
}

void Gfx3d_SetCellVariety(float amount)
{
    const float value = (isfinite(amount) && amount > 0.0f) ? amount : 0.0f;
    if (lit3d_in_pass && !Lit3d_InDepthPass() && value != lit3d_cell_variety)
    {
        Lit3d_Flush(); // The pending triangles keep the variety they were made with
        lit3d_cell_variety = value;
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
    if (lit3d_in_pass && !Lit3d_InDepthPass() && light)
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
    if (lit3d_point_pass)
    {
        lit3d_depth_triangles++; // The atlas face's triangle count (Gfx3d_EndPointShadowFace)
    }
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
    lit3d_point_shadow_on = false; // A stray pass never inherits the atlas lookup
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
    Point_FreeMap();
    point_map_tried = false;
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
