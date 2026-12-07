#ifndef WORLD_RENDERER3D_H
#define WORLD_RENDERER3D_H

#include "camera/camera.h"     // CameraViewBox
#include "system/ui_palette.h" // UIWorldColours
#include "world/universe.h"

// The 3D view (Camera2d.view_3d): draw every visible world as real 3D geometry through gfx3d.h, depth-tested, with the
// universe camera's projection (Camera_PixelProjection). Each world is placed by its local-to-root matrix, heights
// scaled with it; its ground is its present cells as flat tiles (the root world shows the background, as in the 2D
// view), and each entity is its footprint at its height: an extruded entity a solid (walls from its profile's rings
// and a roof), any other a flat face. Lighting is the world's own (sun, ambient, point lights per pixel); emissive
// bodies are unlit. Outlines and grid lines are window-pixel lines, depth-tested (Gfx3d_DrawLine). Surfaces are painted
// by the entity's MATERIAL as in the 2D view (the same slots and texture coordinates: WorldRenderer_* and
// ExtrusionTexCoords_*), and cells by their tile's colour or texture. A sprite with a texture replaces the body: flat on the ground
// turned with the body, or upright as a billboard facing along the view. The universe grid and axes lie under everything
// (drawn first, without writing depth, so the worlds paint over them as in the 2D view), on the root world's floor.
// Point lights cast floor shadows (DrawLitGround3d). A 3D world (world3d.h) also draws its blocks and bodies.
// `view` is the camera's view box (GetCameraView) and `colours` the world colours, for the universe grid under the worlds,
// a line every `grid_cell_size` units.
void UniverseRenderer3d_DrawWorlds(Universe *universe, CameraViewBox view, const UIWorldColours *colours,
                                   float grid_cell_size);

// The 2D view's share of 3D worlds: their blocks and bodies, drawn through gfx3d.h over the 2D drawing of their ground
// (in the same projection as the 2D view, Camera_PixelProjection), so 3D worlds show in both views. Nothing when no
// visible world is 3D.
void UniverseRenderer3d_DrawBodies(Universe *universe);

#endif // WORLD_RENDERER3D_H
