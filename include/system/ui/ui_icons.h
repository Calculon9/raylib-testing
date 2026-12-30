/**********************************************************************************************
*
UI ICONS MODULE
*
A small home for the toolbar's procedural icon glyphs. Each function is an on_draw hook
(UIEventHandler-compatible: void Fn(UIElement *)) that the renderer calls on top of an element's
flat box. Every glyph reads e->screen_box for geometry, is composed from the same raylib
primitives the Nudge glyph uses (DrawLineEx / DrawRectangleLinesEx / DrawCircleV / line loops),
and tints itself by ON/OFF state. The toggle glyphs read e->colour_fill (which the per-frame
binding refresh sets to ACTIVE/INACTIVE role fill), so they stay in lock-step with the button fill
without duplicating the name->DebugOverlayId mapping; the Nudge glyph keeps its own tool-state
tint because the Nudge button carries no binding=.
*
**********************************************************************************************/
#ifndef UI_ICONS_H
#define UI_ICONS_H

#include "ui/ui.h" // UIElement (the on_draw hook target)

// Nudge tool glyph: an arrow pushing a small box with a couple of trailing motion dots.
void UIIcon_DrawNudge(UIElement *e);
// Blast tool glyph: rays bursting from a centre, with small chips flying off.
void UIIcon_DrawBlast(UIElement *e);
// Matter paint tool glyph: a brush laid across a row of cells, the cells under its tip filled.
void UIIcon_DrawMatterPaint(UIElement *e);

// Cell Paint tool glyph: a 2x2 grid of cells with one cell filled ("paint a cell"). The frame
// ink follows the active-tool state while the inner swatch shows the ACTIVE TILE TYPE's palette
// colour (the tile-type cycle shares this button), so the one consolidated button shows
// both the tool-active state and the colour the mouse wheel selects.
void UIIcon_DrawCellPaint(UIElement *e);

// Spawn TOOL glyph: a generic place/crosshair pictogram (a small shape outline with a crosshair),
// drawn in the active-tool ink (the role text of the button, ACTIVE or INACTIVE, normal text ink
// otherwise), exactly like the other tool glyphs.
void UIIcon_DrawToolSpawn(UIElement *e);

// Dashboard toggle (debug.dashboard): a gauge dial (circle ring + short radial needle).
void UIIcon_DrawDashboard(UIElement *e);

// Viewport Grid toggle (view.viewport-grid): a screen frame with a single centred cross.
void UIIcon_DrawViewportGrid(UIElement *e);

// World Grid toggle (view.world-grid): a rect outline split 3x3 by two H + two V lines (dense).
void UIIcon_DrawWorldGrid(UIElement *e);

// World Grid Labels toggle (view.world-grid-labels): the dense 3x3 grid plus tick dots.
void UIIcon_DrawWorldGridLabels(UIElement *e);

// Universe Grid Labels toggle (view.universe-grid-labels): a coarse single-cell grid plus ticks.
void UIIcon_DrawUniverseGridLabels(UIElement *e);

// UI Borders toggle (view.ui-borders): a thick rect outline with a thinner concentric inset.
void UIIcon_DrawUIBorders(UIElement *e);

// Object Axes toggle (gizmo.object-axes): two perpendicular arrows from a common origin.
void UIIcon_DrawBodyAxes(UIElement *e);

// Object Hull toggle (gizmo.object-hull): a convex polygon (hexagon) outline.
void UIIcon_DrawBodyHull(UIElement *e);

// Object AABB toggle (gizmo.object-aabb): a rect outline with a small centred dot inside.
void UIIcon_DrawBodyAABB(UIElement *e);
// Object cells toggle (gizmo.object-cells): a 3 x 3 grid of small square outlines.
void UIIcon_DrawBodyCells(UIElement *e);

// Collision-marker toggle (gizmo.collisions): a filled contact dot with short radial ticks around
// it (an "impact burst"). Uses UIIcon_Ink, so ON/OFF follows the button's own binding.
void UIIcon_DrawCollisions(UIElement *e);
// Draw the Names toggle glyph: a tag (a label with a hole) beside two text lines. Ink as UIIcon_Ink.
void UIIcon_DrawNames(UIElement *e);

// Geometry-edit tool glyph: a small polygon outline with dots at its vertices (a "vertex handles"
// pictogram). Like the tool glyphs it owns its ink path keyed on the UIState geometry-edit flag
// (the ACTIVE role ink when active, normal text ink otherwise); it does NOT use UIIcon_Ink
// because the button carries no binding=.
void UIIcon_DrawGeometryEdit(UIElement *e);
// The transform tool's glyph: four-way arrows in MOVE (and OFF), a ring with an arrowhead in ROTATE.
void UIIcon_DrawTransform(UIElement *e);
// The play button's glyph: a right-pointing triangle outline ("play").
void UIIcon_DrawPlay(UIElement *e);

// Save glyph (floppy disk outline) and Load glyph (open folder) for the toolbar file group. Ink via UIIcon_Ink,
// so the buttons carry a constant-off binding like the other glyph buttons.
void UIIcon_DrawSave(UIElement *e);
void UIIcon_DrawLoad(UIElement *e);

// Marks drawn beside a button's text (one family: the same small filled triangle, in the button's text colour; see
// UI_STYLE_GUIDE.md "Fold and dropdown marks"). The fold mark sits at the LEFT of a header whose card folds, in the
// first character cell (the caption starts with two spaces to leave it free): pointing right while folded, down while
// open. The dropdown mark sits at the RIGHT edge of a button that opens a list, pointing down.
void UIIcon_DrawFoldClosed(UIElement *e);
void UIIcon_DrawFoldOpen(UIElement *e);
void UIIcon_DrawDropdownMark(UIElement *e);

#endif // UI_ICONS_H
