/**********************************************************************************************
*
UNIVERSE SYSTEM MODULE
*
**********************************************************************************************/
#ifndef UNIVERSE_SYSTEM_H
#define UNIVERSE_SYSTEM_H

#include "common/common.h"
#include "input/drag_interaction.h"
#include "input/pointer_input.h"
#include "math/cvectors2d.h"
#include "math/coordinate_space.h"
#include "world/universe.h"

extern ColourRgba camera_marker_colour;

void InitUniverseSystem(void);
void SyncUniverseCameraToViewport(void);

// The controller that drives the universe camera (smoothed pan / zoom plus tilt, distance and yaw). The
// camera UI reads and edits the camera through it so its targets stay in step with the camera.
OrbitCameraController *GetUniverseOrbitCameraController(void);
bool SetUniverseCameraBasis(Basis2d basis);
// Scene-restore support: clear the world-drag id and pending game press; read and apply the camera's
// plain-value view state (focus, zoom, rotation, tilt, distance, focus height, far ratio and the 3D view flag). Set also
// syncs the controller targets.
void Universe_ResetTransientInput(void);
void UniverseSystem_GetCameraState(Camera2d *out);
void UniverseSystem_SetCameraState(const Camera2d *in);
// Carry the current press on as a drag of the 3D body body_id (it has just become one, from the 2D body the press was
// dragging): grabbed under window pixel `pixel`, or at its centre when the pointer's ray misses it.
void UniverseSystem_ContinueDragAsBody(EntityId body_id, Vector2d pixel);
InputRouteResult UpdateUniverseSystem(const InputFrame *input, InputRouteResult prior_result);
// The Blast tool's click at window pixel `pixel`: a blast (MatterSystem_Blast) where the pointer's ray first meets a 3D
// body, in that body's world (the ray's t names the same point in source and world-local space, World3d_PickBody), or
// else on the 2D body under the pointer, at its world's ground point under the pointer. A click on nothing does
// nothing. The blast is one undo step.
void UniverseSystem_BlastAtPixel(Vector2d pixel);
void UpdateUniverseInput(const InputFrame *input, bool cursor_in_game_viewport);
// Draw the universe and its worlds (inside the post-process scene, so render styles apply).
void DrawUniverse(void);
// Render the 3D view's sun shadow map (UniverseRenderer3d_RenderSunShadow). Called once per frame BEFORE the world layer
// begins (Gfx2d_BeginClip and PostFX_BeginScene), as it draws into its own framebuffer. Nothing in the 2D view.
void DrawUniverseShadows(void);
// Light the drawn universe with the worlds' AMBIENCE and the point lights while a drawn world is dark (UniverseRenderer_DrawLighting).
// Called between PostFX_EndDrawing and PostFX_EndScene, before the editor overlays, which stay unlit.
void DrawUniverseLighting(void);
// Whether this frame is lit (UniverseRenderer_LightingActive): PostFX_BeginScene's `lit`.
bool UniverseLightingActive(void);

// Draw the editor overlays on top of the drawn universe: selection highlights, the world drop ghost and the marquee.
// Called after the post-process scene, so they stay sharp at native resolution whatever the render style.
void DrawUniverseOverlays(void);

// Create a world; when `select` is true the new world replaces the selection (becoming the context world).
// Returns the new world's id, or INVALID_ENTITY_ID on failure.
EntityId CreateNewWorld(bool select);
// Create a world with a coordinate-space preset for this call only; returns its id or INVALID_ENTITY_ID.
EntityId CreateNewWorld_Preset(bool select, CoordinateSpacePreset preset);

// Enqueue a delete for each world id (order does not matter: ids resolve independently); returns the number enqueued.
int EnqueueDeleteWorlds(const EntityId *world_ids, int count);
int GetWorldCount(void);

Vector2d *GetNextWorldSpawnOriginPtr(void);
Vector2d *GetNextWorldResolutionPtr(void);
Vector2d *GetNextWorldBasisUPtr(void);
Vector2d *GetNextWorldBasisVPtr(void);
float *GetNextWorldGravityPtr(void);
float *GetNextWorldOriginZPtr(void); // A new 3D world's origin z (root height of its local z = 0)
float *GetNextWorldScaleZPtr(void);  // A new 3D world's z scale multiplier (clamped when the world is made)
Vector3d *GetNextWorldGravity3Ptr(void); // A new 3D world's gravity vector (x, y, z); z is signed (down is negative)
int *GetNextWorldBodyCountPtr(void);

#endif
