/**********************************************************************************************
*
UI ICONS MODULE (implementation)
*
One home and one visual language for the toolbar's procedural glyphs. The Nudge tool
glyph plus nine toggle glyphs, each attached to a button's UIElement.on_draw hook by id in
InitToolbar. Every glyph is centred in e->screen_box, sized off the box HEIGHT (the toolbar tiles
are wide and short, so height is the limiting axis), monochrome, and composed from the same raylib
primitives the Nudge glyph has always used. Every glyph is a bound toggle like any other: the
shared binding refresh gives the button the ACTIVE role (ON, amber) or the INACTIVE role (OFF, teal)
and sets the button's font colour to that role's text (ink or cream), so a glyph just draws in that
(UIIcon_Ink) and never decides its own colour from state.
*
**********************************************************************************************/
#include "system/ui/ui_icons.h"

#include <math.h> // fmaxf / cosf / sinf

#include "raylib.h"                 // DrawLineEx / DrawRectangleLinesEx / DrawCircleV, Vector2 / Color
#include "system/draw_primitives.h" // ToRaylibColor (ColourRgba -> raylib Color)
#include "system/ui_system.h"       // UIState_GetActiveTileType (cell-paint swatch)
#include "system/world_system.h" // WorldGridMode, world_grid_mode (the grid display setting)
#include "world/world.h"            // TilePalette_TypeCount / TilePalette_ColourForType (active-type tint)
#include "common/common.h"          // PI (float)
#include "ui/ui.h"                  // UIElement / UIBox
#include "editor/transform_gizmo.h"  // TransformGizmo_GetMode (the transform glyph)

// ============================================================================
// Shared glyph helpers (file-local)
// ============================================================================

// A centred, square glyph box fitted inside a (wider) element box, plus a derived stroke width.
// The glyph is sized off the element HEIGHT so it stays proportional on the wide-short toolbar
// tiles, exactly like the Nudge glyph. cx/cy are the glyph centre, half is half the glyph extent.
typedef struct UIIconFit
{
    float cx;     // Centre x (pixels).
    float cy;     // Centre y (pixels).
    float half;   // Half the glyph's square extent (pixels).
    float stroke; // Line stroke width shared by the glyph's primitives.
} UIIconFit;

// Compute the centred glyph fit for an element, sizing off box HEIGHT (glyph_size = box_h * 0.8f)
// and the Nudge stroke rule (stroke = max(1.5, glyph_size * 0.12)). Returns false (leaving *out
// untouched) when the element is null or the glyph would be sub-pixel, so each glyph can early-out
// just like the Nudge glyph does.
static bool UIIcon_Fit(const UIElement *e, UIIconFit *out)
{
    if (!e || !out)
    {
        return false;
    }

    float box_x = e->screen_box.coords.x;
    float box_y = e->screen_box.coords.y;
    float box_w = e->screen_box.dimensions.x;
    float box_h = e->screen_box.dimensions.y;

    float glyph_size = box_h * 0.8f; // Composition height; width is the full (wider) box.
    if (glyph_size < 1.0f)
    {
        return false; // Too small to render legibly.
    }

    out->cx = box_x + box_w * 0.5f;        // Centre horizontally in the wide tile.
    out->cy = box_y + box_h * 0.5f;        // Centre vertically.
    out->half = glyph_size * 0.5f;         // Half the square glyph extent.
    out->stroke = fmaxf(1.5f, glyph_size * 0.12f);
    return true;
}

// Resolve the ink a glyph draws in: the button's own font colour. The per-frame binding refresh
// (UIElement_RefreshBinding) sets it from the owning host's palette, so it is the role text
// on both the ON (ACTIVE) tile and the OFF (INACTIVE) tile, and the glyph never reads state itself.
static Color UIIcon_Ink(const UIElement *e)
{
    return ToRaylibColor(e->data.button.font.colour);
}

// Draw the "has options" mark: a small solid triangle in the bottom right corner of the button, in the glyph's ink. A tool
// whose right-click opens an options card (tool_options.h) calls this at the end of its glyph, so the mark says the same
// thing on every such button.
static void UIIcon_DrawOptionsMark(const UIElement *e)
{
    const float side = fmaxf(3.0f, e->screen_box.dimensions.y * 0.22f);
    const float right = e->screen_box.coords.x + e->screen_box.dimensions.x - 1.0f;
    const float bottom = e->screen_box.coords.y + e->screen_box.dimensions.y - 1.0f;
    // Counter-clockwise on screen (raylib culls the other winding): the corner, then up the right edge, then along the bottom.
    DrawTriangle((Vector2){right, bottom}, (Vector2){right, bottom - side}, (Vector2){right - side, bottom}, UIIcon_Ink(e));
}
// ============================================================================
// Nudge tool glyph
// ============================================================================

