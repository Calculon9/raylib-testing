/**********************************************************************************************
*
UNIVERSE RENDERER MODULE
*
**********************************************************************************************/
#ifndef UNIVERSE_RENDERER_H
#define UNIVERSE_RENDERER_H

#include "camera/camera.h"
#include "world/universe.h"

#include "world/world_renderer.h" // The per-world draws and the editor overlays (WorldRenderer_*)

Vector2d UniverseRenderer_GetResolution(void);

// Draw the whole universe inside the open post-process scene: the world background, the universe grid, the root
// world's entities, every visible nested world in draw order (each in its own render style), the camera marker and the
// universe debug overlays.
void UniverseRenderer_Draw(Universe *universe, CameraViewBox camera_view, Matrix3x3 camera_to_pixel_mtx);

#endif
