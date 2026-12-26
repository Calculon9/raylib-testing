/**********************************************************************************************
 *
 * MESH ANIMATION SYSTEM MODULE
 *
 * Per-frame upkeep for MeshComponents: moves each playing clip on with its world's time (MeshComponent_Advance), and
 * places the body's collision pieces that follow segments where their segments are posed. The drawn mesh works out its
 * own pose when it is drawn (RenderMesh_Pose), from the same clip and time.
 *
 **********************************************************************************************/
#ifndef MESH_ANIMATION_SYSTEM_H
#define MESH_ANIMATION_SYSTEM_H
typedef struct World World;
typedef struct World2d World2d;
typedef struct World3d World3d;
// Advance the clip of every body of a 3D world that carries a playing mesh by delta_time seconds. Called once per
// frame the world runs, so a paused world's animations hold still (a debug step moves them by one step).
void MeshAnimationSystem_UpdateWorld3d(World3d *world, float delta_time);
// Place the collision pieces that follow mesh segments (Body3dPiece.follows_segment) at their segments' current pose,
// for every body of a 3D world (Body3d.placements); a body with none is left at rest. Called every frame, running or
// paused, so a clip chosen or scrubbed while paused moves the pieces too. A sleeping body whose pieces moved is woken.
void MeshAnimationSystem_PlaceWorld3d(World3d *world);
#endif
