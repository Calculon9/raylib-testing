/**********************************************************************************************
 *
 * LAUNCHER SYSTEM MODULE
 *
 * Per-frame upkeep for LauncherComponents: ticks each launcher's cooldown countdown. The firing
 * rules themselves live in combat/launcher.h.
 *
 **********************************************************************************************/
#ifndef LAUNCHER_SYSTEM_H
#define LAUNCHER_SYSTEM_H

typedef struct World World;
typedef struct World2d World2d;
typedef struct World3d World3d;

// Tick the cooldown_remaining of every launcher in a world by delta_time seconds, clamping at zero.
// Called once per World2d_Update step, so a paused world (which is not stepped) does not count down.
void LauncherSystem_Update(World2d *world, float delta_time);
// The same for the bodies of a 3D world (world/world3d.h), once per frame the world runs.
void LauncherSystem_UpdateWorld3d(World3d *world, float delta_time);

#endif