// Draw the Nudge pictogram inside the element's box: an arrow pushing a small box with a couple
// of motion dots trailing behind it. Monochrome, composed from raylib primitives and centred in
// e->screen_box with padding. Attached via UIElement.on_draw so the renderer calls it on top of
// the (flat) button box; no label is drawn because the button's text is empty. The ink follows
// the button's font colour (role text on both the ON and OFF tiles; see UIIcon_Ink).
void UIIcon_DrawNudge(UIElement *e)
{
    if (!e)
    {
        return;
    }

    // Pixel geometry of the host element.
    float box_x = e->screen_box.coords.x;
    float box_y = e->screen_box.coords.y;
    float box_w = e->screen_box.dimensions.x;
    float box_h = e->screen_box.dimensions.y;

    // Size the glyph off the box HEIGHT (the limiting axis for the wide-short tile).
    float glyph_size = box_h * 0.8f;
    if (glyph_size < 1.0f)
    {
        return; // Too small to render legibly.
    }
    // The composition spans ~1.6x its height horizontally (arrow + box + trailing dots). Centre
    // that extent in the box.
    float glyph_w = glyph_size * 1.6f;
    float glyph_x = box_x + (box_w - glyph_w) * 0.5f;    // Left edge of the glyph extent.
    float glyph_y = box_y + (box_h - glyph_size) * 0.5f; // Top edge of the glyph box.

    // Ink follows the button's bound toggle state through its font colour (see UIIcon_Ink).
    Color ink = UIIcon_Ink(e);
    float stroke = fmaxf(1.5f, glyph_size * 0.12f);

    // Vertical centre line of the whole composition.
    float cy = glyph_y + glyph_size * 0.5f;

    // Horizontal layout as fractions of the full composition WIDTH (glyph_w), left -> right:
    //   arrow shaft : 0.00 .. 0.32
    //   arrowhead tip: 0.38
    //   box         : 0.42 .. 0.70 (its left side meets the arrow tip)
    //   dots        : 0.82 and 0.96 (motion trail to the right of the box)
    float arrow_start_x = glyph_x + glyph_w * 0.00f;
    float arrow_tip_x   = glyph_x + glyph_w * 0.32f;
    float box_left      = glyph_x + glyph_w * 0.38f;
    float box_right     = glyph_x + glyph_w * 0.62f;

    // --- Arrow shaft: a short horizontal line ending at the box's left edge. ---
    DrawLineEx((Vector2){arrow_start_x, cy}, (Vector2){arrow_tip_x, cy}, stroke, ink);

    // --- Arrowhead: two short diagonal strokes meeting at the tip (upper and lower). The head
    //     reach scales with the composition HEIGHT so it stays proportional to the box. ---
    float head_len = glyph_size * 0.18f; // Diagonal reach back from the tip.
    DrawLineEx((Vector2){arrow_tip_x, cy},
               (Vector2){arrow_tip_x - head_len, cy - head_len}, stroke, ink);
    DrawLineEx((Vector2){arrow_tip_x, cy},
               (Vector2){arrow_tip_x - head_len, cy + head_len}, stroke, ink);

    // --- Box: a square outline whose left side sits just past the arrow tip. Its height is a
    //     fraction of the composition HEIGHT so it reads as a chunky box. ---
    float box_half = glyph_size * 0.24f; // Half the box height (square box).
    Rectangle box_rect = { box_left, cy - box_half, box_right - box_left, box_half * 2.0f };
    DrawRectangleLinesEx(box_rect, stroke, ink);

    // --- Motion dots: two small filled dots trailing to the right of the box. ---
    float dot_radius = fmaxf(1.0f, glyph_size * 0.09f);
    float dot1_x = glyph_x + glyph_w * 0.7f;
    float dot2_x = glyph_x + glyph_w * 0.85f;
    DrawCircleV((Vector2){dot1_x, cy}, dot_radius, ink);
    DrawCircleV((Vector2){dot2_x, cy}, dot_radius, ink);
    UIIcon_DrawOptionsMark(e); // Right-click opens its options
}

// ============================================================================
// Blast tool glyph
// ============================================================================
// Draw the Blast pictogram: eight short rays bursting out of a centre, with a small square chip at
// the end of every other ray (matter cells flying off). Monochrome in the button's ink, centred in
// the box like the other glyphs (UIIcon_Fit).
void UIIcon_DrawBlast(UIElement *e)
{
    UIIconFit fit;
    if (!UIIcon_Fit(e, &fit))
    {
        return;
    }
    const Color ink = UIIcon_Ink(e);
    const float inner = fit.half * 0.25f; // Rays start this far from the centre (a hollow core)
    const float outer = fit.half * 0.75f; // ...and end here
    const float chip = fmaxf(1.0f, fit.half * 0.2f); // Side of a flying chip
    for (int i = 0; i < 8; i++)
    {
        // Rays every 45 degrees; the odd ones are shorter and end in a chip.
        const float angle = (float)i * (PI / 4.0f);
        const float c = cosf(angle);
        const float s = sinf(angle);
        const float reach = (i % 2) ? outer * 0.7f : outer;
        DrawLineEx((Vector2){fit.cx + (c * inner), fit.cy + (s * inner)},
                   (Vector2){fit.cx + (c * reach), fit.cy + (s * reach)}, fit.stroke * 0.8f, ink);
        if (i % 2)
        {
            const float chip_at = fit.half * 0.92f;
            DrawRectangleV((Vector2){fit.cx + (c * chip_at) - (chip * 0.5f), fit.cy + (s * chip_at) - (chip * 0.5f)},
                           (Vector2){chip, chip}, ink);
        }
    }
    UIIcon_DrawOptionsMark(e); // Right-click opens its options
}
// Draw the Matter Paint pictogram: a row of three cells along the bottom (outlined, the two under the brush filled),
// and a brush coming down from the top right onto them: a handle line ending in a wider, square bristle tip.
// Monochrome in the button's ink, centred like the other glyphs (UIIcon_Fit).
void UIIcon_DrawMatterPaint(UIElement *e)
{
    UIIconFit fit;
    if (!UIIcon_Fit(e, &fit))
    {
        return;
    }
    const Color ink = UIIcon_Ink(e);
    // The cells: three squares side by side, the row centred under the glyph's middle.
    const float cell = fit.half * 0.5f;
    const float row_left = fit.cx - (cell * 1.5f);
    const float row_top = fit.cy + (fit.half * 0.3f);
    for (int i = 0; i < 3; i++)
    {
        const Rectangle box = {row_left + ((float)i * cell), row_top, cell, cell};
        if (i < 2)
        {
            DrawRectangleRec(box, ink); // Painted
        }
        else
        {
            DrawRectangleLinesEx(box, fmaxf(1.0f, fit.stroke * 0.5f), ink); // Not yet
        }
    }
    // The brush: a handle from the top right down to the tip, which sits just above the painted cells.
    const Vector2 tip = {row_left + cell, row_top - (cell * 0.35f)};
    const Vector2 handle_end = {fit.cx + (fit.half * 0.85f), fit.cy - (fit.half * 0.85f)};
    DrawLineEx(handle_end, tip, fit.stroke * 0.8f, ink);
    const float bristle = cell * 0.7f;
    DrawRectanglePro((Rectangle){tip.x, tip.y, bristle, bristle * 0.6f}, (Vector2){bristle * 0.5f, bristle * 0.3f},
                     -45.0f, ink);
    UIIcon_DrawOptionsMark(e); // Right-click opens its options
}
// ============================================================================
// Cell paint tool glyph
// ============================================================================

