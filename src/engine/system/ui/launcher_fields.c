// LAUNCHER fields: the selected object's launcher and projectile (COMP LAUNCHER card).
#include "system/ui/launcher_fields.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "common/common.h"
#include "entities/entity_id.h"
#include "entities/entity_registry.h"
#include "entities/entity_components.h"
#include "system/ui/entity_fields.h"
#include "system/ui/panel_shared.h"
#include "system/ui_system.h" // SelectionSet_Count / Get
#include "ui/binding.h"
#include "world/universe.h"
// The selected object's attached launcher, or NULL when there is no selection or no launcher.
// Re-resolved every call: Launcher attach/remove invalidates the pointer.
LauncherComponent *LauncherFields_Selected(void)
{
    EntityId id = EntityFields_SelectedId(); // A 2D body or a 3D body
    return (id != INVALID_ENTITY_ID) ? EntityRegistry_GetLauncher(id) : NULL;
}


// DYNAMIC read for one field of the selected object's launcher. Returns BIND_NONE when there is no
// selection or no launcher.
BindingValue LauncherFields_Query(int key)
{
    const LauncherComponent *launcher = LauncherFields_Selected();
    if (!launcher)
    {
        return (BindingValue){ .type = BIND_NONE };
    }

    switch (key)
    {
    case LAUNCHER_FIELD_ANGLE:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = launcher->aim_angle * DEGREES_PER_RADIAN };
    case LAUNCHER_FIELD_MUZZLE:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = launcher->muzzle_distance };
    case LAUNCHER_FIELD_COOLDOWN:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = launcher->cooldown };
    case LAUNCHER_FIELD_RECOIL:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = launcher->recoil_factor };
    case LAUNCHER_FIELD_ENERGY:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = launcher->muzzle_energy };
    case LAUNCHER_FIELD_SPEED:
        // Derived every pull from the live energy and template, so editing either updates it at once.
        return (BindingValue){ .type = BIND_FLOAT,
                               .as.f = Projectile_LaunchSpeed(Projectile_GetDefinition(launcher->projectile_type),
                                                              launcher->muzzle_energy) };
    case LAUNCHER_FIELD_TEMPLATE:
        return (BindingValue){ .type = BIND_INT, .as.i = (int)launcher->projectile_type };
    case LAUNCHER_FIELD_TEMPLATE_NAME:
        // Non-owning pointer into the template table, which stays valid for the whole run.
        return (BindingValue){ .type = BIND_STRING, .as.s = Projectile_TemplateName(launcher->projectile_type) };
    case LAUNCHER_FIELD_TARGET:
        return (BindingValue){ .type = BIND_INT, .as.i = (int)launcher->target_id };
    case LAUNCHER_FIELD_ELEVATION:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = launcher->elevation * DEGREES_PER_RADIAN };
    case LAUNCHER_FIELD_PITCH_LIMIT:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = launcher->pitch_limit * DEGREES_PER_RADIAN };
    case LAUNCHER_FIELD_MUZZLE_OFFSET:
        return (BindingValue){ .type = BIND_VECTOR3D, .as.v3 = launcher->muzzle_offset };
    default:
        return (BindingValue){ .type = BIND_NONE };
    }
}

// DYNAMIC write: validate and store a committed value into one field of the selected object's
// launcher. Rejects (false, caller reverts) when there is no launcher, the value has the wrong type
// or is not finite, the muzzle or cooldown is negative, or the energy is not positive. The speed field is read-only
// (default case: reject). The template is clamped into the valid
// range and the recoil factor into [0, 1]. A negative target means "none". Lowering the cooldown also caps the live countdown so a
// shorter cooldown takes effect at once.
bool LauncherFields_Write(int key, BindingValue value)
{
    LauncherComponent *launcher = LauncherFields_Selected();
    if (!launcher)
    {
        return false;
    }

    switch (key)
    {
    case LAUNCHER_FIELD_ANGLE:
        if (value.type != BIND_FLOAT || !isfinite(value.as.f))
        {
            return false;
        }
        launcher->aim_angle = value.as.f * RADIANS_PER_DEGREE; // Entered in degrees, stored in radians
        return true;
    case LAUNCHER_FIELD_MUZZLE:
        if (value.type != BIND_FLOAT || !isfinite(value.as.f) || value.as.f < 0.0f)
        {
            return false;
        }
        launcher->muzzle_distance = value.as.f;
        return true;
    case LAUNCHER_FIELD_COOLDOWN:
        if (value.type != BIND_FLOAT || !isfinite(value.as.f) || value.as.f < 0.0f)
        {
            return false;
        }
        launcher->cooldown = value.as.f;
        launcher->cooldown_remaining = fminf(launcher->cooldown_remaining, launcher->cooldown);
        return true;
    case LAUNCHER_FIELD_RECOIL:
        // Clamped into [0, 1]: a factor above 1 would create momentum. Non-finite input reverts.
        if (value.type != BIND_FLOAT || !isfinite(value.as.f))
        {
            return false;
        }
        launcher->recoil_factor = ClampFloat(value.as.f, 0.0f, 1.0f);
        return true;
    case LAUNCHER_FIELD_ENERGY:
        // Launch speed is sqrt(2E / m), so zero, negative or non-finite energy has no valid speed: revert.
        if (value.type != BIND_FLOAT || !isfinite(value.as.f) || value.as.f <= 0.0f)
        {
            return false;
        }
        launcher->muzzle_energy = value.as.f;
        return true;
    case LAUNCHER_FIELD_TEMPLATE:
        if (value.type != BIND_INT)
        {
            return false;
        }
        int template_index = value.as.i;
        template_index = (template_index < 0) ? 0 : template_index;
        template_index = (template_index > Projectile_TemplateCount() - 1) ? Projectile_TemplateCount() - 1 : template_index;
        launcher->projectile_type = (ProjectileType)template_index;
        return true;
    case LAUNCHER_FIELD_TARGET:
        if (value.type != BIND_INT)
        {
            return false;
        }
        launcher->target_id = (value.as.i < 0) ? INVALID_ENTITY_ID : (EntityId)value.as.i;
        return true;
    case LAUNCHER_FIELD_ELEVATION:
    {
        // Entered in degrees and clamped into the valid range (0 = a flat shot); non-finite input reverts.
        if (value.type != BIND_FLOAT || !isfinite(value.as.f))
        {
            return false;
        }
        float elevation = value.as.f * RADIANS_PER_DEGREE;
        launcher->elevation = ClampFloat(elevation, 0.0f, LAUNCHER_MAX_ELEVATION);
        return true;
    }
    case LAUNCHER_FIELD_PITCH_LIMIT:
    {
        // Entered in degrees and clamped into the valid range (0 = flat aim); non-finite input reverts.
        if (value.type != BIND_FLOAT || !isfinite(value.as.f))
        {
            return false;
        }
        launcher->pitch_limit = ClampFloat(value.as.f * RADIANS_PER_DEGREE, 0.0f, LAUNCHER_MAX_ELEVATION);
        return true;
    }
    case LAUNCHER_FIELD_MUZZLE_OFFSET:
        // A finite vector; anything else reverts the field.
        if (value.type != BIND_VECTOR3D || !isfinite(value.as.v3.x) || !isfinite(value.as.v3.y) ||
            !isfinite(value.as.v3.z))
        {
            return false;
        }
        launcher->muzzle_offset = value.as.v3;
        return true;
    default:
        return false;
    }
}

