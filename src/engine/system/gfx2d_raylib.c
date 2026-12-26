/**********************************************************************************************
*
*   GFX2D (raylib implementation)
*
*   Implements gfx2d.h with raylib. Each function is a thin translation from engine types
*   (Vector2d, ColourRgba, TextureId) to the library's own, so this is the only world-drawing file
*   that needs to change when the graphics library does.
*
**********************************************************************************************/
#include "raylib.h"
#include "rlgl.h" // rlBegin / rlTexCoord2f / rlVertex2f for the custom textured quad; the lit solids' vertex buffer
#include <math.h> // fmaxf
#include <stddef.h> // offsetof
#include "system/gfx2d.h"
#include "math/line_raster.h" // LineRasterWidth: the one rule for how wide a line is drawn in a low-res layer
#include "raymath.h" // MatrixMultiply (the lit solids' mvp); after the engine headers, whose EPSILON it then keeps
#include "system/systems.h" // font (the default debug font)
#include "common/log.h"     // LOG_WARN
#include "system/shaders.h" // SHADER_PATH (the source tree's files in a debug build)
#include "render_image_raylib.h" // RenderImage_ShaderLoaded / DiscardShader

// Convert engine types to raylib's. Kept local: nothing outside this file should need them.
static Color ToColor(ColourRgba colour)
{
    return (Color){colour.r, colour.g, colour.b, colour.a};
}

static Vector2 ToVector2(Vector2d v)
{
    return (Vector2){(float)v.x, (float)v.y};
}

// Window pixels between the sample points of the layer being drawn (see Gfx2d_SetLineSampling); 0 = not a low-res layer.
static Vector2d line_sample_px = {0.0f, 0.0f};

void Gfx2d_SetLineSampling(Vector2d sample_px)
{
    // Either spacing missing means "not a low-res layer" for both.
    line_sample_px = (sample_px.x > 0.0f && sample_px.y > 0.0f) ? sample_px : (Vector2d){0.0f, 0.0f};
}

Vector2d Gfx2d_GetLineSampling(void)
{
    return line_sample_px;
}
float Gfx2d_LineWidthFor(float requested, Vector2d start, Vector2d end)
{
    return LineRasterWidth(requested, (Vector2d){end.x - start.x, end.y - start.y}, line_sample_px);
}

void Gfx2d_DrawLine(Vector2d start, Vector2d end, float width, ColourRgba colour)
{
    DrawLineEx(ToVector2(start), ToVector2(end), Gfx2d_LineWidthFor(width, start, end), ToColor(colour));
}

#define JOIN_SEGMENTS 8 // Triangles in a round join (a plain joined line's and a lit line's)
void Gfx2d_DrawJoinedLine(Vector2d start, Vector2d end, float width, ColourRgba colour)
{
    float drawn_width = Gfx2d_LineWidthFor(width, start, end); // The same width the line itself is drawn at
    Color drawn_colour = ToColor(colour);
    DrawLineEx(ToVector2(start), ToVector2(end), drawn_width, drawn_colour);
    if (drawn_width >= GFX_ROUND_JOIN_MIN_WIDTH)
    {
        // The dots in JOIN_SEGMENTS triangles, as a lit line's joins are: a join is a few pixels across, so more
        // cannot be seen, and raylib's DrawCircleV takes 36, which on an outline of many short edges (a matter
        // piece's stepped hull) is most of the outline's cost.
        DrawCircleSector(ToVector2(start), drawn_width * 0.5f, 0.0f, 360.0f, JOIN_SEGMENTS, drawn_colour);
        DrawCircleSector(ToVector2(end), drawn_width * 0.5f, 0.0f, 360.0f, JOIN_SEGMENTS, drawn_colour);
    }
}

void Gfx2d_DrawTriangle(Vector2d a, Vector2d b, Vector2d c, ColourRgba colour)
{
    DrawTriangle(ToVector2(a), ToVector2(b), ToVector2(c), ToColor(colour));
}

