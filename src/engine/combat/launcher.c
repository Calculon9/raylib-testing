/**********************************************************************************************
 *
 * LAUNCHER MODULE
 *
 **********************************************************************************************/
#include <math.h>

#include "combat/launcher.h"
#include "common/common.h"
#include "entities/entity_registry.h"
#include "system/viewport_system.h"
#include "world/universe.h"
#include "world/world.h"
#include "world/world_internal.h"

#define LAUNCHER_DIRECTION_EPSILON 0.0001f // Smallest vector length treated as a direction

// Rotate a vector counter-clockwise by `radians`: base * cos(a) + perp(base) * sin(a), where
// perp(x, y) = (-y, x). cvectors has no rotate helper, so the identity is spelled out here.
static Vector2d Launcher_RotateVector(Vector2d base, float radians)
{
    Vector2d perpendicular = {-base.y, base.x};
    return VectorSum_2d(VectorScale_2d(base, cosf(radians)), VectorScale_2d(perpendicular, sinf(radians)));
}

// The shooter's own forward direction: its local x axis. The basis is rebuilt from `rotation` by
// SyncNewtonoidRotation, so it is unit length; a body whose basis was never synced (zero axis) falls
// back to the direction of its rotation angle instead.
static Vector2d Launcher_LocalForward(const Newtonoid2d *shooter)
{
    Vector2d forward = VectorNormalize_2d(shooter->local_axis_x);
    if (VectorMagnitude_2d(forward) <= LAUNCHER_DIRECTION_EPSILON)
    {
        forward = VectorComponents_2d(1.0f, shooter->rotation);
    }
    return forward;
}

// Resolve the pointer into the shooter's world for CURSOR aiming (see launcher.h).
void Launcher_ResolveCursor(const World2d *world, Vector2d pointer_pixel, bool *out_valid, Vector2d *out_world)
{
    // Only a pointer inside the game viewport counts: outside it the pointer is over UI chrome.
    bool valid = world && ViewportRegion_ContainsPixel(&game_viewport, pointer_pixel);
    *out_valid = valid;
    *out_world = valid ? ResolvePixelToWorldFrame(world, pointer_pixel) : ZERO_VECTOR_2D;
}

// Return the launcher's target when it is a valid aim point (see launcher.h), else NULL.
static const Newtonoid2d *Launcher_ResolveTarget(const World2d *world, const Newtonoid2d *shooter,
                                                  const LauncherComponent *launcher)
{
    if (!world || !world->universe || launcher->target_id == INVALID_ENTITY_ID ||
        launcher->target_id == shooter->id)
    {
        return NULL;
    }

    // Universe_GetEntityByID goes through the generation-checked registry, so a stale or recycled id
    // resolves to NULL rather than to a different entity.
    const Newtonoid2d *target = Universe_GetEntityByID(world->universe, launcher->target_id, NULL);
    if (!target || !(target->status_flags & ENTITY_STATUS_FLAG_ALIVE) ||
        !Universe_IsEntityOwnedByWorld(world->universe, world, target))
    {
        return NULL;
    }
    return target;
}

