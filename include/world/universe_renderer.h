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
// so an ellipse under a tilted camera); and the world layer is multiplied by the result. Call between PostFX_EndDrawing
// and PostFX_EndScene: a lit scene's post-process then multiplies the map in itself, before its levels and dither
// (PostFX_AppliesLightMap); otherwise the map is laid over the finished viewport here. The editor overlays and the UI
// stay unlit. Does nothing while UniverseRenderer_LightingActive is false.
void UniverseRenderer_DrawLighting(Universe *universe);

// Whether this frame's light map pass runs (the 2D view, with a drawn world dark or a point light drawn): what
// PostFX_BeginScene's `lit` is given, so the scene can hold its layers for the map.
bool UniverseRenderer_LightingActive(Universe *universe);

#endif
