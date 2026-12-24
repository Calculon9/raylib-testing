/**********************************************************************************************
*
COLLIDER VIEW MODULE
*
Every object has a LOOK (what is drawn: a 2D entity's outline, extrusion or sprite; a 3D body's mesh or cells, or its
pieces when it has neither) and a COLLIDER (the pieces physics uses). This module keeps the two apart on screen:
*
- One COLLIDER COLOUR (green) that only colliders are ever drawn in, and a brighter shade for the piece being edited.
  Looks, selection outlines and handles never use it, so green always means "this is what collides".
- The COLLIDER VIEW, stepped by the toolbar's collider button: LOOK (the scene as it is drawn; only the selection's
  collider is outlined), BOTH (every object's collider outlined in green over its look) and COLLIDER (every collider
  outlined over looks drawn dimmed, so the colliders stand out). The view is the GIZMO_HULL toggle's state
  (object_gizmos.h): the hull gizmo was the collider outline, so the two are one control.
*
**********************************************************************************************/
#ifndef COLLIDER_VIEW_H
#define COLLIDER_VIEW_H

#include <stdbool.h>
#include "colour/colour.h" // ColourRgba

struct SceneLight;

// The collider view's mode, in the order the toolbar button steps through it.
typedef enum ColliderViewMode
{
    COLLIDER_VIEW_LOOK = 0, // The scene as drawn; only the selection's collider is outlined
    COLLIDER_VIEW_BOTH,     // Every collider outlined in green over its look
    COLLIDER_VIEW_COLLIDER, // Every collider outlined over dimmed looks
    COLLIDER_VIEW_MODE_COUNT
} ColliderViewMode;

// The colour every collider outline is drawn in, the brighter one of the piece being edited (the transform tool's and
// geometry editor's piece, while the COLLIDER tab is open), and the outline width of a whole-scene collider outline.
#define COLLIDER_COLOUR ((ColourRgba){70, 220, 110, 255})
#define COLLIDER_ACTIVE_COLOUR ((ColourRgba){190, 255, 150, 255})
#define COLLIDER_LINE_WIDTH_PX 1.5f

// How much a dimmed look keeps of its light in COLLIDER mode (0 .. 1).
#define COLLIDER_VIEW_LOOK_DIM 0.35f

// The current mode, and stepping it LOOK -> BOTH -> COLLIDER -> LOOK.
ColliderViewMode ColliderView_GetMode(void);
void ColliderView_Cycle(void);

// Whether every object's collider is outlined (BOTH or COLLIDER), and whether looks are dimmed (COLLIDER only).
bool ColliderView_ShowsAll(void);
bool ColliderView_DimsLooks(void);

// The mode's name for hints ("LOOK", "BOTH", "COLLIDER").
const char *ColliderView_ModeName(ColliderViewMode mode);

// Dim `light` for drawing looks in COLLIDER mode (its sun, ambient and point lights scaled by COLLIDER_VIEW_LOOK_DIM);
// nothing in the other modes. Lit looks are dimmed this way so no renderer needs a second colour path.
void ColliderView_DimLight(struct SceneLight *light);

#endif // COLLIDER_VIEW_H
