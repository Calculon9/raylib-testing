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
#include "math/cvectors.h"
#include "math/coordinate_space.h"
#include "world/universe.h"

extern ColourRgba camera_marker_colour;

void InitUniverseSystem(void);
void SyncUniverseCameraToViewport(void);
bool SetUniverseCameraBasis(Basis2d basis);
InputRouteResult UpdateUniverseSystem(const InputFrame *input, InputRouteResult prior_result);
void UpdateUniverseInput(const InputFrame *input, bool cursor_in_game_viewport);
void DrawUniverse(void);

// Create a world; when `select` is true the new world replaces the selection (becoming the context world).
// Returns the new world's id, or INVALID_ENTITY_ID on failure.
EntityId CreateNewWorld(bool select);
// Create a world hosted in `parent_world_id` (INVALID_ENTITY_ID or the root id = root-level). For a non-root host the
// Spawn field is the origin in the parent's local lattice (rounded to whole cells). Refusals change nothing.
EntityId CreateNewWorldIn(bool select, EntityId parent_world_id);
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
int *GetNextWorldObjectCountPtr(void);

#endif
