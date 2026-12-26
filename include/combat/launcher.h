/**********************************************************************************************
 *
 * LAUNCHER MODULE
 *
 * Firing rules for entities that hold a LauncherComponent: the aim direction, the muzzle, the
 * cooldown gate and the physics of a shot (inherited velocity and recoil). The component data lives
 * in entities/launcher_component.h; the cooldown tick lives in system/entities/launcher_system.h.
 *
 **********************************************************************************************/
#ifndef LAUNCHER_H
#define LAUNCHER_H

#include "combat/projectile.h"
#include "entities/launcher_component.h"

typedef struct World World;
typedef struct World2d World2d;
typedef struct World3d World3d;

// Resolve the unit direction of the shooter's next shot (in the shooter's world space). The mode
// decides the base direction (LOCAL: the shooter's x axis; CURSOR: anchor towards cursor_world, when
// cursor_valid; TARGET: anchor towards the target's anchor) and aim_angle rotates it counter-clockwise.
// CURSOR with an invalid or coincident cursor, and TARGET with an invalid, dead, other-world, self or
// coincident target, fall back to LOCAL. Returns false only when no direction can be built.
bool Launcher_ResolveFireDirection(const World *world, const Newtonoid2d *shooter,
                                   const LauncherComponent *launcher,
                                   bool cursor_valid, Vector2d cursor_world, Vector2d *out_dir);

// Resolve a pointer position (UI pixels) for CURSOR aiming. *out_valid is true only when the pointer is
// inside the game viewport; *out_world is then the pointer in `world`'s local space (the space the
// shooter's anchor lives in), correct for nested worlds with their own transform.
void Launcher_ResolveCursor(const World *world, Vector2d pointer_pixel, bool *out_valid, Vector2d *out_world);

// Return the muzzle distance from the shooter's anchor: the launcher's own, or the automatic
// distance (half the body size plus a gap) when it is zero.
float Launcher_MuzzleDistance(const Newtonoid2d *shooter, const LauncherComponent *launcher);

// Fire the shooter's launcher once. Returns the projectile id, or INVALID_ENTITY_ID when nothing was
// fired (no launcher, cooling down, no direction, or the spawn failed). A shot starts the cooldown, adds
// the shooter's muzzle-point velocity to the projectile, launches it at sqrt(2 * muzzle_energy / mass) and
// recoils the shooter by the actual launch velocity (momentum conserved).
// `shooter` may be invalidated by the call (the world's object array can reallocate).
EntityId Launcher_Fire(World2d *world, Newtonoid2d *shooter, bool cursor_valid, Vector2d cursor_world);

// Fire the launcher of the 3D body `shooter_id` (world/world3d.h) once, by the same rules: the direction along the
// floor (LOCAL: the body's own x axis seen from above; CURSOR: towards `cursor_local`, a world-local floor point,
// when `cursor_valid`; TARGET: towards the target body or entity), turned by aim_angle about z and raised by the
// elevation, the launch speed from the muzzle energy, the shooter's own velocity added, recoil, cooldown. The shot is
// a sphere body as wide as the template's shape, carrying the template's DamageComponent and a ProjectileComponent
// owned by the shooter (so the shared damage rules apply), spawned just outside the shooter. Returns its id, or
// INVALID_ENTITY_ID when nothing was fired.
EntityId Launcher_FireBody3d(World3d *world, EntityId shooter_id, bool cursor_valid, Vector2d cursor_local);

#endif