// Draw the Cell Paint pictogram: a small 2x2 grid of cells with one cell filled, reading as
// "paint a cell". Monochrome, centred in e->screen_box, composed from raylib primitives with no
// heap allocation. This one glyph now carries BOTH cues for the consolidated cell-paint button:
// the FRAME/divider ink is the button's font colour (see UIIcon_Ink), and the inner swatch is
// filled with the ACTIVE TILE TYPE's palette colour (shared with the tile-type cycle),
// so the colour the wheel selects is always visible. Attached via UIElement.on_draw.
void UIIcon_DrawCellPaint(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }

    // Outline/divider ink follows the bound toggle state through the button's font colour.
    Color ink = UIIcon_Ink(e);

    // Inner swatch = current paint tile colour (shared with the tile-type cycle).
    // tile_type 0 has no palette colour of its own, so fall back to the button ink.
    ColourRgba swatch = TilePalette_ColourForType(UIState_GetActiveTileType(), e->data.button.font.colour);
    Color swatch_ink = ToRaylibColor(swatch);

    // 2x2 grid geometry centred on the fit.
    float left = f.cx - f.half;
    float top = f.cy - f.half;
    float span = f.half * 2.0f;
    float half_span = span * 0.5f;

    // Outer frame in the button ink.
    Rectangle frame = { left, top, span, span };
    DrawRectangleLinesEx(frame, f.stroke, ink);

    // Interior divider lines (one vertical, one horizontal) splitting the frame into 2x2 cells.
    DrawLineEx((Vector2){ f.cx, top }, (Vector2){ f.cx, top + span }, f.stroke, ink);
    DrawLineEx((Vector2){ left, f.cy }, (Vector2){ left + span, f.cy }, f.stroke, ink);

    // One filled cell (top-left quadrant) in the ACTIVE TILE COLOUR, reading as "the swatch you are
    // about to paint". Inset slightly so the fill sits inside the stroked borders.
    float inset = f.stroke;
    Rectangle filled = { left + inset, top + inset, half_span - inset * 1.5f, half_span - inset * 1.5f };
    DrawRectangleRec(filled, swatch_ink);
}

// ============================================================================
// Spawn tool glyph
// ============================================================================

// Draw the Spawn TOOL pictogram: a small square shape outline with a crosshair centred over it,
// reading as "place a thing here". Monochrome, centred in e->screen_box, composed from raylib
// primitives with no heap allocation. Like the other tool glyphs the ink is the button's font
// colour (see UIIcon_Ink). Attached via UIElement.on_draw.
void UIIcon_DrawToolSpawn(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }

    // Ink follows the button's bound toggle state through its font colour (see UIIcon_Ink).
    Color ink = UIIcon_Ink(e);

    // A small square shape outline sitting inside the glyph box (the "thing" being placed).
    float shape_half = f.half * 0.6f;
    Rectangle shape = { f.cx - shape_half, f.cy - shape_half, shape_half * 2.0f, shape_half * 2.0f };
    DrawRectangleLinesEx(shape, f.stroke, ink);

    // Crosshair centred on the shape: a horizontal and a vertical stroke spanning the full glyph
    // extent, so the placement point reads clearly.
    DrawLineEx((Vector2){ f.cx - f.half, f.cy }, (Vector2){ f.cx + f.half, f.cy }, f.stroke, ink);
    DrawLineEx((Vector2){ f.cx, f.cy - f.half }, (Vector2){ f.cx, f.cy + f.half }, f.stroke, ink);
}

// ============================================================================
// Geometry-edit tool glyph
// ============================================================================

