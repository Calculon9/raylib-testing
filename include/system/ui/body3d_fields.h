/**********************************************************************************************
*
BODY 3D FIELDS MODULE
*
The Entity Manager's 3D Body card (state_manager.xml, card "body3d"): the fields of the selected 3D body
(world/world3d.h), bound by name ("sm.body.<field>") as query sources and write callbacks, so each frame shows the
body's live values and an edit is applied to the body at once. The body is the selection's primary entity when that is
a 3D body. Editing the size, mass or a material works the mass properties out again (Body3d_Make on
Body3d_ParamsOf); editing the position or a velocity sets it directly. Every edit wakes the body.
*
**********************************************************************************************/
#ifndef BODY3D_FIELDS_H
#define BODY3D_FIELDS_H

#include <stdbool.h>
#include "physics/body3d.h"
#include "system/ui/ui_loader.h" // UIBinding

// The selection's primary 3D body, or NULL when the primary is not one (or nothing is selected).
Body3d *Body3dFields_SelectedBody(void);

// Resolve a "sm.body.*" binding name: shape, size, pos, vel, spin, mass, restitution, friction, state. Any other name
// is UI_BIND_SRC_NONE.
UIBinding Body3dFields_ResolveBinding(const char *binding_string);

// Give `body` the full size `size` (as its Size field: a box's extents, a sphere's diameter from x, a hull's footprint
// reach across x and y and its height), working its mass properties out again. False (the body unchanged) for a size
// that is not positive.
bool Body3dFields_Resize(Body3d *body, Vector3d size);

#endif // BODY3D_FIELDS_H