void Gfx2d_DrawTriangleColours(Vector2d a, Vector2d b, Vector2d c, ColourRgba colour_a, ColourRgba colour_b,
                             ColourRgba colour_c)
{
    // Counter-clockwise on screen (y down) has a negative cross product; turn a clockwise triangle round so the
    // rasteriser's face culling keeps it.
    float cross = (float)(((b.x - a.x) * (c.y - a.y)) - ((b.y - a.y) * (c.x - a.x)));
    if (cross == 0.0f)
    {
        return; // No area
    }
    if (cross > 0.0f)
    {
        Vector2d point = b;
        b = c;
        c = point;
        ColourRgba colour = colour_b;
        colour_b = colour_c;
        colour_c = colour;
    }
    rlBegin(RL_TRIANGLES);
    rlColor4ub(colour_a.r, colour_a.g, colour_a.b, colour_a.a);
    rlVertex2f((float)a.x, (float)a.y);
    rlColor4ub(colour_b.r, colour_b.g, colour_b.b, colour_b.a);
    rlVertex2f((float)b.x, (float)b.y);
    rlColor4ub(colour_c.r, colour_c.g, colour_c.b, colour_c.a);
    rlVertex2f((float)c.x, (float)c.y);
    rlEnd();
}

void Gfx2d_DrawRect(Vector2d origin, Vector2d size, ColourRgba colour)
{
    DrawRectangleV(ToVector2(origin), ToVector2(size), ToColor(colour));
}

void Gfx2d_DrawRectOutline(Vector2d origin, Vector2d size, float thickness, ColourRgba colour)
{
    // Its four edges run along the axes, so each is the axis-aligned case of the line rule: the horizontal edges are a
    // whole number of retro pixels tall, the vertical ones a whole number wide (the two differ at a pixel aspect other
    // than 1, which raylib's single-thickness DrawRectangleLinesEx cannot draw). The strips lie inside the rectangle.
    const float across_y = Gfx2d_LineWidthFor(thickness, (Vector2d){0.0f, 0.0f}, (Vector2d){1.0f, 0.0f}); // Edge height
    const float across_x = Gfx2d_LineWidthFor(thickness, (Vector2d){0.0f, 0.0f}, (Vector2d){0.0f, 1.0f}); // Edge width
    const Color drawn = ToColor(colour);
    const float x = (float)origin.x;
    const float y = (float)origin.y;
    const float w = (float)size.x;
    const float h = (float)size.y;
    DrawRectangleV((Vector2){x, y}, (Vector2){w, across_y}, drawn);                                      // Top
    DrawRectangleV((Vector2){x, y + h - across_y}, (Vector2){w, across_y}, drawn);                        // Bottom
    DrawRectangleV((Vector2){x, y + across_y}, (Vector2){across_x, h - (2.0f * across_y)}, drawn);        // Left
    DrawRectangleV((Vector2){x + w - across_x, y + across_y}, (Vector2){across_x, h - (2.0f * across_y)}, drawn); // Right
}

void Gfx2d_DrawCircle(Vector2d centre, float radius, ColourRgba colour)
{
    DrawCircleV(ToVector2(centre), radius, ToColor(colour));
}

void Gfx2d_DrawCircleOutline(Vector2d centre, float radius, ColourRgba colour)
{
    // A ring of short chords, each drawn through Gfx2d_DrawLine so the outline obeys the same line rule as every other line
    // (a whole number of retro pixels across in a low-res layer). raylib's DrawCircleLines ignores that rule and snaps
    // the centre to whole pixels. About one chord per two pixels of circumference keeps a small ring round (at least 12).
    const int segments = (int)fmaxf(12.0f, ceilf(radius * 3.0f));
    const float step = (2.0f * PI) / (float)segments;
    Vector2d previous = {centre.x + radius, centre.y};
    for (int i = 1; i <= segments; i++)
    {
        const Vector2d next = {centre.x + (cosf(step * (float)i) * radius), centre.y + (sinf(step * (float)i) * radius)};
        Gfx2d_DrawLine(previous, next, 1.0f, colour);
        previous = next;
    }
}

