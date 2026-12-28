/**********************************************************************************************
*
*   WORLD RENDERER MODULE
*
*   Draws one world (its grid space and entities) and the editor overlays that sit on top of the
*   drawn worlds. Implemented in world_renderer.c; the universe renderer (universe_renderer.c)
*   calls DrawWorldGround, then DrawBodies2d / DrawWorldEntities, for every visible world in draw order.
*
**********************************************************************************************/
#ifndef WORLD_RENDERER_H
#define WORLD_RENDERER_H

#include "camera/camera.h"
#include "entities/light.h" // SceneLight
#include "world/universe.h"
#include "world/world.h"
#include "world/world2d.h"
#include "entities/material.h"     // MaterialSlot, MaterialSurface
#include "system/draw_primitives.h" // ExtrusionFace

// Draw one nested world in two parts: its ground (grid space and cells) and, separately, its entities (lit by the
// world's resolved light) with the geometry editor's handles for it. The universe renderer draws every world's ground
// before any world's entities, so a flat world never covers a solid that stands in front of it.
void DrawWorldGround(World *world, Camera2d *universe_camera);
void DrawWorldEntities(World *world, Camera2d *universe_camera);

// Draw a world's entities through `space_to_pixel_mtx`. `height_column` is the world's
// ResolveWorldHeightColumn (zero under a flat camera): entities with an ExtrusionComponent are drawn
// as solids with it under a tilted camera, their walls shaded by `light` (Lighting_ResolveForWorld).
void DrawBodies2d(LArray *bodies, Matrix3x3 space_to_pixel_mtx, Vector3d height_column, const SceneLight *light);
// Draw a world's collision markers (the collisions gizmo, entity_gizmos.h) through space_to_pixel_mtx.
void DrawCollisionMarkers2d(const World *world, Matrix3x3 space_to_pixel_mtx);

// How an entity's material paints its surfaces, shared by the 2D and 3D views:
// - the slot that changes how a surface looks (a texture or a colour), or NULL when it draws in the entity's fill colour;
// - the texture coordinates of the TOP surface from the footprint's LOCAL vertices (STRETCH over its bounds, TILE every
//   tile_size units from its corner; WRAP maps as STRETCH on a flat face);
// - a slot in the wall-drawing layer's own form (ExtrusionFace, for DrawExtrudedProfile and ExtrusionTexCoords_Face).
const MaterialSlot *WorldRenderer_LookSlotForSurface(const MaterialComponent *material, MaterialSurface surface,
                                                    int wall_index);
void WorldRenderer_TopTextureCoords(const Vector2d *local_vertices, int count, const MaterialSlot *slot,
                                    Vector2d *out_uvs);
ExtrusionFace WorldRenderer_FaceFromSlot(const MaterialSlot *slot);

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