// Draw the geometry-edit pictogram: a small triangle outline with a filled dot at each vertex,
// reading as "vertex handles you can drag". Monochrome, centred in e->screen_box, composed from
// raylib primitives with no heap allocation. Like the other tool glyphs the ink is the button's
// font colour (see UIIcon_Ink). Attached via UIElement.on_draw.
void UIIcon_DrawGeometryEdit(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }

    // Ink follows the button's bound toggle state through its font colour (see UIIcon_Ink).
    Color ink = UIIcon_Ink(e);

    // Three vertices of an upright triangle centred on the fit (first vertex at the top).
    const int sides = 3;
    float radius = f.half * 0.9f;
    float start = -PI * 0.5f; // Point the first vertex up.
    Vector2 verts[3];
    for (int i = 0; i < sides; i++)
    {
        float a = start + (float)i / (float)sides * 2.0f * PI;
        verts[i] = (Vector2){ f.cx + cosf(a) * radius, f.cy + sinf(a) * radius };
    }

    // Closed outline of the triangle (DrawLineEx loop so the stroke width is respected).
    for (int i = 0; i < sides; i++)
    {
        DrawLineEx(verts[i], verts[(i + 1) % sides], f.stroke, ink);
    }

    // A filled handle dot at each vertex (the draggable points).
    float dot = fmaxf(1.5f, f.half * 0.22f);
    for (int i = 0; i < sides; i++)
    {
        DrawCircleV(verts[i], dot, ink);
    }
}

// ============================================================================
// Transform tool glyph
// ============================================================================

// Draw the transform tool pictogram for its mode: in ROTATE a ring (an arc of most of a circle) with an arrowhead at its
// end, in SCALE a small square inside a larger one with a diagonal out to its corner, otherwise four short arrows out
// from the centre ("move this way or that"). Monochrome ink as the other glyphs.
void UIIcon_DrawTransform(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }
    Color ink = UIIcon_Ink(e);
    const float r = f.half * 0.85f;
    const float head = fmaxf(2.0f, f.half * 0.3f);
    if (TransformGizmo_GetMode() == TRANSFORM_GIZMO_ROTATE)
    {
        // A ring from 30 to 300 degrees, drawn as short segments, then an arrowhead at its end pointing along it.
        const int steps = 18;
        Vector2 last = {f.cx + (cosf(PI / 6.0f) * r), f.cy - (sinf(PI / 6.0f) * r)};
        for (int i = 1; i <= steps; i++)
        {
            float a = (PI / 6.0f) + ((float)i / (float)steps) * (1.5f * PI);
            Vector2 next = {f.cx + (cosf(a) * r), f.cy - (sinf(a) * r)};
            DrawLineEx(last, next, f.stroke, ink);
            last = next;
        }
        // The end is at 300 degrees; the ring runs on toward 300 + 90 (its tangent there, counter-clockwise on screen).
        const float end = (PI / 6.0f) + (1.5f * PI);
        Vector2 tangent = {-sinf(end), -cosf(end)};
        Vector2 side = {cosf(end), -sinf(end)};
        DrawTriangle((Vector2){last.x + (tangent.x * head), last.y + (tangent.y * head)},
                     (Vector2){last.x + (side.x * head * 0.6f), last.y + (side.y * head * 0.6f)},
                     (Vector2){last.x - (side.x * head * 0.6f), last.y - (side.y * head * 0.6f)}, ink);
        DrawTriangle((Vector2){last.x + (tangent.x * head), last.y + (tangent.y * head)},
                     (Vector2){last.x - (side.x * head * 0.6f), last.y - (side.y * head * 0.6f)},
                     (Vector2){last.x + (side.x * head * 0.6f), last.y + (side.y * head * 0.6f)}, ink);
        UIIcon_DrawOptionsMark(e); // Right-click opens its options
        return;
    }
    if (TransformGizmo_GetMode() == TRANSFORM_GIZMO_SCALE)
    {
        // A small square in the lower left and a larger one sharing its corner, with a diagonal from the small one's
        // far corner out to the large one's ("grow this"), and a filled handle square at that corner.
        const float small = r * 0.8f;
        const Rectangle outer = {f.cx - r, f.cy - r, 2.0f * r, 2.0f * r};
        const Rectangle inner = {f.cx - r, f.cy + r - small, small, small};
        DrawRectangleLinesEx(outer, f.stroke, ink);
        DrawRectangleLinesEx(inner, f.stroke, ink);
        DrawLineEx((Vector2){inner.x + small, inner.y}, (Vector2){f.cx + r, f.cy - r}, f.stroke, ink);
        DrawRectangleV((Vector2){f.cx + r - head, f.cy - r}, (Vector2){head, head}, ink);
        UIIcon_DrawOptionsMark(e); // Right-click opens its options
        return;
    }
    // Four arrows: a cross with a small arrowhead (two strokes) at each end.
    const Vector2 dirs[4] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    for (int i = 0; i < 4; i++)
    {
        Vector2 tip = {f.cx + (dirs[i].x * r), f.cy + (dirs[i].y * r)};
        DrawLineEx((Vector2){f.cx, f.cy}, tip, f.stroke, ink);
        Vector2 back = {tip.x - (dirs[i].x * head), tip.y - (dirs[i].y * head)};
        DrawLineEx(tip, (Vector2){back.x + (dirs[i].y * head * 0.7f), back.y + (dirs[i].x * head * 0.7f)}, f.stroke, ink);
        DrawLineEx(tip, (Vector2){back.x - (dirs[i].y * head * 0.7f), back.y - (dirs[i].x * head * 0.7f)}, f.stroke, ink);
    }
    UIIcon_DrawOptionsMark(e); // Right-click opens its options
}