void Gfx2d_DrawTexture(TextureId texture_id, Vector2d centre, Vector2d size, float rotation_degrees, ColourRgba tint)
{
    // Resolve the borrowed texture; skip silently if the handle is unset/unknown (a load failure was
    // already logged once at LoadOrGet time, so the draw stays quiet to avoid per-frame log spam).
    const Texture2D *texture = TextureRegistry_Get(texture_id);
    if (texture == NULL)
    {
        return;
    }

    // Whole texture as the source; destination centred on `centre` with the rotation origin at
    // half-size so the texture pivots about its centre.
    Rectangle source = {0.0f, 0.0f, (float)texture->width, (float)texture->height};
    Rectangle dest = {(float)centre.x, (float)centre.y, (float)size.x, (float)size.y};
    Vector2 origin = {(float)size.x * 0.5f, (float)size.y * 0.5f};
    DrawTexturePro(*texture, source, dest, origin, rotation_degrees, ToColor(tint));
}

void Gfx2d_DrawTexturedQuad(TextureId texture_id, Vector2d top_left, Vector2d bottom_left,
                          Vector2d bottom_right, Vector2d top_right,
                          float u0, float v0, float u1, float v1, ColourRgba tint)
{
    const Texture2D *texture = TextureRegistry_Get(texture_id);
    if (texture == NULL)
    {
        return; // Unset/unknown texture: silent, as in Gfx2d_DrawTexture.
    }

    // The same vertex order and state DrawTexturePro uses (top-left, bottom-left, bottom-right,
    // top-right), so the rasteriser's face culling treats this quad identically.
    rlSetTexture(texture->id);
    rlBegin(RL_QUADS);
    rlColor4ub(tint.r, tint.g, tint.b, tint.a);
    rlNormal3f(0.0f, 0.0f, 1.0f);
    rlTexCoord2f(u0, v0);
    rlVertex2f((float)top_left.x, (float)top_left.y);
    rlTexCoord2f(u0, v1);
    rlVertex2f((float)bottom_left.x, (float)bottom_left.y);
    rlTexCoord2f(u1, v1);
    rlVertex2f((float)bottom_right.x, (float)bottom_right.y);
    rlTexCoord2f(u1, v0);
    rlVertex2f((float)top_right.x, (float)top_right.y);
    rlEnd();
    rlSetTexture(0);
}

void Gfx2d_DrawTexturedTriangle(TextureId texture_id, Vector2d a, Vector2d b, Vector2d c,
                              Vector2d uv_a, Vector2d uv_b, Vector2d uv_c, ColourRgba tint)
{
    const Texture2D *texture = TextureRegistry_Get(texture_id);
    if (texture == NULL)
    {
        return; // Unset/unknown texture: silent, as in Gfx2d_DrawTexture.
    }

    // Submitted as a QUAD whose last corner repeats the third, the trick raylib's own textured triangles use. A
    // separate RL_TRIANGLES draw would not work: rlBegin starts a new draw call when the primitive mode changes, and
    // that call takes the default (white) texture, discarding the rlSetTexture above, so the triangle would be white.
    rlSetTexture(texture->id);
    rlBegin(RL_QUADS);
    rlColor4ub(tint.r, tint.g, tint.b, tint.a);
    rlNormal3f(0.0f, 0.0f, 1.0f);
    rlTexCoord2f((float)uv_a.x, (float)uv_a.y);
    rlVertex2f((float)a.x, (float)a.y);
    rlTexCoord2f((float)uv_b.x, (float)uv_b.y);
    rlVertex2f((float)b.x, (float)b.y);
    rlTexCoord2f((float)uv_c.x, (float)uv_c.y);
    rlVertex2f((float)c.x, (float)c.y);
    rlTexCoord2f((float)uv_c.x, (float)uv_c.y);
    rlVertex2f((float)c.x, (float)c.y);
    rlEnd();
    rlSetTexture(0);
}

void Gfx2d_DrawText(const char *text, Vector2d position, float size, float spacing, ColourRgba colour)
{
    DrawTextEx(font, text, ToVector2(position), size, spacing, ToColor(colour));
}

