#ifndef LAUNCHER_COMPONENT_H
#define LAUNCHER_COMPONENT_H

#include <stdbool.h>
#include "combat/projectile.h"
#include "entities/entity_id.h"
#include "math/cvectors3d.h" // Vector3d (the muzzle offset)

// How a launcher chooses the direction of the next shot.
typedef enum LauncherAimMode
{
    LAUNCHER_AIM_LOCAL = 0, // Fixed angle from the shooter's local x axis (rotates with the body)
    LAUNCHER_AIM_CURSOR,    // From the shooter's anchor towards the mouse cursor, in the shooter's world
    LAUNCHER_AIM_TARGET,    // From the shooter's anchor towards the target entity's anchor
    LAUNCHER_AIM_MODE_COUNT
} LauncherAimMode;

// How the trigger works: what a pull of it asks of the launcher. The launcher decides, so an entity fires the same way
// whoever pulls the trigger, the editor's F key or play mode.
typedef enum LauncherFireMode
{
    LAUNCHER_FIRE_SINGLE = 0, // One shot per pull: held down, it fires once
    LAUNCHER_FIRE_AUTOMATIC,  // Repeats while the trigger is held, as often as the cooldown allows (at least
                              // LAUNCHER_AUTOMATIC_MIN_INTERVAL apart, so a cooldown of 0 does not fire every frame)
    LAUNCHER_FIRE_MODE_COUNT
} LauncherFireMode;
// The shortest time between shots of an AUTOMATIC launcher (seconds), whatever its cooldown: a shot per frame would
// overlap the one before it, and two shots that touch consume each other.
#define LAUNCHER_AUTOMATIC_MIN_INTERVAL 0.05f
// Default recoil factor: full physical recoil (momentum conserving).
#define LAUNCHER_DEFAULT_RECOIL_FACTOR 1.0f

// Default muzzle energy (joules). Chosen to reproduce the original fixed bolt speed exactly:
// E = 1/2 * m_bolt * v^2 = 0.5 * 0.01 kg * (8 m/s)^2 = 0.32 J, so sqrt(2E / m_bolt) = 8 m/s.
#define LAUNCHER_DEFAULT_MUZZLE_ENERGY 0.32f

// Highest launch elevation (radians, just under straight up, so a shot always travels along the ground).
#define LAUNCHER_MAX_ELEVATION 1.5f

// Held by entities that can fire projectiles. A shooter without one fires nothing.
typedef struct LauncherComponent
{
    LauncherAimMode aim_mode;      // Direction rule (default LOCAL)
    float aim_angle;               // Radians, counter-clockwise. LOCAL: angle from the local x axis. CURSOR/TARGET: offset from the aim line
    float muzzle_distance;         // World units from the anchor along the fire direction. <= 0 selects the automatic distance
    ProjectileType projectile_type; // Template fired (default BOLT)
    float cooldown;                // Seconds between shots; 0 = none
    float cooldown_remaining;      // Runtime seconds until the next shot is allowed (ticked by LauncherSystem_Update)
    float recoil_factor;           // Fraction [0, 1] of the physical reaction impulse applied to the shooter (1 = full, 0 = recoilless)
    float muzzle_energy;           // Joules (> 0, finite) given to each projectile: launch speed = sqrt(2 * muzzle_energy / projectile mass)
    EntityId target_id;            // TARGET mode: the entity aimed at (INVALID_ENTITY_ID = none)
    float elevation;               // Radians above the ground plane, 0 .. LAUNCHER_MAX_ELEVATION. 0 = a flat shot (as before); > 0 = an arcing shot
    float pitch_limit;             // 3D shooters: most the aim may tilt above or below the horizontal when it follows a pointer, a target or the body's axis (radians, 0 .. LAUNCHER_MAX_ELEVATION; 0 = flat). Elevation is added after it
    LauncherFireMode fire_mode;    // What a trigger pull asks for (default SINGLE)
    Vector3d muzzle_offset;        // Where shots leave from, relative to the shooter's position, in its own axes (turns with it). (0, 0, 0) = from the position itself. A 2D shooter uses x and y (its shots start at its own height)
} LauncherComponent;

typedef struct LauncherComponentParams
{
    LauncherAimMode aim_mode;
    float aim_angle;
    float muzzle_distance;
    ProjectileType projectile_type;
    float cooldown;
    float recoil_factor; // [0, 1]; use LAUNCHER_DEFAULT_RECOIL_FACTOR for full recoil (0 removes recoil)
    float muzzle_energy; // Joules, > 0 and finite; use LAUNCHER_DEFAULT_MUZZLE_ENERGY for the original bolt speed
    EntityId target_id;
    float elevation;     // Radians, 0 .. LAUNCHER_MAX_ELEVATION (0 = flat)
    float pitch_limit;   // Radians, 0 .. LAUNCHER_MAX_ELEVATION (the default LAUNCHER_MAX_ELEVATION aims freely)
    LauncherFireMode fire_mode; // Default SINGLE
    Vector3d muzzle_offset;     // Default (0, 0, 0)
} LauncherComponentParams;

// Return the single source of default launcher params (LOCAL aim, no offset, automatic muzzle, bolt,
// no cooldown, full recoil, default muzzle energy, no target). Used by COMP ADD and the prefab loader so they cannot drift.
LauncherComponentParams LauncherComponent_DefaultParams(void);

// Initialise a launcher from params (runtime cooldown starts at zero). Returns false when the params are invalid.
bool LauncherComponent_Initialise(LauncherComponent *component, const LauncherComponentParams *params);

// Return whether the component holds finite values, non-negative muzzle and cooldowns, a recoil factor in [0, 1], a positive muzzle energy, and a known mode and template.
bool LauncherComponent_IsValid(const LauncherComponent *component);

#endif
