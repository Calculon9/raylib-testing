/**********************************************************************************************
 *
 * WORLD INTERNALS
 *
 **********************************************************************************************/
#ifndef WORLD_INTERNAL_H
#define WORLD_INTERNAL_H

#include "world/world.h"

// World lifecycle internals
// `parent_world_id` is the hosting world (INVALID_ENTITY_ID or the root id for a root-level world); the root world itself
// always keeps INVALID_ENTITY_ID as its parent.
bool World2d_Create(GridSpace2d space_obj, float gravity, struct Universe *universe, EntityId parent_world_id, World2d *out_world);
// Release all allocations owned by a world and clear its state.
void World2d_Destroy(World2d *world);
void World2d_BindTunnel(World2d *world, Camera2d *camera);
void World_SetBounds(World2d *world, Vector2d min_bound, Vector2d max_bound);
void World_RefreshBoundsFromFrame(World2d *world);
Matrix3x3 ResolveWorldToPixelMatrix(const World2d *world, const Camera2d *universe_camera);

// The pixel-space column that raises a point of this world by one WORLD-LOCAL unit of height (the camera's
// Camera_GetHeightColumn scaled by this world's view scale: camera zoom times the world's local-to-root scale).
// Zero under a flat top-down camera. Pair it with the world-to-pixel matrix in DrawExtrudedWalls / RaiseMatrix.
Vector3d ResolveWorldHeightColumn(const World2d *world, const Camera2d *universe_camera);
Matrix3x3 ResolvePixelToWorldMatrix(const World2d *world, const Camera2d *universe_camera);
// The root height of the horizontal plane a pointer on this world lies on: the world's z origin for a 3D world in the
// tilted 3D view (it is drawn raised there), else 0 (the ground). The one owner of "which plane is this world's pointer on".
float ResolveWorldFloorHeight(const World2d *world, const Camera2d *universe_camera);
// A screen pixel in the world's local coordinates. A raised 3D world (ResolveWorldFloorHeight != 0) is read where the
// screen ray meets its own floor plane, so the point is the one under the pointer as drawn; otherwise (and when the ray
// cannot meet the plane) it is the ground-plane inverse, exactly as before.
Vector2d ResolvePixelToWorldFrame(const World2d *active_world, Vector2d pixel_coords);
// The root-space (x, y) under a pixel on `world`'s own floor plane (ResolveWorldFloorHeight), falling back to the ground
// point. Dragging a world uses it so the world stays under the cursor at its own height.
Vector2d ResolvePixelToRootOnWorldPlane(const World2d *world, Vector2d pixel_coords);

// Entity storage and lookup helpers
// Release entity-owned nested surface data and entity arrays for a world.
void World2d_FreeBodies(World2d *world);
EntityId World2d_RegisterBody(World2d *world, Newtonoid2d *entity);
// Scene-restore add: no quiet wake, no absent-cell refusal (see world_entities.c).
EntityId World2d_AddBodyRestore(World2d *world, Newtonoid2d *object, EntityId parent_id);
void World2d_DeregisterBody(World2d *world, EntityId object_id);
void World2d_StickBody(World2d *world, Newtonoid2d *child, Newtonoid2d *parent);
void World2d_SetBodyFlag(World2d *world, EntityId object_id, int flag_to_update);
void World2d_ClearBodyFlag(World2d *world, EntityId object_id, int flag_to_update);
// The 2D body `entity_id` of `world`, or NULL when it is not one of that world's bodies (the 2D twin of World3d_GetBody).
Newtonoid2d *World2d_GetBody(World2d *world, EntityId entity_id);
Newtonoid2d *World2d_PickBody(World2d *active_world, Vector2d click_local_coords,
                                    Cell **out_cell, int *out_cell_index,
                                    char *log, size_t log_size, int *log_offset);

// Scheduled world command helpers
void ScheduleEntityFlagSet(LArray *scheduled_events, EntityId object_id, int flag_to_set, int initial_frame_delay, int interval_frames, int run_limit);
void ScheduleEntityFlagClear(LArray *scheduled_events, EntityId object_id, int flag_to_set, int initial_frame_delay, int interval_frames, int run_limit);
void ScheduleEntityDeletion(LArray *scheduled_events, EntityId object_id, int flag_to_set, int initial_frame_delay, int interval_frames, int run_limit);
void RunScheduledWorldCmds(LArray *scheduled_cmds, World2d *world);