// The active clip rectangle, remembered so it can be suspended and resumed. The graphics library's
// scissor is a single global state, so this file is its only owner for the world layer.
static bool clip_active = false;
static int clip_x = 0;
static int clip_y = 0;
static int clip_width = 0;
static int clip_height = 0;

// Apply the remembered clip rectangle as the scissor.
static void ApplyClip(void)
{
    BeginScissorMode(clip_x, clip_y, clip_width, clip_height);
}

void Gfx2d_BeginClip(Vector2d origin, Vector2d size)
{
    clip_x = (int)origin.x;
    clip_y = (int)origin.y;
    clip_width = (int)size.x;
    clip_height = (int)size.y;
    clip_active = true;
    ApplyClip();
}

void Gfx2d_EndClip(void)
{
    if (!clip_active)
    {
        return;
    }
    clip_active = false;
    EndScissorMode();
}

void Gfx2d_SuspendClip(void)
{
    if (clip_active)
    {
        EndScissorMode(); // Flushes what was drawn under the clip, then turns it off; the rectangle is kept.
    }
}

void Gfx2d_ResumeClip(void)
{
    if (clip_active)
    {
        ApplyClip();
    }
}

// ---- Lit solids ------------------------------------------------------------------------------
// raylib's batched drawing has no spare vertex slot for a world position (its normal is normalised as it is set), so
// lit solids keep their own vertex buffer with an explicit layout and draw it with rlgl's low-level calls. Pending
// batched drawing is flushed first, so the solid still lands in draw order.

#define LIT_SOLID_VS_PATH SHADER_PATH("lit_solid.vs")
#define LIT_SOLID_FS_PATH SHADER_PATH("lit_solid.fs")
#define LIT_MAX_VERTICES 6144     // Buffered before a draw (a full buffer is drawn and refilled)
#define LIT_CAP_SEGMENTS JOIN_SEGMENTS // Triangles in a round join (as a plain joined line's)

// One vertex as the shader reads it (vertexPosition, vertexTexCoord, vertexColor, vertexWorld, vertexNormal).
typedef struct LitVertex
{
    float x, y, w;           // Window pixel and the point's projective w
    float u, v;              // Texture coordinate
    unsigned char r, g, b, a; // Surface colour
    float world_x, world_y, world_z;
    float normal_x, normal_y, normal_z; // Outward unit normal of the surface
} LitVertex;

static Shader lit_shader = {0};
static bool lit_tried = false;  // Loading was attempted (once; a failure is not retried every frame)
static bool lit_ready = false;
static unsigned int lit_vao = 0;
static unsigned int lit_vbo = 0;
static LitVertex lit_vertices[LIT_MAX_VERTICES];
static int lit_count = 0;
static unsigned int lit_texture = 0; // GPU texture of the buffered triangles
static int lit_mode = 0;             // 0 walls, 1 outline edges (the shader's uMode)
static SceneLight lit_light;         // The current solid's lighting

// Uniform locations, looked up once.
enum
{
    LIT_U_MODE,
    LIT_U_TOWARD_SUN,
    LIT_U_SUN_STRENGTH,
    LIT_U_SUN_AMBIENT,
    LIT_U_BANDS,
    LIT_U_AMBIENT,
    LIT_U_LIGHT_COUNT,
    LIT_U_LIGHTS,
    LIT_U_LIGHT_COLOURS,
    LIT_U_CELL_VARIETY,
    LIT_U_COUNT
};
static int lit_uniforms[LIT_U_COUNT];
static float lit_cell_variety = 0.0f; // The buffered triangles' matter-cell variety (Gfx2d_SetLitCellVariety)

