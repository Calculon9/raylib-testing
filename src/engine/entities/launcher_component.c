#include <math.h>

#include "entities/launcher_component.h"

// Return the single source of default launcher params (LOCAL aim, no offset, automatic muzzle, bolt,
// no cooldown, full recoil, default muzzle energy, no target). Used by COMP ADD and the prefab loader so they cannot drift.
LauncherComponentParams LauncherComponent_DefaultParams(void)
{
    return (LauncherComponentParams){
        .aim_mode = LAUNCHER_AIM_LOCAL,
        .aim_angle = 0.0f,
        .muzzle_distance = 0.0f, // <= 0 selects the automatic distance
        .projectile_type = PROJECTILE_TEMPLATE_BOLT,
        .cooldown = 0.0f,
        .recoil_factor = LAUNCHER_DEFAULT_RECOIL_FACTOR,
        .muzzle_energy = LAUNCHER_DEFAULT_MUZZLE_ENERGY,
        .target_id = INVALID_ENTITY_ID,
        .elevation = 0.0f, // Flat shot
        .pitch_limit = LAUNCHER_MAX_ELEVATION, // Aims freely up and down
        .fire_mode = LAUNCHER_FIRE_SINGLE,     // One shot per trigger pull
        .muzzle_offset = {0.0f, 0.0f, 0.0f}};  // Shots leave from the shooter's position
}

// Initialise a launcher from params (runtime cooldown starts at zero). Returns false when the params are invalid.
bool LauncherComponent_Initialise(LauncherComponent *component, const LauncherComponentParams *params)
{
    if (!component || !params)
    {
        return false;
    }

    LauncherComponent candidate = {
        .aim_mode = params->aim_mode,
        .aim_angle = params->aim_angle,
        .muzzle_distance = params->muzzle_distance,
        .projectile_type = params->projectile_type,
        .cooldown = params->cooldown,
        .cooldown_remaining = 0.0f,
        .recoil_factor = params->recoil_factor, // Validated, not clamped: an out-of-range value is a caller bug
        .muzzle_energy = params->muzzle_energy, // Validated: must be > 0 and finite
        .target_id = params->target_id,
        .elevation = params->elevation,
        .pitch_limit = params->pitch_limit,
        .fire_mode = params->fire_mode,
        .muzzle_offset = params->muzzle_offset};
    if (!LauncherComponent_IsValid(&candidate))
    {
        return false;
    }

    *component = candidate;
    return true;
}

// Return whether the component holds finite values, non-negative muzzle and cooldowns, a recoil factor in [0, 1], a positive muzzle energy, and a known mode and template.
bool LauncherComponent_IsValid(const LauncherComponent *component)
{
    return component &&
           component->aim_mode >= 0 && component->aim_mode < LAUNCHER_AIM_MODE_COUNT &&
           component->projectile_type >= 0 && component->projectile_type < Projectile_TemplateCount() &&
           isfinite(component->aim_angle) &&
           isfinite(component->muzzle_distance) && component->muzzle_distance >= 0.0f &&
           isfinite(component->cooldown) && component->cooldown >= 0.0f &&
           isfinite(component->cooldown_remaining) && component->cooldown_remaining >= 0.0f &&
           // A factor above 1 would create momentum; below 0 would pull the shooter towards the shot.
           isfinite(component->recoil_factor) && component->recoil_factor >= 0.0f && component->recoil_factor <= 1.0f &&
           // Zero or negative energy gives no launch speed (and a negative one has no real square root).
           isfinite(component->muzzle_energy) && component->muzzle_energy > 0.0f &&
           isfinite(component->elevation) && component->elevation >= 0.0f && component->elevation <= LAUNCHER_MAX_ELEVATION &&
           isfinite(component->pitch_limit) && component->pitch_limit >= 0.0f && component->pitch_limit <= LAUNCHER_MAX_ELEVATION &&
           component->fire_mode >= 0 && component->fire_mode < LAUNCHER_FIRE_MODE_COUNT &&
           isfinite(component->muzzle_offset.x) && isfinite(component->muzzle_offset.y) && isfinite(component->muzzle_offset.z);
}