// Resolve the unit direction of the shooter's next shot (see launcher.h for the rules).
bool Launcher_ResolveFireDirection(const World2d *world, const Newtonoid2d *shooter,
                                   const LauncherComponent *launcher,
                                   bool cursor_valid, Vector2d cursor_world, Vector2d *out_dir)
{
    if (!shooter || !launcher || !out_dir)
    {
        return false;
    }

    // The base direction. LOCAL (and every fallback) is the shooter's own forward axis.
    Vector2d base = Launcher_LocalForward(shooter);
    if (launcher->aim_mode == LAUNCHER_AIM_CURSOR && cursor_valid)
    {
        // From the anchor towards the cursor. A cursor on the anchor has no direction: keep LOCAL.
        Vector2d to_cursor = VectorNormalize_2d(VectorDiff_2d(cursor_world, shooter->anchor_position));
        if (VectorMagnitude_2d(to_cursor) > LAUNCHER_DIRECTION_EPSILON)
        {
            base = to_cursor;
        }
    }
    else if (launcher->aim_mode == LAUNCHER_AIM_TARGET)
    {
        // From the anchor towards the target's anchor. The target must resolve by its generation-checked
        // id, be alive, live in the shooter's world (its anchor is in that world's local space) and not
        // be the shooter. Anything else, or a coincident target, keeps LOCAL.
        const Newtonoid2d *target = Launcher_ResolveTarget(world, shooter, launcher);
        if (target)
        {
            Vector2d to_target = VectorNormalize_2d(VectorDiff_2d(target->anchor_position, shooter->anchor_position));
            if (VectorMagnitude_2d(to_target) > LAUNCHER_DIRECTION_EPSILON)
            {
                base = to_target;
            }
        }
    }

    // aim_angle is one additive rotation applied after the base direction in every mode.
    Vector2d direction = VectorNormalize_2d(Launcher_RotateVector(base, launcher->aim_angle));
    if (VectorMagnitude_2d(direction) <= LAUNCHER_DIRECTION_EPSILON)
    {
        return false;
    }

    *out_dir = direction;
    return true;
}

// Return the muzzle distance from the shooter's anchor (see launcher.h).
float Launcher_MuzzleDistance(const Newtonoid2d *shooter, const LauncherComponent *launcher)
{
    if (launcher && launcher->muzzle_distance > 0.0f)
    {
        return launcher->muzzle_distance;
    }
    return Projectile_DefaultMuzzleDistance(shooter);
}

// Apply the recoil of a shot to the shooter:
// delta_v = -recoil_factor * (m_projectile / m_shooter) * launch_velocity.
// With a factor of 1 this is the impulse that conserves linear momentum (the projectile's momentum
// relative to the shooter is m_projectile * launch_velocity). A factor below 1 models venting or
// absorption (a recoilless rifle takes the remaining momentum away with the exhaust); 0 means none.
// A zero factor, a static (zero-mass) or a position-locked shooter takes no recoil and is not woken.
// Otherwise a sleeping shooter is woken first (the loud wake that also releases what rests on it), so
// the new velocity is not swallowed by the sleep state. Momentum is kept in step with the velocity.
// There is no angular recoil: the muzzle lies on the aim line through the anchor, so the force has
// no lever arm about the anchor and produces no torque.
static void Launcher_ApplyRecoil(EntityId shooter_id, float recoil_factor, float projectile_mass, Vector2d launch_velocity)
{
    // Recoilless: skip everything, including the wake, so a sleeper stays asleep.
    if (recoil_factor == 0.0f)
    {
        return;
    }

    // Re-fetch: spawning the projectile may have reallocated the world's object array.
    Newtonoid2d *shooter = EntityRegistry_GetEntity(shooter_id);
    if (!shooter || shooter->mass <= 0.0f || (shooter->constraints & (ENTITY_CONSTRAINT_PINNED | ENTITY_CONSTRAINT_STATIC)))
    {
        return;
    }

    WakeUp(shooter);
    Vector2d velocity_change = VectorScale_2d(launch_velocity, -recoil_factor * projectile_mass / shooter->mass);
    shooter->velocity = VectorSum_2d(shooter->velocity, velocity_change);
    shooter->momentum = VectorScale_2d(shooter->velocity, shooter->mass);
}