// Draw the play pictogram: a triangle pointing right, outlined in the monochrome ink like the other glyphs.
void UIIcon_DrawPlay(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }
    Color ink = UIIcon_Ink(e);
    const float r = f.half * 0.8f;
    // Its three corners: top-left, bottom-left and the point on the right (nudged right so it looks centred).
    const Vector2 top = {f.cx - (r * 0.6f), f.cy - r};
    const Vector2 bottom = {f.cx - (r * 0.6f), f.cy + r};
    const Vector2 point = {f.cx + (r * 0.9f), f.cy};
    DrawLineEx(top, bottom, f.stroke, ink);
    DrawLineEx(bottom, point, f.stroke, ink);
    DrawLineEx(point, top, f.stroke, ink);
    UIIcon_DrawOptionsMark(e); // Right-click opens its options
}

// ============================================================================
// Toggle glyphs (ink from UIIcon_Ink: the button font colour set by the binding refresh)
// ============================================================================

// Dashboard (debug.dashboard): a gauge dial. A thin ring (circle outline, approximated by a
// slightly larger filled disc with a smaller background-coloured disc punched out is avoided to
// keep a single ink; instead a ring is drawn as a line loop around the rim) plus one short radial
// needle from the centre to the upper-right rim. Reads as a speedometer/dashboard dial.
void UIIcon_DrawDashboard(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }
    Color ink = UIIcon_Ink(e);
    
    // Dial rim: a ring drawn as a closed line loop of N points around the centre (a single-ink
    // outline, respecting the stroke width without a filled disc).
    float radius = f.half * 0.85f;
    const int sides = 16; // Enough to read as a smooth circle at tile size.
    Vector2 prev = { f.cx + radius, f.cy };
    for (int i = 1; i <= sides; i++)
    {
        float a = (float)i / (float)sides * 2.0f * PI;
        Vector2 cur = { f.cx + cosf(a) * radius, f.cy + sinf(a) * radius };
        DrawLineEx(prev, cur, f.stroke, ink);
        prev = cur;
    }

    // Needle: a short radial line from the centre to the upper-right rim (about -45 degrees).
    float needle = radius * 0.9f;
    Vector2 tip = { f.cx + cosf(-PI * 0.25f) * needle, f.cy + sinf(-PI * 0.25f) * needle };
    DrawLineEx((Vector2){ f.cx, f.cy }, tip, f.stroke, ink);
}

// Viewport Grid (view.viewport-grid): a screen frame (one rect outline) with a single centred
// cross (one H + one V line). Reads as "one screen, one divider" - the coarsest grid-family glyph.
void UIIcon_DrawViewportGrid(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }
    Color ink = UIIcon_Ink(e);

    // Screen frame.
    Rectangle frame = { f.cx - f.half, f.cy - f.half, f.half * 2.0f, f.half * 2.0f };
    DrawRectangleLinesEx(frame, f.stroke, ink);

    // Single centred cross.
    DrawLineEx((Vector2){ f.cx, f.cy - f.half }, (Vector2){ f.cx, f.cy + f.half }, f.stroke, ink);
    DrawLineEx((Vector2){ f.cx - f.half, f.cy }, (Vector2){ f.cx + f.half, f.cy }, f.stroke, ink);
}

// Draw a 3x3 grid (outline + two interior H + two interior V lines) centred on the fit. Shared by
// World Grid and World Grid Labels so the dense grid reads identically; the Labels variant adds
// tick dots on top. interior intersection coordinates are the thirds of the frame. The outer frame
// is drawn with its own stroke so the World Grid glyph can show the bold world border.
//
//   f            : centred glyph fit.
//   ink          : line colour.
//   frame_stroke : stroke width of the outer frame (interior lines use f->stroke).
static void UIIcon_DrawGrid3x3(const UIIconFit *f, Color ink, float frame_stroke)
{
    float left = f->cx - f->half;
    float top = f->cy - f->half;
    float span = f->half * 2.0f;
    float third = span / 3.0f;

    // Outer frame.
    Rectangle frame = { left, top, span, span };
    DrawRectangleLinesEx(frame, frame_stroke, ink);

    // Two interior vertical lines and two interior horizontal lines at the thirds.
    for (int i = 1; i <= 2; i++)
    {
        float vx = left + third * (float)i;
        float hy = top + third * (float)i;
        DrawLineEx((Vector2){ vx, top }, (Vector2){ vx, top + span }, f->stroke, ink);
        DrawLineEx((Vector2){ left, hy }, (Vector2){ left + span, hy }, f->stroke, ink);
    }
}

