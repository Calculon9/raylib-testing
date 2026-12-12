/**********************************************************************************************
 *
 * MESH ANIMATION SYSTEM MODULE
 *
 * Per-frame upkeep for MeshComponents: moves each playing clip on with its world's time (MeshComponent_Advance). The
 * poses themselves are worked out when the mesh is drawn (RenderMesh_Pose).
 *
 **********************************************************************************************/
#ifndef MESH_ANIMATION_SYSTEM_H
#define MESH_ANIMATION_SYSTEM_H
typedef struct World2d World2d;
// Advance the clip of every body of a 3D world that carries a playing mesh by delta_time seconds. Called once per
// frame the world runs, so a paused world's animations hold still (a debug step moves them by one step).
void MeshAnimationSystem_UpdateWorld3d(World2d *world, float delta_time);
#endif
