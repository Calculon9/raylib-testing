/**********************************************************************************************
 *
 * WORLD INTERNALS (kind-neutral)
 *
 * What the modules that work on any kind of world share beyond world.h: creation and release of the neutral part,
 * the tunnel and bounds, and the transforms between a world and the screen. The 2D engine's internals are in
 * world2d_internal.h, the 3D engine's in world3d_internal.h.
 *
 **********************************************************************************************/
#ifndef WORLD_INTERNAL_H
#define WORLD_INTERNAL_H

#include "world/world.h"

// World lifecycle internals
// Initialise the kind-neutral part of a new world of `kind` (grid, id, registry entry, ancestry, flags, container
// friction and restitution). `parent_world_id` is the hosting world (INVALID_ENTITY_ID or the root id for a root-level world); the root
// world itself always keeps INVALID_ENTITY_ID as its parent. Called by World2d_Create and World3d_Create.
bool World_InitCommon(World *out_world, WorldKind kind, GridSpace2d space_obj, float gravity, struct Universe *universe,
                      EntityId parent_world_id);
// Undo World_InitCommon when a later step of the container's creation fails (releases the world's id).
void World_ReleaseCommon(World *world);
// Release all allocations owned by a world, whatever its kind, and clear its state.
void World_Destroy(World *world);
void World_BindTunnel(World *world, Camera2d *camera);
void World_SetBounds(World *world, Vector2d min_bound, Vector2d max_bound);
void World_RefreshBoundsFromFrame(World *world);
Matrix3x3 ResolveWorldToPixelMatrix(const World *world, const Camera2d *universe_camera);

// The pixel-space column that raises a point of this world by one WORLD-LOCAL unit of height (the camera's
// Camera_GetHeightColumn scaled by this world's view scale: camera zoom times the world's local-to-root scale).
// Zero under a flat top-down camera. Pair it with the world-to-pixel matrix in DrawExtrudedWalls / MatrixRaise_3x3.
Vector3d ResolveWorldHeightColumn(const World *world, const Camera2d *universe_camera);
Matrix3x3 ResolvePixelToWorldMatrix(const World *world, const Camera2d *universe_camera);
// The root height of the horizontal plane a pointer on this world lies on: the world's z origin for a 3D world in the
// tilted 3D view (it is drawn raised there), else 0 (the ground). The one owner of "which plane is this world's pointer on".
float ResolveWorldFloorHeight(const World *world, const Camera2d *universe_camera);
// A screen pixel in the world's local coordinates. A raised 3D world (ResolveWorldFloorHeight != 0) is read where the
// screen ray meets its own floor plane, so the point is the one under the pointer as drawn; otherwise (and when the ray
// cannot meet the plane) it is the ground-plane inverse, exactly as before.
Vector2d ResolvePixelToWorldFrame(const World *active_world, Vector2d pixel_coords);
// The root-space (x, y) under a pixel on `world`'s own floor plane (ResolveWorldFloorHeight), falling back to the ground
// point. Dragging a world uses it so the world stays under the cursor at its own height.
Vector2d ResolvePixelToRootOnWorldPlane(const World *world, Vector2d pixel_coords);
// Resolve a click (world-local) to the closest 2D body in its grid cell, whatever the kind of the world: the entity (NULL
// in a 3D world, which holds none) and, through the optional out-params, the cell and its index (set for either kind).
// `log` (optional) receives a trace of the cell and its candidates. Defined in system/world_system.c.
Body2d *World_PickBody(World *active_world, Vector2d click_local_coords,
                            Cell **out_cell, int *out_cell_index,
                            char *log, size_t log_size, int *log_offset);

#endif // WORLD_INTERNAL_H