// World Grid (view.world-grid): a dense 3x3 grid, no ticks. Distinguished from Viewport (single
// cross) by density and from Universe (one coarse cell) by its finer cells. The button cycles three
// modes, read directly from world_grid_mode so each is recognisable at a glance:
//   FULL   - bright 3x3 grid with a BOLD outer frame (grid lines + border);
//   BORDER - bright BOLD frame only (border only);
//   OFF    - the plain 3x3 grid in the normal ink (nothing drawn in the world).
// The ON tile still comes from the binding (it reports "enabled" for FULL and BORDER).
void UIIcon_DrawWorldGrid(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }
    Color ink = UIIcon_Ink(e);
    float bold = f.stroke * 2.0f;

    switch (world_grid_mode)
    {
        case WORLD_GRID_MODE_FULL:
            UIIcon_DrawGrid3x3(&f, ink, bold);
            break;
        case WORLD_GRID_MODE_BORDER:
        {
            Rectangle frame = { f.cx - f.half, f.cy - f.half, f.half * 2.0f, f.half * 2.0f };
            DrawRectangleLinesEx(frame, bold, ink);
            break;
        }
        default: // WORLD_GRID_MODE_OFF.
            UIIcon_DrawGrid3x3(&f, ink, f.stroke);
            break;
    }
}

// World Grid Labels (view.world-grid-labels): the dense 3x3 grid plus small tick dots at the four
// interior intersections, connoting labels. The ticks separate it from the plain World Grid glyph.
void UIIcon_DrawWorldGridLabels(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }
    Color ink = UIIcon_Ink(e);
    UIIcon_DrawGrid3x3(&f, ink, f.stroke);

    // Tick dots at the four interior intersections (the 1/3 and 2/3 crossings).
    float left = f.cx - f.half;
    float top = f.cy - f.half;
    float third = (f.half * 2.0f) / 3.0f;
    float dot = fmaxf(1.0f, f.half * 0.1f); // ~glyph_size * 0.05f.
    for (int gx = 1; gx <= 2; gx++)
    {
        for (int gy = 1; gy <= 2; gy++)
        {
            DrawCircleV((Vector2){ left + third * (float)gx, top + third * (float)gy }, dot, ink);
        }
    }
}

// Universe Grid Labels (view.universe-grid-labels): a coarse single-cell grid (one big rect + one
// centred cross) plus tick dots at the cross centre and the four corners. Distinguished from World
// by coarseness (one cell vs 3x3) and from Viewport by the tick dots.
void UIIcon_DrawUniverseGridLabels(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }
    Color ink = UIIcon_Ink(e);

    // Coarse single cell + centred cross.
    Rectangle frame = { f.cx - f.half, f.cy - f.half, f.half * 2.0f, f.half * 2.0f };
    DrawRectangleLinesEx(frame, f.stroke, ink);
    DrawLineEx((Vector2){ f.cx, f.cy - f.half }, (Vector2){ f.cx, f.cy + f.half }, f.stroke, ink);
    DrawLineEx((Vector2){ f.cx - f.half, f.cy }, (Vector2){ f.cx + f.half, f.cy }, f.stroke, ink);

    // Tick dots: centre + four corners (coarse, labelled).
    float dot = fmaxf(1.0f, f.half * 0.1f);
    DrawCircleV((Vector2){ f.cx, f.cy }, dot, ink);
    DrawCircleV((Vector2){ f.cx - f.half, f.cy - f.half }, dot, ink);
    DrawCircleV((Vector2){ f.cx + f.half, f.cy - f.half }, dot, ink);
    DrawCircleV((Vector2){ f.cx - f.half, f.cy + f.half }, dot, ink);
    DrawCircleV((Vector2){ f.cx + f.half, f.cy + f.half }, dot, ink);
}

// UI Borders (view.ui-borders): a visibly THICK rect outline with a thinner concentric inset rect,
// reading as "borders on". The double outline distinguishes it from the plain AABB rect.
void UIIcon_DrawUIBorders(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }
    Color ink = UIIcon_Ink(e);

    // Outer frame at a thick stroke.
    Rectangle outer = { f.cx - f.half, f.cy - f.half, f.half * 2.0f, f.half * 2.0f };
    DrawRectangleLinesEx(outer, f.stroke * 2.0f, ink);

    // Inner concentric inset frame at the base stroke.
    float inset = f.half * 0.55f;
    Rectangle inner = { f.cx - inset, f.cy - inset, inset * 2.0f, inset * 2.0f };
    DrawRectangleLinesEx(inner, f.stroke, ink);
}

// Object Axes (gizmo.object-axes): two perpendicular arrows from a common origin at the glyph's
// lower-left - a horizontal (X) and a vertical (Y) shaft, each capped with two short diagonal
// arrowhead strokes (reusing the Nudge arrowhead construction). Reads as a coordinate gizmo.
void UIIcon_DrawBodyAxes(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }
    Color ink = UIIcon_Ink(e);

    // Common origin at the lower-left of the glyph box.
    Vector2 origin = { f.cx - f.half, f.cy + f.half };
    Vector2 x_tip = { f.cx + f.half, f.cy + f.half }; // X shaft -> right.
    Vector2 y_tip = { f.cx - f.half, f.cy - f.half };  // Y shaft -> up.

    DrawLineEx(origin, x_tip, f.stroke, ink);
    DrawLineEx(origin, y_tip, f.stroke, ink);

    // Arrowheads: two short diagonal strokes back from each tip.
    float head = f.half * 0.35f;
    // X arrowhead (pointing right).
    DrawLineEx(x_tip, (Vector2){ x_tip.x - head, x_tip.y - head }, f.stroke, ink);
    DrawLineEx(x_tip, (Vector2){ x_tip.x - head, x_tip.y + head }, f.stroke, ink);
    // Y arrowhead (pointing up).
    DrawLineEx(y_tip, (Vector2){ y_tip.x - head, y_tip.y + head }, f.stroke, ink);
    DrawLineEx(y_tip, (Vector2){ y_tip.x + head, y_tip.y + head }, f.stroke, ink);
}

