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
// by the entity's TEXTURES as in the 2D view (the same slots and texture coordinates: WorldRenderer_* and
// ExtrusionTexCoords_*), and cells by their tile's colour or texture. A sprite with a texture replaces the body: flat on the ground
// turned with the body, or upright as a billboard facing along the view. The universe grid and axes lie under everything
// (drawn first, without writing depth, so the worlds paint over them as in the 2D view), on the root world's floor.
// Point lights cast floor shadows (DrawLitGround3d). A 3D world (world3d.h) also draws its blocks and bodies.
// `view` is the camera's view box (GetCameraView) and `colours` the world colours, for the universe grid under the worlds,
// a line every `grid_cell_size` units.
void UniverseRenderer3d_DrawWorlds(Universe *universe, CameraViewBox view, const UIWorldColours *colours,
                                   float grid_cell_size);
// The grid's text labels in the 3D view, drawn as 2D text over the 3D layer (call after UniverseRenderer3d_DrawWorlds):
// the universe grid's when its labels toggle is on, and each visible nested world's when the world grid labels toggle is
// on and the world grid is in FULL mode. Cells narrower than 40 px on screen are not labelled, as in the 2D view.
void UniverseRenderer3d_DrawGridLabels(Universe *universe, CameraViewBox view, const UIWorldColours *colours,
                                       float grid_cell_size);
// The names of labelled bodies (LabelComponent) over the view while the Names toggle (DEBUG_ENTITY_NAMES) is on: each
// centred above its body (a 3D body's top, a 2D body's anchor at its base height), in either view, as 2D text.
void UniverseRenderer3d_DrawNames(Universe *universe);

// Renders this frame's sun shadow map when the 3D view is on and the sun lighting the world under the camera focus (the root's when none) can cast one (it needs a height above
// SUN_SHADOW_MIN_ELEVATION and something standing up), and records what the colour pass (UniverseRenderer3d_DrawWorlds)
// needs to read it. Casters are the visible solids (and the floor of a raised 3D world) of every world that shares the sun (same sun entity, placed by
// translation and uniform scale), drawn by the same routines as the colour pass. Call it once per frame BEFORE the world
// layer begins (PostFX_BeginScene and Gfx2d_BeginClip), as it draws into its own framebuffer. Any other frame (the 2D view,
// no sun, a failed map) leaves no map in use. `view` is the camera's view box (GetCameraView).
void UniverseRenderer3d_RenderSunShadow(Universe *universe, CameraViewBox view);

// Renders this frame's point-light shadow maps when the 3D view is on: up to POINT_SHADOW_MAX_LIGHTS of the lights of the
// visible worlds (the nearest to the camera focus, with a hysteresis so two lights swapping rank do not flicker), each a
// cube of six depth views into one atlas (world/point_shadow.h), drawn by the colour pass's own caster routines culled to
// the light's reach. The colour pass then shadows a mapped light on every surface of its world (and skips its floor-only
// stencil shadow); a light without a map keeps today's look. Call it once per frame after UniverseRenderer3d_RenderSunShadow
// and BEFORE the world layer begins, as it draws into its own framebuffer. Any other frame (the 2D view, no lights in
// reach, a failed atlas) leaves no map in use.
void UniverseRenderer3d_RenderPointShadows(Universe *universe, CameraViewBox view);

// The 2D view's share of 3D worlds: their blocks and bodies, drawn through gfx3d.h over the 2D drawing of their ground
// (in the same projection as the 2D view, Camera_PixelProjection), so 3D worlds show in both views. Nothing when no
// visible world is 3D.
void UniverseRenderer3d_DrawBodies(Universe *universe);

#endif // WORLD_RENDERER3D_H
