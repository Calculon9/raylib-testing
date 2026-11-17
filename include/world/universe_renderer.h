/**********************************************************************************************
*
UNIVERSE RENDERER MODULE
*
**********************************************************************************************/
#ifndef UNIVERSE_RENDERER_H
#define UNIVERSE_RENDERER_H

#include "camera/camera.h"
#include "world/universe.h"

Vector2d UniverseRenderer_GetResolution(void);
void UniverseRenderer_Draw(Universe *universe, CameraViewBox camera_view, Matrix3x3 camera_to_pixel_mtx);

// Outline every member of the central selection set (entities by their AABB, worlds by their
// cached bounds). A world-space overlay pass that only reads the set + existing bounds.
void WorldRenderer_DrawSelectionHighlights(Universe *universe);

// Draw the live marquee selection box in screen/pixel space while a DRAG_TARGET_MARQUEE drag is
// active in the game drag context. A no-op when no marquee drag is in progress.
void WorldRenderer_DrawMarquee(void);

// Draw the drop preview of a world drag (follow outline for a hosted world, landing footprint or refused host). Uses the
// same drop resolver as the release, changes no state, and is a no-op unless a world drag is active in the game viewport.
void WorldRenderer_DrawWorldDropGhost(Universe *universe);

#endif