// Compile the shader files and build the vertex array for them. A version that compiles replaces the running one (its
// vertex array too: the attribute locations come from the shader, so they can move when it changes); one that does not,
// or that lacks vertexWorld, is discarded and the running one is kept. True when it compiled.
static bool LitSolids_Load(void)
{
    lit_tried = true;
    Shader fresh = LoadShader(LIT_SOLID_VS_PATH, LIT_SOLID_FS_PATH);
    int world_location = RenderImage_ShaderLoaded(fresh) ? GetShaderLocationAttrib(fresh, "vertexWorld") : -1;
    if (world_location < 0)
    {
        RenderImage_DiscardShader(fresh);
        return false;
    }
    if (lit_ready)
    {
        rlUnloadVertexArray(lit_vao);
        rlUnloadVertexBuffer(lit_vbo);
        UnloadShader(lit_shader);
    }
    lit_shader = fresh;
    static const char *const names[LIT_U_COUNT] = {"uMode", "uTowardSun", "uSunStrength", "uSunAmbient",
                                                   "uBands", "uAmbient", "uLightCount", "uLights", "uLightColours",
                                                   "uCellVariety"};
    for (int i = 0; i < LIT_U_COUNT; i++)
    {
        lit_uniforms[i] = GetShaderLocation(lit_shader, names[i]);
    }

    // The vertex array: one interleaved buffer, its five attributes at the shader's locations.
    lit_vao = rlLoadVertexArray();
    rlEnableVertexArray(lit_vao);
    lit_vbo = rlLoadVertexBuffer(NULL, (int)sizeof(lit_vertices), true);
    const int stride = (int)sizeof(LitVertex);
    const int attributes[5][4] = {
        // location, components, type, byte offset
        {lit_shader.locs[SHADER_LOC_VERTEX_POSITION], 3, RL_FLOAT, (int)offsetof(LitVertex, x)},
        {lit_shader.locs[SHADER_LOC_VERTEX_TEXCOORD01], 2, RL_FLOAT, (int)offsetof(LitVertex, u)},
        {lit_shader.locs[SHADER_LOC_VERTEX_COLOR], 4, RL_UNSIGNED_BYTE, (int)offsetof(LitVertex, r)},
        {world_location, 3, RL_FLOAT, (int)offsetof(LitVertex, world_x)},
        {lit_shader.locs[SHADER_LOC_VERTEX_NORMAL], 3, RL_FLOAT, (int)offsetof(LitVertex, normal_x)},
    };
    for (int i = 0; i < 5; i++)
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
    lit_ready = true;
    return true;
}

// The shader and vertex array, made on first use. False (and a warning, once) when they are unavailable.
static bool LitSolids_Ready(void)
{
    if (!lit_tried && !LitSolids_Load())
    {
        LOG_WARN("Lit solids unavailable (%s): walls are flat-shaded\n", LIT_SOLID_FS_PATH);
    }
    return lit_ready;
}

