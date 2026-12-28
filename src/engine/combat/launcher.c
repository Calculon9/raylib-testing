/**********************************************************************************************
 *
 * LAUNCHER MODULE
 *
 **********************************************************************************************/
#include <math.h>
#include "raylib.h" // GetMouseX / GetMouseY (the pointer a shot is aimed with)

#include "combat/launcher.h"
#include "common/common.h"
#include "entities/entity_registry.h"
#include "system/viewport_system.h"
#include "world/world2d.h"
#include "world/universe.h"
#include "world/world.h"
#include "world/world2d_internal.h"
#include "world/world3d.h" // Launcher_FireBody3d: 3D bodies
#include "camera/camera.h" // Camera_ScreenRay (the pointer's floor point for 3D aiming)

#define LAUNCHER_DIRECTION_EPSILON 0.0001f // Smallest vector length treated as a direction

// Rotate a vector counter-clockwise by `radians`: base * cos(a) + perp(base) * sin(a), where
// perp(x, y) = (-y, x). cvectors has no rotate helper, so the identity is spelled out here.
static Vector2d Launcher_RotateVector(Vector2d base, float radians)
{
    Vector2d perpendicular = {-base.y, base.x};
    return VectorSum_2d(VectorScale_2d(base, cosf(radians)), VectorScale_2d(perpendicular, sinf(radians)));
}

// The shooter's own forward direction: its local x axis. The basis is rebuilt from `rotation` by
// Body2d_SyncRotation, so it is unit length; a body whose basis was never synced (zero axis) falls
// back to the direction of its rotation angle instead.
static Vector2d Launcher_LocalForward(const Body2d *shooter)
{
    Vector2d forward = VectorNormalize_2d(shooter->local_axis_x);
    if (VectorMagnitude_2d(forward) <= LAUNCHER_DIRECTION_EPSILON)
    {
        forward = VectorComponents_2d(1.0f, shooter->rotation);
    }
    return forward;
}

// The planar direction a pointer ray gives a 2D shooter from `from`: towards the point where the ray meets the floor
// (the cursor, or a view looking down), else the ray's own horizontal direction (a view looking level). False for no
// pointer, or a floor point on `from` (which has no direction): the caller keeps its own rule then.
static bool Launcher_PointerDirection(LauncherPointer pointer, Vector2d from, Vector2d *out_dir)
{
    if (!pointer.valid)
    {
        return false;
    }
    Vector2d direction = {pointer.ray.direction.x, pointer.ray.direction.y};
    if (pointer.ray.direction.z < -LAUNCHER_DIRECTION_EPSILON)
    {
        const float t = -pointer.ray.origin.z / pointer.ray.direction.z;
        if (t >= 0.0f)
        {
            const Vector2d floor_point = {pointer.ray.origin.x + (pointer.ray.direction.x * t),
                                          pointer.ray.origin.y + (pointer.ray.direction.y * t)};
            direction = VectorDiff_2d(floor_point, from);
        }
    }
    direction = VectorNormalize_2d(direction);
    if (VectorMagnitude_2d(direction) <= LAUNCHER_DIRECTION_EPSILON)
    {
        return false;
    }
    *out_dir = direction;
    return true;
}
// Return the launcher's target when it is a valid aim point (see launcher.h), else NULL.
static const Body2d *Launcher_ResolveTarget(const World *world, const Body2d *shooter,
                                                  const LauncherComponent *launcher)
{
    if (!world || !world->universe || launcher->target_id == INVALID_ENTITY_ID ||
        launcher->target_id == shooter->id)
    {
        return NULL;
    }

    // Universe_GetBody2d goes through the generation-checked registry, so a stale or recycled id
    // resolves to NULL rather than to a different entity.
    const Body2d *target = Universe_GetBody2d(world->universe, launcher->target_id, NULL);
    if (!target || !(target->status_flags & ENTITY_STATUS_FLAG_ALIVE) ||
        !Universe_IsEntityOwnedByWorld(world->universe, world, target))
    {
        return NULL;
    }
    return target;
}

