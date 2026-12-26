/**********************************************************************************************
*
OBJECT FIELDS MODULE
*
The Entity Manager's PHYS and LOOK values that a 2D entity and a 3D body both have (state_manager.xml, cards
"physics", "transform" and "look"), bound by name ("sm.obj.<field>") as query sources and write callbacks. One name
reads and writes whichever kind the selection's primary is, so a row exists once for both kinds: mass, restitution,
friction, vel, gravity_scale, pos, fill, line, line_width and emissive. A 3D body's values come from Body3dFields_Query
and Body3dFields_Write (body3d_fields.h); a 2D entity's from its Newtonoid2d.
*
The names only a 2D entity has (accel, momentum, ang_vel, ang_accel, rotation, basis_u, basis_v) read as no value for a
3D body; the panel hides those rows then. The names only a 3D body has stay under "sm.body3d.*".
*
With nothing selected every name reads "-" (UI_NO_VALUE_TEXT), so the rows keep their place with a placeholder.
*
**********************************************************************************************/
#ifndef OBJECT_FIELDS_H
#define OBJECT_FIELDS_H

#include "physics/newtonoid.h"
#include "system/ui/ui_loader.h" // UIBinding

// The selection's primary 2D entity, or NULL when the primary is not a live one (a 3D body, a stale ref, or nothing
// selected). Re-resolved on every call, so a stale ref is never dereferenced.
Newtonoid2d *ObjectFields_SelectedEntity(void);

// Resolve a "sm.obj.*" binding name: mass, restitution, friction, vel, gravity_scale, pos, fill, line, line_width,
// emissive (both kinds); accel, momentum, ang_vel, ang_accel (read-only), rotation (degrees), basis_u, basis_v (2D
// only). Any other name is UI_BIND_SRC_NONE.
UIBinding ObjectFields_ResolveBinding(const char *binding_string);

#endif // OBJECT_FIELDS_H
