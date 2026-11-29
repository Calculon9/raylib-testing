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

// Light the drawn world layer with the worlds' AMBIENCE components and the point lights. When any drawn world has some
// darkness: the light map is cleared to the root world's ambient light (fully lit without an AMBIENCE); each nested world
// with its own AMBIENCE then lays its ambient light over its grid area, parents before children, so a world without one
// shows its parent's; every point light of every visible world is added as a soft disc (lying on the ground of its world,
// so an ellipse under a tilted camera); and the game viewport is multiplied by the result. Call after PostFX_EndScene and
// before the editor overlays, so the overlays and the UI stay unlit. Does nothing while no drawn world is dark.
void UniverseRenderer_DrawLighting(Universe *universe);

#endif