// Object Hull (gizmo.object-hull): a convex polygon outline (a hexagon). The vertices are computed
// inline around the glyph centre (no heap allocation, so CreateVertices_* is intentionally not
// used) and drawn as a closed DrawLineEx loop so the outline respects the stroke width.
void UIIcon_DrawBodyHull(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }
    Color ink = UIIcon_Ink(e);

    const int sides = 6;             // Hexagon.
    float radius = f.half * 0.95f;
    float start = -PI * 0.5f;        // First vertex at the top for a flat-ish, upright hull.

    Vector2 first = { f.cx + cosf(start) * radius, f.cy + sinf(start) * radius };
    Vector2 prev = first;
    for (int i = 1; i < sides; i++)
    {
        float a = start + (float)i / (float)sides * 2.0f * PI;
        Vector2 cur = { f.cx + cosf(a) * radius, f.cy + sinf(a) * radius };
        DrawLineEx(prev, cur, f.stroke, ink);
        prev = cur;
    }
    DrawLineEx(prev, first, f.stroke, ink); // Close the loop.
}

// Object AABB (gizmo.object-aabb): an axis-aligned rect outline (base stroke) with a small filled
// dot centred inside it. The inner dot distinguishes it from UI Borders (thick/concentric frame).
void UIIcon_DrawBodyAABB(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }
    Color ink = UIIcon_Ink(e);

    Rectangle box = { f.cx - f.half, f.cy - f.half, f.half * 2.0f, f.half * 2.0f };
    DrawRectangleLinesEx(box, f.stroke, ink);

    float dot = fmaxf(1.5f, f.half * 0.22f);
    DrawCircleV((Vector2){ f.cx, f.cy }, dot, ink);
}

// Object cells (gizmo.object-cells): a 3 x 3 grid of small square outlines, reading as an object made of cells. The
// gaps between them tell it from the Cell paint glyph's 2 x 2 grid with one filled cell.
void UIIcon_DrawBodyCells(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }
    Color ink = UIIcon_Ink(e);
    const float pitch = (f.half * 2.0f) / 3.0f; // One cell and its gap
    const float side = pitch * 0.7f;
    const float stroke = fmaxf(1.0f, f.stroke * 0.6f);
    for (int row = 0; row < 3; row++)
    {
        for (int col = 0; col < 3; col++)
        {
            Rectangle cell = {f.cx - f.half + (col * pitch) + ((pitch - side) * 0.5f),
                              f.cy - f.half + (row * pitch) + ((pitch - side) * 0.5f), side, side};
            DrawRectangleLinesEx(cell, stroke, ink);
        }
    }
}
// Collision markers (gizmo.collisions): a filled contact dot at the centre with eight short radial
// ticks around it, reading as an impact burst. The ticks (no outline rect) separate it from the
// Object AABB glyph's rect-plus-dot. Ink comes from UIIcon_Ink.
void UIIcon_DrawCollisions(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }
    Color ink = UIIcon_Ink(e);

    // Central contact point.
    float dot = fmaxf(1.5f, f.half * 0.25f);
    DrawCircleV((Vector2){ f.cx, f.cy }, dot, ink);

    // Eight spokes: each runs from just outside the dot to the glyph's rim.
    float inner = f.half * 0.5f;
    float outer = f.half;
    for (int spoke = 0; spoke < 8; spoke++)
    {
        float angle = (float)spoke * (PI * 0.25f);
        Vector2 from = { f.cx + cosf(angle) * inner, f.cy + sinf(angle) * inner };
        Vector2 to = { f.cx + cosf(angle) * outer, f.cy + sinf(angle) * outer };
        DrawLineEx(from, to, f.stroke, ink);
    }
}

void UIIcon_DrawNames(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }
    Color ink = UIIcon_Ink(e);
    // A tag on the left: a box with a pointed end and a hole, then two lines of "text" to its right.
    const float h = f.half;
    const Vector2 tag[5] = {{f.cx - h, f.cy - h * 0.45f}, {f.cx - h * 0.15f, f.cy - h * 0.45f}, {f.cx + h * 0.15f, f.cy},
                            {f.cx - h * 0.15f, f.cy + h * 0.45f}, {f.cx - h, f.cy + h * 0.45f}};
    for (int i = 0; i < 5; i++)
    {
        DrawLineEx(tag[i], tag[(i + 1) % 5], f.stroke, ink);
    }
    DrawCircleV((Vector2){f.cx - h * 0.7f, f.cy}, fmaxf(1.0f, h * 0.12f), ink);
    DrawLineEx((Vector2){f.cx + h * 0.35f, f.cy - h * 0.25f}, (Vector2){f.cx + h, f.cy - h * 0.25f}, f.stroke, ink);
    DrawLineEx((Vector2){f.cx + h * 0.35f, f.cy + h * 0.25f}, (Vector2){f.cx + h * 0.8f, f.cy + h * 0.25f}, f.stroke, ink);
}
// ============================================================================
// File (save / load) glyphs
// ============================================================================