// Fire the shooter's launcher once (see launcher.h). Launch speed comes from the launcher's muzzle energy;
// recoil uses the actual launch velocity, so momentum stays conserved at any energy.
EntityId Launcher_Fire(World2d *world, Newtonoid2d *shooter, bool cursor_valid, Vector2d cursor_world)
{
    if (!world || !shooter)
    {
        return INVALID_ENTITY_ID;
    }

    // A launcher is required to fire. The key press edge makes this at most one line per press, and
    // the log call site is rate limited as well.
    const EntityId shooter_id = shooter->id;
    const LauncherComponent *launcher = EntityRegistry_GetLauncher(shooter_id);
    if (!launcher)
    {
        LOG_INFO("Selected entity has no Launcher; add one in COMP to fire.\n");
        return INVALID_ENTITY_ID;
    }
    if (launcher->cooldown_remaining > 0.0f)
    {
        return INVALID_ENTITY_ID;
    }

    Vector2d direction;
    if (!Launcher_ResolveFireDirection(world, shooter, launcher, cursor_valid, cursor_world, &direction))
    {
        LOG_WARN("Cannot fire from entity %d without an aim direction.\n", shooter_id);
        return INVALID_ENTITY_ID;
    }

    // An unknown template falls back to the bolt rather than silently not firing.
    ProjectileType type = launcher->projectile_type;
    const ProjectileDefinition *definition = Projectile_GetDefinition(type);
    if (!definition)
    {
        LOG_WARN("Launcher on entity %d has an invalid template %d; firing a bolt.\n", shooter_id, type);
        type = PROJECTILE_TEMPLATE_BOLT;
        definition = Projectile_GetDefinition(type);
    }

    // Fixed-energy launch: speed = sqrt(2E / m) from E = 1/2 m v^2, so a heavier template leaves slower
    // for the same energy. A template without a positive mass (or an invalid energy) cannot be fired.
    const float launch_speed = Projectile_LaunchSpeed(definition, launcher->muzzle_energy);
    if (launch_speed <= 0.0f)
    {
        LOG_WARN("Cannot fire from entity %d: template %d has no valid launch speed (mass %.4f, energy %.4f).\n",
                 shooter_id, type, definition->mass, launcher->muzzle_energy);
        return INVALID_ENTITY_ID;
    }

    // Real-world launch velocity: the shooter's velocity at the muzzle point plus the launch velocity
    // (direction * launch_speed). v_point = v_shooter + omega x r, with r the muzzle offset from the anchor (the
    // centre the physics rotates about); CalcVelocityAtPoint evaluates (-omega * r.y, omega * r.x).
    float muzzle_distance = Launcher_MuzzleDistance(shooter, launcher);
    Vector2d muzzle_offset = VectorScale_2d(direction, muzzle_distance);
    Vector2d inherited_velocity = CalcVelocityAtPoint(shooter, muzzle_offset);
    // Elevation splits the launch speed into a part along the ground and a part straight up (vz), so the same energy
    // gives a flat shot at 0 and an arc at 45 degrees. Recoil follows the ground part: the shooter cannot move up.
    const float ground_speed = launch_speed * cosf(launcher->elevation);
    const float vertical_speed = launch_speed * sinf(launcher->elevation);
    Vector2d launch_velocity = VectorScale_2d(direction, ground_speed);
    // Copy now: `launcher` may be stale after the spawn.
    const float recoil_factor = launcher->recoil_factor;

    EntityId projectile_id = Projectile_FireAlong(world, shooter, type, direction, ground_speed, muzzle_distance,
                                                  inherited_velocity, vertical_speed);
    if (projectile_id == INVALID_ENTITY_ID)
    {
        return INVALID_ENTITY_ID;
    }

    // `shooter` is stale from here (the object array may have reallocated): use the id only.
    Launcher_ApplyRecoil(shooter_id, recoil_factor, definition->mass, launch_velocity);

    // Start the cooldown on a successful shot only. The Launcher store is untouched by the spawn, but
    // re-fetch anyway so this stays correct if that ever changes.
    LauncherComponent *fired_launcher = EntityRegistry_GetLauncher(shooter_id);
    if (fired_launcher)
    {
        fired_launcher->cooldown_remaining = fired_launcher->cooldown;
    }
    return projectile_id;
}
