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

typedef struct World2d World2d;

// Tick the cooldown_remaining of every launcher in a world by delta_time seconds, clamping at zero.
// Called once per UpdateWorld step, so a paused world (which is not stepped) does not count down.
void LauncherSystem_Update(World2d *world, float delta_time);

#endif