bool Gfx2d_ReloadLitSolids(void)
{
    return LitSolids_Load();
}
// Draw the buffered triangles with the current solid's lighting, then empty the buffer.
static void LitSolids_Flush(void)
{
    if (lit_count == 0)
    {
        return;
    }
    rlUpdateVertexBuffer(lit_vbo, lit_vertices, lit_count * (int)sizeof(LitVertex), 0);
    rlEnableShader(lit_shader.id);

    // The current transform (it includes a retro layer's scale or the light map's offset), as raylib's own draws use.
    Matrix mvp = MatrixMultiply(rlGetMatrixModelview(), rlGetMatrixProjection());
    rlSetUniformMatrix(lit_shader.locs[SHADER_LOC_MATRIX_MVP], mvp);
    int texture_unit = 0;
    rlSetUniform(lit_shader.locs[SHADER_LOC_MAP_DIFFUSE], &texture_unit, RL_SHADER_UNIFORM_INT, 1);

    // The lighting (light positions and colours are packed as the shader's arrays).
    float lights[SCENE_MAX_POINT_LIGHTS][4] = {0};
    float colours[SCENE_MAX_POINT_LIGHTS][4] = {0}; // rgb = colour x intensity, w = the light's falloff
    int light_count = lit_light.point_count < SCENE_MAX_POINT_LIGHTS ? lit_light.point_count : SCENE_MAX_POINT_LIGHTS;
    for (int i = 0; i < light_count; i++)
    {
        const ScenePointLight *point = &lit_light.points[i];
        lights[i][0] = point->position.x;
        lights[i][1] = point->position.y;
        lights[i][2] = point->radius;
        lights[i][3] = point->height;
        colours[i][0] = point->red;
        colours[i][1] = point->green;
        colours[i][2] = point->blue;
        colours[i][3] = point->falloff;
    }
    float toward_sun[2] = {lit_light.toward_sun.x, lit_light.toward_sun.y};
    float ambient[3] = {lit_light.ambient_red, lit_light.ambient_green, lit_light.ambient_blue};
    rlSetUniform(lit_uniforms[LIT_U_MODE], &lit_mode, RL_SHADER_UNIFORM_INT, 1);
    rlSetUniform(lit_uniforms[LIT_U_TOWARD_SUN], toward_sun, RL_SHADER_UNIFORM_VEC2, 1);
    rlSetUniform(lit_uniforms[LIT_U_SUN_STRENGTH], &lit_light.strength, RL_SHADER_UNIFORM_FLOAT, 1);
    rlSetUniform(lit_uniforms[LIT_U_SUN_AMBIENT], &lit_light.ambient, RL_SHADER_UNIFORM_FLOAT, 1);
    rlSetUniform(lit_uniforms[LIT_U_BANDS], &lit_light.shade_bands, RL_SHADER_UNIFORM_INT, 1);
    rlSetUniform(lit_uniforms[LIT_U_AMBIENT], ambient, RL_SHADER_UNIFORM_VEC3, 1);
    rlSetUniform(lit_uniforms[LIT_U_LIGHT_COUNT], &light_count, RL_SHADER_UNIFORM_INT, 1);
    rlSetUniform(lit_uniforms[LIT_U_LIGHTS], lights, RL_SHADER_UNIFORM_VEC4, SCENE_MAX_POINT_LIGHTS);
    rlSetUniform(lit_uniforms[LIT_U_LIGHT_COLOURS], colours, RL_SHADER_UNIFORM_VEC4, SCENE_MAX_POINT_LIGHTS);
    rlSetUniform(lit_uniforms[LIT_U_CELL_VARIETY], &lit_cell_variety, RL_SHADER_UNIFORM_FLOAT, 1);

    // Triangles of either winding are submitted, so face culling is off for the draw.
    rlActiveTextureSlot(0);
    rlEnableTexture(lit_texture);
    rlDisableBackfaceCulling();
    rlEnableVertexArray(lit_vao);
    rlDrawVertexArray(0, lit_count);
    rlDisableVertexArray();
    rlEnableBackfaceCulling();
    rlDisableTexture();
    rlDisableShader();
    lit_count = 0;
}

// Append one vertex (the caller has made room).
static void LitSolids_Append(const GfxLitVertex *vertex)
{
    lit_vertices[lit_count++] = (LitVertex){(float)vertex->pixel.x, (float)vertex->pixel.y, vertex->w,
                                            (float)vertex->uv.x, (float)vertex->uv.y,
                                            vertex->colour.r, vertex->colour.g, vertex->colour.b, vertex->colour.a,
                                            vertex->world.x, vertex->world.y, vertex->world.z,
                                            vertex->normal.x, vertex->normal.y, vertex->normal.z};
}

// Make room for `count` more vertices drawn with `texture`: a texture change or a full buffer draws what is pending.
static void LitSolids_Reserve(unsigned int texture, int count)
{
    if ((lit_count > 0 && texture != lit_texture) || lit_count + count > LIT_MAX_VERTICES)
    {
        LitSolids_Flush();
    }
    lit_texture = texture;
}

bool Gfx2d_BeginLitSolid(const SceneLight *light)
{
    if (!light || !LitSolids_Ready())
    {
        return false;
    }
    rlDrawRenderBatchActive(); // What was drawn before the solid goes first
    lit_light = *light;
    lit_mode = 0;
    lit_count = 0;
    lit_cell_variety = 0.0f;
    return true;
}

void Gfx2d_SetLitCellVariety(float amount)
{
    const float value = (isfinite(amount) && amount > 0.0f) ? amount : 0.0f;
    if (value != lit_cell_variety)
    {
        LitSolids_Flush(); // The buffered triangles keep the variety they were made with
        lit_cell_variety = value;
    }
}