// DYNAMIC read of the selected projectile's template name (key unused). Returns BIND_NONE when there is no
// selection or no projectile component. The string points into the template table (valid for the run).
BindingValue LauncherFields_QueryProjectileTemplate(int key)
{
    (void)key;
    EntityId id = EntityFields_SelectedId();
    const ProjectileComponent *projectile = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetProjectile(id) : NULL;
    if (!projectile)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    return (BindingValue){ .type = BIND_STRING, .as.s = Projectile_TemplateName(projectile->template_id) };
}

// DYNAMIC read for one aim-mode chip (key = LauncherAimMode): 1 when the primary entity's launcher
// uses that mode, else 0 (also 0 with no selection or no launcher), so the active chip is amber.
BindingValue LauncherFields_QueryMode(int mode_key)
{
    const LauncherComponent *launcher = LauncherFields_Selected();
    return (BindingValue){ .type = BIND_INT, .as.i = (launcher && (int)launcher->aim_mode == mode_key) ? 1 : 0 };
}

// Click on an aim-mode chip: set that mode on every selected entity that has a launcher (bulk edit,
// like the flag chips). The mode arrives through interaction_user_data.
void LauncherFields_ModeClick(UIElement *button)
{
    if (!button)
    {
        return;
    }

    LauncherAimMode mode = (LauncherAimMode)(intptr_t)button->interaction_user_data;
    if (mode < 0 || mode >= LAUNCHER_AIM_MODE_COUNT)
    {
        return;
    }

    int count = SelectionSet_Count();
    for (int i = 0; i < count; i++)
    {
        TargetRef ref;
        if (!SelectionSet_Get(i, &ref) || ref.kind != TARGET_KIND_ENTITY)
        {
            continue;
        }
        // By id, so a 3D body's component is edited as a 2D body's is.
        EntityId id = EntityFields_LiveId(ref);
        LauncherComponent *launcher = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetLauncher(id) : NULL;
        if (launcher)
        {
            launcher->aim_mode = mode;
        }
    }
}
// DYNAMIC read for one fire-mode chip (key = LauncherFireMode): 1 when the primary entity's launcher uses that mode.
BindingValue LauncherFields_QueryFireMode(int mode_key)
{
    const LauncherComponent *launcher = LauncherFields_Selected();
    return (BindingValue){ .type = BIND_INT, .as.i = (launcher && (int)launcher->fire_mode == mode_key) ? 1 : 0 };
}
// Click on a fire-mode chip: set that mode on every selected entity that has a launcher, as the aim-mode chips do.
void LauncherFields_FireModeClick(UIElement *button)
{
    if (!button)
    {
        return;
    }
    LauncherFireMode mode = (LauncherFireMode)(intptr_t)button->interaction_user_data;
    if (mode < 0 || mode >= LAUNCHER_FIRE_MODE_COUNT)
    {
        return;
    }
    int count = SelectionSet_Count();
    for (int i = 0; i < count; i++)
    {
        TargetRef ref;
        if (!SelectionSet_Get(i, &ref) || ref.kind != TARGET_KIND_ENTITY)
        {
            continue;
        }
        EntityId id = EntityFields_LiveId(ref);
        LauncherComponent *launcher = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetLauncher(id) : NULL;
        if (launcher)
        {
            launcher->fire_mode = mode;
        }
    }
}
