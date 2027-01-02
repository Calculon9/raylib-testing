/* LAUNCHER FIELDS MODULE: the selected object's launcher and projectile (COMP LAUNCHER card); bound as query and write callbacks by the State Manager panel. */
#ifndef LAUNCHER_FIELDS_H
#define LAUNCHER_FIELDS_H
#include <stdbool.h>
#include "entities/launcher_component.h" // LauncherComponent
#include "ui/binding.h" // BindingValue
#include "ui/ui.h"      // UIElement
// The selected object's attached launcher, or NULL when there is no selection or no launcher.
// Re-resolved every call: Launcher attach/remove invalidates the pointer.
LauncherComponent *LauncherFields_Selected(void);
// DYNAMIC read for one field of the selected object's launcher. Returns BIND_NONE when there is no
// selection or no launcher.
BindingValue LauncherFields_Query(int key);
// DYNAMIC write: validate and store a committed value into one field of the selected object's
// launcher. Rejects (false, caller reverts) when there is no launcher, the value has the wrong type
// or is not finite, the muzzle or cooldown is negative, or the energy is not positive. The speed field is read-only
// (default case: reject). The template is clamped into the valid
// range and the recoil factor into [0, 1]. A negative target means "none". Lowering the cooldown also caps the live countdown so a
// shorter cooldown takes effect at once.
bool LauncherFields_Write(int key, BindingValue value);
// DYNAMIC read of the selected projectile's template name (key unused). Returns BIND_NONE when there is no
// selection or no projectile component. The string points into the template table (valid for the run).
BindingValue LauncherFields_QueryProjectileTemplate(int key);
// DYNAMIC read for one aim-mode chip (key = LauncherAimMode): 1 when the primary entity's launcher
// uses that mode, else 0 (also 0 with no selection or no launcher), so the active chip is amber.
BindingValue LauncherFields_QueryMode(int mode_key);
// DYNAMIC read for one fire-mode chip (key = LauncherFireMode): 1 when the primary entity's launcher uses that mode.
BindingValue LauncherFields_QueryFireMode(int mode_key);
// Launcher field keys for the shared launcher query/write pair below.
enum
{
    LAUNCHER_FIELD_ANGLE = 0,    // aim_angle, shown in degrees (stored in radians)
    LAUNCHER_FIELD_MUZZLE = 1,   // muzzle_distance (0 = automatic)
    LAUNCHER_FIELD_COOLDOWN = 2, // configured cooldown (s), NOT the runtime cooldown_remaining
    LAUNCHER_FIELD_TEMPLATE = 3, // projectile_type
    LAUNCHER_FIELD_TARGET = 4,   // target_id
    LAUNCHER_FIELD_RECOIL = 5,   // recoil_factor [0, 1]
    LAUNCHER_FIELD_ENERGY = 6,   // muzzle_energy (J, > 0)
    LAUNCHER_FIELD_SPEED = 7,    // derived launch speed sqrt(2E / m) of the current template (read-only)
    LAUNCHER_FIELD_TEMPLATE_NAME = 8, // name of the current template (read-only text)
    LAUNCHER_FIELD_ELEVATION = 9, // elevation, shown in degrees (stored in radians), 0 .. LAUNCHER_MAX_ELEVATION
    LAUNCHER_FIELD_PITCH_LIMIT = 10, // pitch_limit, shown in degrees, 0 .. LAUNCHER_MAX_ELEVATION
    LAUNCHER_FIELD_MUZZLE_OFFSET = 11, // muzzle_offset, a vector3 in the shooter's own axes
};
// Click on an aim-mode chip: set that mode on every selected entity that has a launcher (bulk edit,
// like the flag chips). The mode arrives through interaction_user_data.
void LauncherFields_ModeClick(UIElement *button);
// Click on a fire-mode chip: set that mode on every selected entity that has a launcher, as the aim-mode chips do.
void LauncherFields_FireModeClick(UIElement *button);
#endif // LAUNCHER_FIELDS_H
