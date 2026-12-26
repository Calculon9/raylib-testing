/**********************************************************************************************
 *
 * PROJECTILE SYSTEM MODULE
 *
 * Per-frame upkeep for projectiles: counts each projectile's lifetime down in seconds and consumes
 * it on expiry through the damage system's consume path (one despawn rule). Spawning lives in
 * combat/projectile.h.
 *
 **********************************************************************************************/
#ifndef PROJECTILE_SYSTEM_H
#define PROJECTILE_SYSTEM_H

typedef struct World World;
typedef struct World2d World2d;
typedef struct World3d World3d;

// Tick the lifetime_remaining of every projectile in a world by delta_time seconds and consume those that
// reach zero. Called once per World2d_Update step, so a paused world (which is not stepped) does not age.
void ProjectileSystem_Update(World2d *world, float delta_time);
// The same for the bodies of a 3D world (world/world3d.h), once per frame the world runs: an expired shot is removed
// (World3d_RemoveBody, after the walk). A 3D shot does not land (it bounces off the floor like any body).
void ProjectileSystem_UpdateWorld3d(World3d *world, float delta_time);

#endif