Vector2d Launcher_MuzzleOrigin(const Body2d *shooter, const LauncherComponent *launcher)
{
    // The offset's x and y in the shooter's own axes (they turn with it); its z has no meaning for a 2D shooter.
    return VectorSum_2d(shooter->anchor_position,
                        VectorSum_2d(VectorScale_2d(shooter->local_axis_x, launcher->muzzle_offset.x),
                                     VectorScale_2d(shooter->local_axis_y, launcher->muzzle_offset.y)));
}
// Resolve the unit direction of the shooter's next shot (see launcher.h for the rules).
bool Launcher_ResolveFireDirection(const World *world, const Body2d *shooter,
                                   const LauncherComponent *launcher,
                                   LauncherPointer pointer, Vector2d *out_dir)
{
    if (!shooter || !launcher || !out_dir)
    {
        return false;
    }

    // The base direction. LOCAL (and every fallback) is the shooter's own forward axis.
    Vector2d base = Launcher_LocalForward(shooter);
    const Vector2d origin = Launcher_MuzzleOrigin(shooter, launcher); // Where the shot starts: the aim is taken from it
    Vector2d pointed;
    if (launcher->aim_mode == LAUNCHER_AIM_CURSOR && Launcher_PointerDirection(pointer, origin, &pointed))
    {
        base = pointed; // Towards the pointer (a pointer on the origin has no direction: LOCAL stays)
    }
    else if (launcher->aim_mode == LAUNCHER_AIM_TARGET)
    {
        // From the anchor towards the target's anchor. The target must resolve by its generation-checked
        // id, be alive, live in the shooter's world (its anchor is in that world's local space) and not
        // be the shooter. Anything else, or a coincident target, keeps LOCAL.
        const Body2d *target = Launcher_ResolveTarget(world, shooter, launcher);
        if (target)
        {
            Vector2d to_target = VectorNormalize_2d(VectorDiff_2d(target->anchor_position, origin));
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
float Launcher_MuzzleDistance(const Body2d *shooter, const LauncherComponent *launcher)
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
    Body2d *shooter = EntityRegistry_GetEntity(shooter_id);
    if (!shooter || shooter->mass <= 0.0f || (shooter->constraints & (ENTITY_CONSTRAINT_PINNED | ENTITY_CONSTRAINT_STATIC)))
    {
        return;
    }

    Body2d_Wake(shooter);
    Vector2d velocity_change = VectorScale_2d(launch_velocity, -recoil_factor * projectile_mass / shooter->mass);
    shooter->velocity = VectorSum_2d(shooter->velocity, velocity_change);
    shooter->momentum = VectorScale_2d(shooter->velocity, shooter->mass);
}

// The wait a shot starts: the launcher's cooldown, but for an AUTOMATIC launcher at least LAUNCHER_AUTOMATIC_MIN_INTERVAL,
// so holding the trigger with a cooldown of 0 does not fire every frame into the shot before it.
static float Launcher_CooldownAfterShot(const LauncherComponent *launcher)
{
    return (launcher->fire_mode == LAUNCHER_FIRE_AUTOMATIC) ? fmaxf(launcher->cooldown, LAUNCHER_AUTOMATIC_MIN_INTERVAL)
                                                            : launcher->cooldown;
}
// Fire the shooter's launcher once (see launcher.h). Launch speed comes from the launcher's muzzle energy;
// recoil uses the actual launch velocity, so momentum stays conserved at any energy.
EntityId Launcher_Fire(World2d *world, Body2d *shooter, LauncherPointer pointer)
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
    if (!Launcher_ResolveFireDirection(&world->base, shooter, launcher, pointer, &direction))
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
    // centre the physics rotates about); Body2d_VelocityAtPoint evaluates (-omega * r.y, omega * r.x).
    float muzzle_distance = Launcher_MuzzleDistance(shooter, launcher);
    const Vector2d origin = Launcher_MuzzleOrigin(shooter, launcher);
    // r: from the anchor to the muzzle point (the origin's own offset, then along the aim).
    Vector2d muzzle_reach = VectorSum_2d(VectorDiff_2d(origin, shooter->anchor_position),
                                         VectorScale_2d(direction, muzzle_distance));
    Vector2d inherited_velocity = Body2d_VelocityAtPoint(shooter, muzzle_reach);
    // Elevation splits the launch speed into a part along the ground and a part straight up (vz), so the same energy
    // gives a flat shot at 0 and an arc at 45 degrees. Recoil follows the ground part: the shooter cannot move up.
    const float ground_speed = launch_speed * cosf(launcher->elevation);
    const float vertical_speed = launch_speed * sinf(launcher->elevation);
    Vector2d launch_velocity = VectorScale_2d(direction, ground_speed);
    // Copy now: `launcher` may be stale after the spawn.
    const float recoil_factor = launcher->recoil_factor;

    EntityId projectile_id = Projectile_FireAlong(world, shooter, type, origin, direction, ground_speed, muzzle_distance,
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
        fired_launcher->cooldown_remaining = Launcher_CooldownAfterShot(fired_launcher);
    }
    return projectile_id;
}

Vector3d Launcher_MuzzleOriginBody3d(const Body3d *shooter, const LauncherComponent *launcher)
{
    // The offset is in the body's own axes, so it turns with the body.
    return VectorSum_3d(shooter->position, Quaternion_RotateVector(shooter->orientation, launcher->muzzle_offset));
}
// How far (world units) an aim ray reaches when it meets nothing: its end is then the point the shot is aimed at.
#define LAUNCHER_AIM_RANGE 200.0f
// The point a 3D shooter's pointer ray aims at: the nearest thing the ray meets (another body, the world's walls and blocks,
// or the floor), else a far point along it. The shooter's own body is passed through, so a cursor over it, or a third
// person camera looking past it, aims beyond it. False for a ray with no direction.
static bool Launcher_AimPoint3d(const World3d *world, int skip_index, Ray3d ray, Vector3d *out_point)
{
    const float length = VectorMagnitude_3d(ray.direction);
    if (!(length > LAUNCHER_DIRECTION_EPSILON))
    {
        return false;
    }
    ray.direction = VectorScale_3d(ray.direction, 1.0f / length); // Unit, so t is in the world's own units
    float nearest = LAUNCHER_AIM_RANGE;
    float t = 0.0f;
    if (World3d_RayCastExcept(world, ray, ENTITY_STATUS_FLAG_ALIVE, skip_index, &t) >= 0)
    {
        nearest = fminf(nearest, t);
    }
    if (World3d_RayCastStatic(world, ray, nearest, &t))
    {
        nearest = fminf(nearest, t);
    }
    if (ray.direction.z < -LAUNCHER_DIRECTION_EPSILON) // The floor, z = 0, when the ray runs down towards it
    {
        t = -ray.origin.z / ray.direction.z;
        if (t >= 0.0f)
        {
            nearest = fminf(nearest, t);
        }
    }
    *out_point = VectorSum_3d(ray.origin, VectorScale_3d(ray.direction, nearest));
    return true;
}
// The unit direction a 3D body's next shot takes before aim_angle, pitch limit and elevation, in the world's space:
// LOCAL (and every fallback) is the body's own x axis; CURSOR is from its centre towards the pointer's aim point; TARGET
// towards the target body's centre.
static Vector3d Launcher_Body3dBaseDirection(const World3d *world, const Body3d *shooter, const LauncherComponent *launcher,
                                             LauncherPointer pointer)
{
    Vector3d base = VectorNormalize_3d(Quaternion_RotateVector(shooter->orientation, (Vector3d){1.0f, 0.0f, 0.0f}));
    Vector3d aim_point;
    bool aimed = false;
    if (launcher->aim_mode == LAUNCHER_AIM_CURSOR && pointer.valid)
    {
        const int index = (int)(shooter - World3d_Bodies(world)); // The shooter is one of the world's own bodies
        aimed = Launcher_AimPoint3d(world, index, pointer.ray, &aim_point);
    }
    else if (launcher->aim_mode == LAUNCHER_AIM_TARGET && launcher->target_id != shooter->id)
    {
        // The target: a 3D body of the same world, by its generation-checked id.
        World3d *target_world = NULL;
        const Body3d *target = World3d_GetBody(launcher->target_id, &target_world);
        aimed = target && target_world == world;
        aim_point = aimed ? target->position : ZERO_VECTOR_3D;
    }
    if (aimed)
    {
        const Vector3d towards = VectorDiff_3d(aim_point, Launcher_MuzzleOriginBody3d(shooter, launcher));
        if (VectorMagnitude_3d(towards) > LAUNCHER_DIRECTION_EPSILON)
        {
            base = VectorNormalize_3d(towards);
        }
    }
    return base;
}
// The mouse pointer in `world` (either kind): the ray through the cursor, taken into the world's local space (correct for
// nested worlds with their own transform), or invalid outside the game viewport (over UI chrome).
LauncherPointer Launcher_PointerAtPixel(const World *world, Vector2d pixel)
{
    LauncherPointer pointer = {.valid = false};
    if (world && ViewportRegion_ContainsPixel(&game_viewport, pixel))
    {
        pointer.valid = World_RayToLocal(
            world, Camera_ScreenRay(&G_Universe.camera, pixel, game_viewport.tunnel.dest_to_source_mtx), &pointer.ray);
    }
    return pointer;
}
static LauncherPointerSource s_pointer_source = NULL; // Replaces the mouse cursor while set (play mode's view)
void Launcher_SetPointerSource(LauncherPointerSource source)
{
    s_pointer_source = source;
}
LauncherPointer Launcher_UserPointer(const World *world)
{
    // A registered source (the view, while playing: the cursor is captured and means nothing) gives the ray itself.
    if (s_pointer_source)
    {
        LauncherPointer pointer = {.valid = false};
        pointer.valid = s_pointer_source(world, &pointer.ray);
        return pointer;
    }
    return Launcher_PointerAtPixel(world, (Vector2d){(float)GetMouseX(), (float)GetMouseY()});
}
// The 3D direction of a 3D body's next shot (see launcher.h).
bool Launcher_ResolveFireDirectionBody3d(const World3d *world, const Body3d *shooter, const LauncherComponent *launcher,
                                         LauncherPointer pointer, Vector3d *out_dir)
{
    if (!world || !shooter || !launcher || !out_dir)
    {
        return false;
    }
    const Vector3d base = Launcher_Body3dBaseDirection(world, shooter, launcher, pointer);
    // The aim's heading (about z) and its pitch above the horizontal. Straight up or down has no heading: take +x.
    const float horizontal = sqrtf((base.x * base.x) + (base.y * base.y));
    Vector2d heading = (horizontal > LAUNCHER_DIRECTION_EPSILON) ? (Vector2d){base.x / horizontal, base.y / horizontal}
                                                                 : (Vector2d){1.0f, 0.0f};
    // The pitch limit bounds how far the aim may tilt; aim_angle then turns the heading and elevation raises the shot,
    // both additive in every mode (elevation after the limit, so a flat-aimed launcher can still arc).
    const float limit = launcher->pitch_limit;
    const float pitch = fminf(fmaxf(atan2f(base.z, horizontal), -limit), limit);
    heading = VectorNormalize_2d(Launcher_RotateVector(heading, launcher->aim_angle));
    const float shot_pitch = fminf(fmaxf(pitch + launcher->elevation, -LAUNCHER_MAX_ELEVATION), LAUNCHER_MAX_ELEVATION);
    *out_dir = (Vector3d){heading.x * cosf(shot_pitch), heading.y * cosf(shot_pitch), sinf(shot_pitch)};
    return true;
}
// The radius of a 3D shot: as wide as the template's shape, never thinner than a small floor.
static float Launcher_ShotRadius3d(const ProjectileDefinition *definition)
{
    const Body2dPrimitiveParams *shape = &definition->primitive_params;
    return fmaxf(fmaxf(0.5f * fmaxf(shape->dimensions.x, shape->dimensions.y), shape->radius), 0.03f);
}
// The muzzle distance of a 3D body: the launcher's own, or just outside the body for a shot of `shot_radius`.
static float Launcher_Muzzle3d(const Body3d *shooter, const LauncherComponent *launcher, float shot_radius)
{
    return (launcher->muzzle_distance > 0.0f) ? launcher->muzzle_distance
                                              : Body3d_BoundingRadius(shooter) + shot_radius + 0.05f;
}
// The muzzle distance of a 3D body (see launcher.h); an unknown template falls back to the bolt, as firing does.
float Launcher_MuzzleDistanceBody3d(const Body3d *shooter, const LauncherComponent *launcher)
{
    const ProjectileDefinition *definition = Projectile_GetDefinition(launcher->projectile_type);
    if (!definition)
    {
        definition = Projectile_GetDefinition(PROJECTILE_TEMPLATE_BOLT);
    }
    return Launcher_Muzzle3d(shooter, launcher, definition ? Launcher_ShotRadius3d(definition) : 0.03f);
}
EntityId Launcher_FireBody3d(World3d *world, EntityId shooter_id, LauncherPointer pointer)
{
    World3d *shooter_world = NULL;
    const Body3d *shooter = World3d_GetBody(shooter_id, &shooter_world);
    LauncherComponent *launcher = EntityRegistry_GetLauncher(shooter_id);
    // Each refusal names its reason in the log, as a shot that never appears is otherwise silent.
    if (!shooter || shooter_world != world || !launcher)
    {
        LOG_WARN("Body %d cannot fire: it is not a 3D body of this world, or has no launcher.\n", shooter_id);
        return INVALID_ENTITY_ID;
    }
    if (launcher->cooldown_remaining > 0.0f)
    {
        // Rate limited: holding the fire key in play mode asks every frame.
        LOG_WARN_LIMIT(1, 1.0f, "Body %d cannot fire: its launcher is cooling down (%.2f s left; cooldowns only run while the world is unpaused).\n",
                       shooter_id, (double)launcher->cooldown_remaining);
        return INVALID_ENTITY_ID;
    }
    if (EntityRegistry_GetProjectile(shooter_id))
    {
        LOG_WARN("Body %d cannot fire: it is itself a projectile.\n", shooter_id);
        return INVALID_ENTITY_ID;
    }
    Vector3d direction;
    if (!Launcher_ResolveFireDirectionBody3d(world, shooter, launcher, pointer, &direction))
    {
        LOG_WARN("Cannot fire from body %d without an aim direction.\n", shooter_id);
        return INVALID_ENTITY_ID;
    }

    // The template (an unknown one falls back to the bolt) and its launch speed, as for a 2D shooter.
    ProjectileType type = launcher->projectile_type;
    const ProjectileDefinition *definition = Projectile_GetDefinition(type);
    if (!definition)
    {
        type = PROJECTILE_TEMPLATE_BOLT;
        definition = Projectile_GetDefinition(type);
    }
    const float launch_speed = Projectile_LaunchSpeed(definition, launcher->muzzle_energy);
    if (launch_speed <= 0.0f)
    {
        LOG_WARN("Body %d cannot fire: projectile template %d has no launch speed.\n", shooter_id, (int)type);
        return INVALID_ENTITY_ID;
    }

    // The shot: a sphere as wide as the template's shape, just outside the shooter along the direction.
    const float radius = Launcher_ShotRadius3d(definition);
    const float muzzle = Launcher_Muzzle3d(shooter, launcher, radius);
    Body3dParams params = {.shape = BODY3D_SHAPE_SPHERE,
                           .half_extents = {radius, 0.0f, 0.0f},
                           .position = VectorSum_3d(Launcher_MuzzleOriginBody3d(shooter, launcher),
                                                    VectorScale_3d(direction, muzzle)),
                           .orientation = IDENTITY_QUATERNION,
                           .linear_velocity = VectorSum_3d(shooter->linear_velocity, VectorScale_3d(direction, launch_speed)),
                           .mass = definition->mass,
                           .restitution = 0.3f,
                           .friction = 0.5f,
                           // The template's gravity scale, as a 2D shot gets it (0 flies flat, 1 falls with the world).
                           .has_gravity_scale = true,
                           .gravity_scale = definition->gravity_scale,
                           // The template's flags, as a 2D shot gets them: a PROJECTILE with its collision mask,
                           // capabilities and constraints, and the usual status less what the template clears.
                           .has_flags = true,
                           .flags = {.roles = ENTITY_ROLE_PROJECTILE,
                                     .collision_role_mask = definition->collision_role_mask,
                                     .capabilities = definition->capabilities,
                                     .constraints = definition->constraints,
                                     .status_flags = (ENTITY_STATUS_FLAG_ALIVE | ENTITY_STATUS_DEFAULT_PRESENTATION) &
                                                     ~definition->status_clear},
                           .fill_colour = definition->fill_colour,
                           .line_colour = definition->line_colour};
    Body3d shot;
    if (!Body3d_Make(&params, &shot))
    {
        LOG_WARN("Body %d cannot fire: the shot's body is invalid (radius %.3f, mass %.3f).\n", shooter_id,
                 (double)radius, (double)definition->mass);
        return INVALID_ENTITY_ID;
    }

    // Its id carries the template's damage and a projectile component owned by the shooter, for the shared rules.
    EntityId shot_id = EntityRegistry_AllocateId();
    DamageComponent damage;
    ProjectileComponent projectile;
    ProjectileComponentParams projectile_params = definition->projectile;
    projectile_params.owner_id = shooter_id;
    projectile_params.template_id = type;
    bool ready = shot_id != INVALID_ENTITY_ID && DamageComponent_Initialise(&damage, &definition->damage) &&
                 EntityRegistry_AttachDamage(shot_id, &damage) &&
                 ProjectileComponent_Initialise(&projectile, &projectile_params) &&
                 EntityRegistry_AttachProjectile(shot_id, &projectile) &&
                 World3d_AddBodyWithId(world, &shot, shot_id) != INVALID_ENTITY_ID;
    if (!ready)
    {
        LOG_WARN("Body %d cannot fire: the shot's id, damage, projectile or place in the world was refused.\n",
                 shooter_id);
        if (shot_id != INVALID_ENTITY_ID)
        {
            EntityRegistry_ReleaseId(shot_id); // Also removes whatever was attached
        }
        return INVALID_ENTITY_ID;
    }

    // Recoil (the shooter may have moved in the bodies array: re-resolve) and the cooldown.
    Body3d *recoiling = World3d_GetBody(shooter_id, NULL);
    if (recoiling && recoiling->inv_mass > 0.0f && launcher->recoil_factor != 0.0f)
    {
        Vector3d kick = VectorScale_3d(direction, -launcher->recoil_factor * definition->mass * launch_speed * recoiling->inv_mass);
        recoiling->linear_velocity = VectorSum_3d(recoiling->linear_velocity, kick);
        Body3d_Wake(recoiling);
    }
    launcher->cooldown_remaining = Launcher_CooldownAfterShot(launcher);
    LOG_INFO("Body %d fired shot %d at (%.2f, %.2f, %.2f), speed %.2f.\n", shooter_id, shot_id, (double)params.position.x,
             (double)params.position.y, (double)params.position.z, (double)launch_speed);
    return shot_id;
}
// Whether a trigger state asks this launcher for a shot: a SINGLE launcher on the pull, an AUTOMATIC one while it is held.
static bool Launcher_TriggerAsksForShot(const LauncherComponent *launcher, LauncherTrigger trigger)
{
    return (launcher->fire_mode == LAUNCHER_FIRE_AUTOMATIC) ? trigger.held : trigger.pressed;
}
LauncherFireResult Launcher_FireEntity(EntityId shooter_id, LauncherTrigger trigger)
{
    // A 3D body fires 3D shots, aimed with the user's pointer where it meets its world's floor.
    World3d *world3d = NULL;
    if (World3d_GetBody(shooter_id, &world3d))
    {
        const LauncherComponent *launcher = EntityRegistry_GetLauncher(shooter_id);
        if (!launcher)
        {
            return LAUNCHER_FIRE_NOT_A_SHOOTER;
        }
        if (!Launcher_TriggerAsksForShot(launcher, trigger))
        {
            return LAUNCHER_FIRE_IDLE;
        }
        return Launcher_FireBody3d(world3d, shooter_id, Launcher_UserPointer(&world3d->base)) != INVALID_ENTITY_ID
                   ? LAUNCHER_FIRE_FIRED
                   : LAUNCHER_FIRE_REFUSED;
    }
    // A 2D entity, resolved through the generation-checked registry (a stale id is not a shooter).
    EntityId world_id = INVALID_ENTITY_ID;
    Body2d *shooter = Universe_GetBody2d(&G_Universe, shooter_id, &world_id);
    if (!shooter || !(shooter->status_flags & ENTITY_STATUS_FLAG_ALIVE) || IsProjectile(shooter))
    {
        return LAUNCHER_FIRE_NOT_A_SHOOTER;
    }
    World *world = Universe_GetWorldById(&G_Universe, world_id);
    const LauncherComponent *launcher = world ? EntityRegistry_GetLauncher(shooter->id) : NULL;
    if (!launcher)
    {
        return LAUNCHER_FIRE_NOT_A_SHOOTER;
    }
    if (!Launcher_TriggerAsksForShot(launcher, trigger))
    {
        return LAUNCHER_FIRE_IDLE;
    }
    // Launcher_Fire refuses during cooldown; `shooter` is stale after it returns.
    return Launcher_Fire(World_As2d(world), shooter, Launcher_UserPointer(world)) != INVALID_ENTITY_ID
               ? LAUNCHER_FIRE_FIRED
               : LAUNCHER_FIRE_REFUSED;
}
