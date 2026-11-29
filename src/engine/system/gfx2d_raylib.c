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
#include "rlgl.h" // rlBegin / rlTexCoord2f / rlVertex2f for the custom textured quad
#include <math.h> // fmaxf
#include "system/gfx2d.h"
#include "system/systems.h" // font (the default debug font)

// Convert engine types to raylib's. Kept local: nothing outside this file should need them.
static Color ToColor(ColourRgba colour)
{
    return (Color){colour.r, colour.g, colour.b, colour.a};
}

static Vector2 ToVector2(Vector2d v)
{
    return (Vector2){(float)v.x, (float)v.y};
}

// Thinnest line drawn (see Gfx_SetMinLineWidth); 0 means no floor.
static float min_line_width = 0.0f;

void Gfx_SetMinLineWidth(float width)
{
    min_line_width = width > 0.0f ? width : 0.0f;
}

void Gfx_DrawLine(Vector2d start, Vector2d end, float width, ColourRgba colour)
{
    DrawLineEx(ToVector2(start), ToVector2(end), fmaxf(width, min_line_width), ToColor(colour));
}

void Gfx_DrawJoinedLine(Vector2d start, Vector2d end, float width, ColourRgba colour)
{
    float drawn_width = fmaxf(width, min_line_width); // The same width the line itself is drawn at
    Color drawn_colour = ToColor(colour);
    DrawLineEx(ToVector2(start), ToVector2(end), drawn_width, drawn_colour);
    if (drawn_width >= GFX_ROUND_JOIN_MIN_WIDTH)
    {
        DrawCircleV(ToVector2(start), drawn_width * 0.5f, drawn_colour);
        DrawCircleV(ToVector2(end), drawn_width * 0.5f, drawn_colour);
    }
}

void Gfx_DrawTriangle(Vector2d a, Vector2d b, Vector2d c, ColourRgba colour)
{
    DrawTriangle(ToVector2(a), ToVector2(b), ToVector2(c), ToColor(colour));
}

void Gfx_DrawTriangleColours(Vector2d a, Vector2d b, Vector2d c, ColourRgba colour_a, ColourRgba colour_b,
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

void Gfx_DrawRect(Vector2d origin, Vector2d size, ColourRgba colour)
{
    DrawRectangleV(ToVector2(origin), ToVector2(size), ToColor(colour));
}

void Gfx_DrawRectOutline(Vector2d origin, Vector2d size, float thickness, ColourRgba colour)
{
    DrawRectangleLinesEx((Rectangle){(float)origin.x, (float)origin.y, (float)size.x, (float)size.y},
                         fmaxf(thickness, min_line_width), ToColor(colour));
}

void Gfx_DrawCircle(Vector2d centre, float radius, ColourRgba colour)
{
    DrawCircleV(ToVector2(centre), radius, ToColor(colour));
}

void Gfx_DrawCircleOutline(Vector2d centre, float radius, ColourRgba colour)
{
    DrawCircleLines((int)centre.x, (int)centre.y, radius, ToColor(colour));
}

void Gfx_DrawTexture(TextureId texture_id, Vector2d centre, Vector2d size, float rotation_degrees, ColourRgba tint)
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

void Gfx_DrawTexturedQuad(TextureId texture_id, Vector2d top_left, Vector2d bottom_left,
                          Vector2d bottom_right, Vector2d top_right,
                          float u0, float v0, float u1, float v1, ColourRgba tint)
{
    const Texture2D *texture = TextureRegistry_Get(texture_id);
    if (texture == NULL)
    {
        return; // Unset/unknown texture: silent, as in Gfx_DrawTexture.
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

void Gfx_DrawTexturedTriangle(TextureId texture_id, Vector2d a, Vector2d b, Vector2d c,
                              Vector2d uv_a, Vector2d uv_b, Vector2d uv_c, ColourRgba tint)
{
    const Texture2D *texture = TextureRegistry_Get(texture_id);
    if (texture == NULL)
    {
        return; // Unset/unknown texture: silent, as in Gfx_DrawTexture.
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

void Gfx_DrawText(const char *text, Vector2d position, float size, float spacing, ColourRgba colour)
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

void Gfx_BeginClip(Vector2d origin, Vector2d size)
{
    clip_x = (int)origin.x;
    clip_y = (int)origin.y;
    clip_width = (int)size.x;
    clip_height = (int)size.y;
    clip_active = true;
    ApplyClip();
}

void Gfx_EndClip(void)
{
    if (!clip_active)
    {
        return;
    }
    clip_active = false;
    EndScissorMode();
}

void Gfx_SuspendClip(void)
{
    if (clip_active)
    {
        EndScissorMode(); // Flushes what was drawn under the clip, then turns it off; the rectangle is kept.
    }
}

void Gfx_ResumeClip(void)
{
    if (clip_active)
    {
        ApplyClip();
    }
}
