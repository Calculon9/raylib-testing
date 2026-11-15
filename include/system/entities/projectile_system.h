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

typedef struct World2d World2d;

// Tick the lifetime_remaining of every projectile in a world by delta_time seconds and consume those that
// reach zero. Called once per UpdateWorld step, so a paused world (which is not stepped) does not age.
void ProjectileSystem_Update(World2d *world, float delta_time);

#endif