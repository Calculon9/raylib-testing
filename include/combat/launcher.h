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
#include "math/cvectors3d.h" // Ray3d (the pointer)
#include "entities/launcher_component.h"

typedef struct World World;
typedef struct World2d World2d;
typedef struct World3d World3d;
typedef struct Body3d Body3d;

// What the user is pointing at, as a RAY in the shooter's world space: the mouse cursor's ray in the editor, the view's
// own ray through the crosshair while playing (the cursor is captured then). A ray, not a point, so each shooter finds
// where it lands in its own terms: a 3D shooter's nearest hit (another body, a wall or block, the floor, else a far
// point), a 2D shooter's floor point, or the ray's heading when it never meets the floor. The same description serves
// 2D and 3D shooters, firing and the aim arrows. Invalid outside the game viewport, or without a play view.
typedef struct LauncherPointer
{
    bool valid;
    Ray3d ray; // World-local; the direction need not be unit length
} LauncherPointer;
// The mouse pointer in `world` (2D or 3D): the ray through the cursor, in the world's local space (correct for nested
// worlds with their own transform).
LauncherPointer Launcher_PointerAtPixel(const World *world, Vector2d pixel);
// Something other than the mouse cursor that aims the user's shots, for example play mode's view: it gives the ray in
// `world`'s local space, or false when it has none there. Registered with Launcher_SetPointerSource, so this module
// knows nothing of who is aiming.
typedef bool (*LauncherPointerSource)(const World *world, Ray3d *out_ray);
// Set (or with NULL, clear) the pointer source that replaces the mouse cursor, while its owner is in charge.
void Launcher_SetPointerSource(LauncherPointerSource source);
// The pointer the user aims with now, in `world`: the registered source's ray when there is one, else the mouse cursor's.
LauncherPointer Launcher_UserPointer(const World *world);
// Resolve the unit direction of the shooter's next shot (in the shooter's world space), in the plane. The mode
// decides the base direction (LOCAL: the shooter's x axis; CURSOR: anchor towards the pointer's floor point, or along
// its heading when it never meets the floor; TARGET: anchor towards the target's anchor) and aim_angle rotates it
// counter-clockwise. CURSOR with no pointer or a point on the anchor, and TARGET with an invalid, dead, other-world, self
// or coincident target, fall back to LOCAL. Returns false only when no direction can be built.
bool Launcher_ResolveFireDirection(const World *world, const Body2d *shooter,
                                   const LauncherComponent *launcher,
                                   LauncherPointer pointer, Vector2d *out_dir);

// Where a 2D shooter's shots start from: its anchor plus the launcher's muzzle offset (x and y, in the shooter's own
// axes, turning with it). The aim, the aim arrow and the spawn all start here.
Vector2d Launcher_MuzzleOrigin(const Body2d *shooter, const LauncherComponent *launcher);
// Where a 3D body's shots start from: its position plus the muzzle offset turned by its orientation.
Vector3d Launcher_MuzzleOriginBody3d(const Body3d *shooter, const LauncherComponent *launcher);
// Return the muzzle distance from the muzzle origin: the launcher's own, or the automatic
// distance (half the body size plus a gap) when it is zero.
float Launcher_MuzzleDistance(const Body2d *shooter, const LauncherComponent *launcher);

// Fire the shooter's launcher once. Returns the projectile id, or INVALID_ENTITY_ID when nothing was
// fired (no launcher, cooling down, no direction, or the spawn failed). A shot starts the cooldown, adds
// the shooter's muzzle-point velocity to the projectile, launches it at sqrt(2 * muzzle_energy / mass) and
// recoils the shooter by the actual launch velocity (momentum conserved).
// `shooter` may be invalidated by the call (the world's object array can reallocate).
EntityId Launcher_Fire(World2d *world, Body2d *shooter, LauncherPointer pointer);


// The unit 3D direction of a 3D body's next shot, in its world. The base is the body's own x axis (LOCAL, and every
// fallback), the point the pointer ray aims at (CURSOR: the nearest body other than the shooter, wall or block, or
// floor the ray meets, else a far point along it) or the target body's centre (TARGET), so it can point up or down. Its
// pitch is limited to the launcher's pitch_limit, aim_angle turns its heading about z, and elevation is added to the
// pitch. Firing uses it, so an aim indicator drawn from it always matches the shot. False for no world, shooter or
// launcher.
bool Launcher_ResolveFireDirectionBody3d(const World3d *world, const Body3d *shooter, const LauncherComponent *launcher,
                                         LauncherPointer pointer, Vector3d *out_dir);
// The muzzle distance of a 3D body's shot from its position: the launcher's own, or just outside the body.
float Launcher_MuzzleDistanceBody3d(const Body3d *shooter, const LauncherComponent *launcher);
// Fire the launcher of the 3D body `shooter_id` (world/world3d.h) once, by the same rules: the direction of
// Launcher_ResolveFireDirectionBody3d (in full 3D), the launch speed from the muzzle energy, the shooter's own velocity
// added, recoil, cooldown. The shot is
// a sphere body as wide as the template's shape, carrying the template's DamageComponent and a ProjectileComponent
// owned by the shooter (so the shared damage rules apply), spawned just outside the shooter. Returns its id, or
// INVALID_ENTITY_ID when nothing was fired.
EntityId Launcher_FireBody3d(World3d *world, EntityId shooter_id, LauncherPointer pointer);
// The state of whatever pulls the trigger this frame: it was pressed this frame (the pull), and it is held down. The
// launcher's fire mode decides which of them asks for a shot (LauncherFireMode), so every caller passes the plain state.
typedef struct LauncherTrigger
{
    bool pressed;
    bool held;
} LauncherTrigger;
// What firing an entity came to: it is not a shooter (no launcher, a projectile, not alive, or not found), it is one
// that the trigger state did not ask for a shot (a SINGLE launcher with the trigger held, not pulled), it was asked but
// did not fire (cooling down, no aim direction, the spawn failed), or it fired.
typedef enum LauncherFireResult
{
    LAUNCHER_FIRE_NOT_A_SHOOTER = 0,
    LAUNCHER_FIRE_IDLE,
    LAUNCHER_FIRE_REFUSED,
    LAUNCHER_FIRE_FIRED
} LauncherFireResult;
// Fire the launcher of entity `shooter_id`, a 3D body or a 2D entity of any world, aimed with the user's pointer in its
// own world (Launcher_UserPointer), when `trigger` asks for a shot under its fire mode. The one entry point for firing:
// the editor's F key and play mode both call it, so a launcher behaves the same in either.
LauncherFireResult Launcher_FireEntity(EntityId shooter_id, LauncherTrigger trigger);

#endif