void Gfx2d_DrawLitTriangle(TextureId texture_id, const GfxLitVertex *a, const GfxLitVertex *b, const GfxLitVertex *c)
{
    const Texture2D *texture = (texture_id != INVALID_TEXTURE_ID) ? TextureRegistry_Get(texture_id) : NULL;
    LitSolids_Reserve(texture ? texture->id : rlGetTextureIdDefault(), 3);
    LitSolids_Append(a);
    LitSolids_Append(b);
    LitSolids_Append(c);
}

void Gfx2d_BeginLitOutline(void)
{
    LitSolids_Flush(); // The walls go with the wall mode, the edges after them with the outline mode
    lit_mode = 1;
}

void Gfx2d_DrawLitLine(const GfxLitVertex *start, const GfxLitVertex *end, float width)
{
    float half = 0.5f * Gfx2d_LineWidthFor(width, start->pixel, end->pixel);
    float dx = (float)(end->pixel.x - start->pixel.x);
    float dy = (float)(end->pixel.y - start->pixel.y);
    float length = sqrtf((dx * dx) + (dy * dy));
    if (length <= 0.0f || half <= 0.0f)
    {
        return;
    }
    // The line is a quad across it; each corner takes the attributes of the endpoint it sits at.
    Vector2d across = {-dy / length * half, dx / length * half};
    GfxLitVertex corners[4] = {*start, *start, *end, *end};
    corners[0].pixel = (Vector2d){start->pixel.x + across.x, start->pixel.y + across.y};
    corners[1].pixel = (Vector2d){start->pixel.x - across.x, start->pixel.y - across.y};
    corners[2].pixel = (Vector2d){end->pixel.x - across.x, end->pixel.y - across.y};
    corners[3].pixel = (Vector2d){end->pixel.x + across.x, end->pixel.y + across.y};
    int cap_vertices = (2.0f * half >= GFX_ROUND_JOIN_MIN_WIDTH) ? 2 * 3 * LIT_CAP_SEGMENTS : 0;
    LitSolids_Reserve(rlGetTextureIdDefault(), 6 + cap_vertices);
    LitSolids_Append(&corners[0]);
    LitSolids_Append(&corners[1]);
    LitSolids_Append(&corners[2]);
    LitSolids_Append(&corners[0]);
    LitSolids_Append(&corners[2]);
    LitSolids_Append(&corners[3]);

    // Round joins: a fan round each endpoint, every vertex with that endpoint's attributes.
    if (cap_vertices == 0)
    {
        return;
    }
    const GfxLitVertex *ends[2] = {start, end};
    for (int e = 0; e < 2; e++)
    {
        GfxLitVertex rim_a = *ends[e];
        GfxLitVertex rim_b = *ends[e];
        for (int s = 0; s < LIT_CAP_SEGMENTS; s++)
        {
            float angle_a = (2.0f * PI) * (float)s / (float)LIT_CAP_SEGMENTS;
            float angle_b = (2.0f * PI) * (float)(s + 1) / (float)LIT_CAP_SEGMENTS;
            rim_a.pixel = (Vector2d){ends[e]->pixel.x + (half * cosf(angle_a)), ends[e]->pixel.y + (half * sinf(angle_a))};
            rim_b.pixel = (Vector2d){ends[e]->pixel.x + (half * cosf(angle_b)), ends[e]->pixel.y + (half * sinf(angle_b))};
            LitSolids_Append(ends[e]);
            LitSolids_Append(&rim_a);
            LitSolids_Append(&rim_b);
        }
    }
}

void Gfx2d_EndLitSolid(void)
{
    LitSolids_Flush();
    lit_mode = 0;
}

void Gfx2d_ShutdownLitSolids(void)
{
    if (lit_ready)
    {
        rlUnloadVertexArray(lit_vao);
        rlUnloadVertexBuffer(lit_vbo);
        UnloadShader(lit_shader);
    }
    lit_shader = (Shader){0};
    lit_vao = 0;
    lit_vbo = 0;
    lit_ready = false;
    lit_tried = false;
}