// Draw the Save pictogram: a floppy disk outline with a shutter at the top and a label panel at the bottom.
// Monochrome raylib primitives centred in e->screen_box; ink is the button's font colour (see UIIcon_Ink).
void UIIcon_DrawSave(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }
    Color ink = UIIcon_Ink(e);
    float s = f.half * 0.9f; // Half extent of the disk body.

    // Disk body.
    DrawRectangleLinesEx((Rectangle){ f.cx - s, f.cy - s, s * 2.0f, s * 2.0f }, f.stroke, ink);
    // Metal shutter along the top edge.
    DrawRectangleLinesEx((Rectangle){ f.cx - s * 0.5f, f.cy - s, s, s * 0.55f }, f.stroke, ink);
    // Label panel in the lower half.
    DrawRectangleLinesEx((Rectangle){ f.cx - s * 0.6f, f.cy + s * 0.1f, s * 1.2f, s * 0.7f }, f.stroke, ink);
}

// Draw the Load pictogram: an open folder (back outline with a tab, plus a slanted front edge).
// Monochrome raylib primitives centred in e->screen_box; ink is the button's font colour (see UIIcon_Ink).
void UIIcon_DrawLoad(UIElement *e)
{
    UIIconFit f;
    if (!UIIcon_Fit(e, &f))
    {
        return;
    }
    Color ink = UIIcon_Ink(e);
    float s = f.half * 0.9f;

    // Folder back: left side, tab, top edge and right side as one polyline.
    Vector2 back[6] = {
        { f.cx - s, f.cy + s * 0.8f },
        { f.cx - s, f.cy - s * 0.7f },
        { f.cx - s * 0.2f, f.cy - s * 0.7f },
        { f.cx + s * 0.1f, f.cy - s * 0.35f },
        { f.cx + s, f.cy - s * 0.35f },
        { f.cx + s, f.cy - s * 0.1f },
    };
    for (int i = 0; i < 5; i++)
    {
        DrawLineEx(back[i], back[i + 1], f.stroke, ink);
    }
    // Open front flap: slanted left edge, top edge and the bottom edge closing the shape.
    Vector2 front[4] = {
        { f.cx - s, f.cy + s * 0.8f },
        { f.cx - s * 0.6f, f.cy - s * 0.1f },
        { f.cx + s, f.cy - s * 0.1f },
        { f.cx + s * 0.6f, f.cy + s * 0.8f },
    };
    for (int i = 0; i < 3; i++)
    {
        DrawLineEx(front[i], front[i + 1], f.stroke, ink);
    }
    DrawLineEx(front[3], front[0], f.stroke, ink);
}

// ============================================================================
// Fold and dropdown marks (drawn beside a button's text, not instead of it)
// ============================================================================

// The square a mark is drawn in: a side of about the text height (40% of the button), vertically centred. False when the button is too small for a legible mark.
static bool UIIcon_MarkBox(const UIElement *e, float *out_side, float *out_top)
{
    float side = floorf(e->screen_box.dimensions.y * 0.4f);
    if (side < 3.0f)
    {
        return false;
    }
    *out_side = side;
    *out_top = floorf(e->screen_box.coords.y + (e->screen_box.dimensions.y - side) * 0.5f);
    return true;
}

// The left edge of a mark at the button's text inset (its padding) from the left or the right.
static float UIIcon_MarkLeft(const UIElement *e, bool at_right, float side)
{
    float inset = fmaxf(e->padding.x, 4.0f);
    return at_right ? floorf(e->screen_box.coords.x + e->screen_box.dimensions.x - inset - side)
                    : floorf(e->screen_box.coords.x + inset);
}

// Draw the down-pointing triangle at the left or right text inset (an open fold, or a dropdown). Vertices in raylib's counter-clockwise
// screen order: top-left, bottom tip, top-right.
static void UIIcon_DrawDownTriangle(const UIElement *e, bool at_right)
{
    float side = 0.0f;
    float top = 0.0f;
    if (!e || !UIIcon_MarkBox(e, &side, &top))
    {
        return;
    }
    float left = UIIcon_MarkLeft(e, at_right, side);
    float height = floorf(side * 0.7f); // A flat triangle reads as a chevron at small sizes
    top += floorf((side - height) * 0.5f);
    DrawTriangle((Vector2){left, top}, (Vector2){left + side * 0.5f, top + height}, (Vector2){left + side, top},
                 UIIcon_Ink(e));
}

void UIIcon_DrawFoldClosed(UIElement *e)
{
    float side = 0.0f;
    float top = 0.0f;
    if (!e || !UIIcon_MarkBox(e, &side, &top))
    {
        return;
    }
    // Pointing right: top-left, bottom-left, right tip (counter-clockwise on screen).
    float left = UIIcon_MarkLeft(e, false, side);
    float width = floorf(side * 0.7f);
    left += floorf((side - width) * 0.5f);
    DrawTriangle((Vector2){left, top}, (Vector2){left, top + side}, (Vector2){left + width, top + side * 0.5f},
                 UIIcon_Ink(e));
}

void UIIcon_DrawFoldOpen(UIElement *e)
{
    UIIcon_DrawDownTriangle(e, false);
}

void UIIcon_DrawDropdownMark(UIElement *e)
{
    UIIcon_DrawDownTriangle(e, true);
}
