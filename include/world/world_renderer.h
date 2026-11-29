/**********************************************************************************************
*
*   WORLD RENDERER MODULE
*
*   Draws one world (its grid space and entities) and the editor overlays that sit on top of the
*   drawn worlds. Implemented in world_renderer.c; the universe renderer (universe_renderer.c)
*   calls DrawWorldGround, then DrawNewtonoids / DrawWorldEntities, for every visible world in draw order.
*
**********************************************************************************************/
#ifndef WORLD_RENDERER_H
#define WORLD_RENDERER_H

#include "camera/camera.h"
#include "entities/light.h" // SceneLight
#include "world/universe.h"
#include "world/world.h"

// Draw one nested world in two parts: its ground (grid space and cells) and, separately, its entities (lit by the
// world's resolved light) with the geometry editor's handles for it. The universe renderer draws every world's ground
// before any world's entities, so a flat world never covers a solid that stands in front of it.
void DrawWorldGround(World2d *world, Camera2d *universe_camera);
void DrawWorldEntities(World2d *world, Camera2d *universe_camera);

// Draw a world's entities through `space_to_pixel_mtx`. `height_column` is the world's
// ResolveWorldHeightColumn (zero under a flat camera): entities with an ExtrusionComponent are drawn
// as solids with it under a tilted camera, their walls shaded by `light` (Lighting_ResolveForWorld).
void DrawNewtonoids(LArray *newtonoids, Matrix3x3 space_to_pixel_mtx, Vector3d height_column, const SceneLight *light);

// Outline every member of the central selection set (entities by their AABB, worlds by their
// cached bounds). A world-space overlay pass that only reads the set + existing bounds.
void WorldRenderer_DrawSelectionHighlights(Universe *universe);

// Draw the live marquee selection box in screen/pixel space while a DRAG_TARGET_MARQUEE drag is
// active in the game drag context. A no-op when no marquee drag is in progress.
void WorldRenderer_DrawMarquee(void);

// Draw the drop preview of a world drag (follow outline for a hosted world, landing footprint or refused host). Uses the
// same drop resolver as the release, changes no state, and is a no-op unless a world drag is active in the game viewport.
void WorldRenderer_DrawWorldDropGhost(Universe *universe);

#endif // WORLD_RENDERER_H