// Physics / collision helpers
// Return whether an entity is eligible for broad-phase spatial-map occupancy.
bool EntityIsEligbleForSpatialMap(const Newtonoid2d *entity);
void World2d_PhysicsJob(void *context, int start, int end);
void MapEntityToASpace(Space2d *space, Newtonoid2d *object, Matrix2x2 snapped_aabb_box, CellOccupancy *occupancy);
void RemapEntityInASpace(Space2d *space, Newtonoid2d *object, Matrix2x2 previous_snapped_aabb_box, CellOccupancy *occupancy);
void RefreshWorldSpatialMap(World2d *world);
CollisionResult_SAT World2d_CheckCollisionSat(Newtonoid2d *a, Newtonoid2d *b);
bool World2d_CheckCollisionAabb(Newtonoid2d a, Newtonoid2d b);
// SAT proximity test: true if the shapes overlap or are within `margin` of touching (support-lost confirmation).
bool World2d_CheckAdjacencySat(Newtonoid2d *a, Newtonoid2d *b, float margin);
// Find the vertex with the minimum (or maximum) projection along an axis.
Vector2d FindDeepestVertex(Vector2d *vertices, size_t count, Vector2d axis, bool find_minimum);
// Longest physics step (seconds) any world simulates in one frame. Clamping prevents entities
// tunnelling through one-cell walls during slow frames, at the cost of slow motion (simulation
// time falls behind wall-clock time) during hitches.
#define MAX_PHYSICS_DELTA_TIME (1.0f / 30.0f)
// DETECT half of a pair: gates, SAT, sensor callback, projectile hit queue, collision marker, and one cached contact.
bool World2d_DetectPair(World2d *world, EntityId obj_id_a, EntityId obj_id_b, int cell_i, FlatMapInt *resolved_collisions, LArray *scheduled_world_cmds);
// Combined material coefficients (geometric mean, clamped); shared by the pair, container and solid-cell detectors.
float CalcCollisionRestitution(const Newtonoid2d *a, const Newtonoid2d *b);
float CalcCollisionFriction(const Newtonoid2d *a, const Newtonoid2d *b);

// Contact solver glue (world_contacts.c)
// Write one cached pair contact from a SAT result (canonical slot order, bodies gathered on first touch).
void World2d_EmitPairContact(World2d *world, Newtonoid2d *a, Newtonoid2d *b, const CollisionResult_SAT *result);
// Cache one static contact (container wall or solid cell) for an entity: normal points from the entity into the wall.
// aux = wall id (container) or cell index (solid cell). Material comes from the world's container body.
void World2d_EmitStaticContact(World2d *world, Newtonoid2d *entity, ContactKind kind, uint32_t aux, Vector2d normal_to_wall,
                       Vector2d contact_point, float depth);
// Centre of the deepest support face of an entity against a wall (inward = wall to legal region).
Vector2d StaticContactPoint(const Newtonoid2d *entity, const Vector2d *vertices, size_t count, Vector2d inward, float depth);
// DETECT the container walls for every eligible world-owned entity (static contacts, entity order).
void World2d_DetectContainerContacts(World2d *world);
// Centre-only safety net after the solve: move any escaped centre back inside the grid. No impulse.
void World2d_ClampBodiesToContainer(World2d *world);
// WAKE pass (between detection and the solve): sweeps the contact persistence set and wakes sleepers on
// impact, new contact, support lost and neighbour waking (world/sleep_wake.h), then detects the pairs of
// the bodies it woke that were carried instead of emitted. Runs every tick, also with no contacts.
void World2d_ResolveSleepWakes(World2d *world);
// SOLVE half of the frame: iterate the cached contacts and write the results back to the entities.
void World2d_SolveContacts(World2d *world, float dt);
// Physics step used by the solver: the same clamped delta as World2d_PhysicsJob.
float World2d_PhysicsDeltaTime(void);

#endif // WORLD_INTERNAL_H
