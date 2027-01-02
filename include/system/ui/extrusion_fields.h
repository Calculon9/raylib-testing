/* EXTRUSION FIELDS MODULE: the selected object's extrusion (COMP EXTRUSION card); bound as query and write callbacks by the State Manager panel. */
#ifndef EXTRUSION_FIELDS_H
#define EXTRUSION_FIELDS_H
#include <stdbool.h>
#include "ui/binding.h" // BindingValue
#include "ui/ui.h"      // UIElement
// DYNAMIC read for one extrusion field. BIND_NONE when there is no extrusion.
BindingValue ExtrusionFields_Query(int key);
// DYNAMIC write for one extrusion field. Rejects (false, the field reverts) anything ExtrusionComponent_IsValid would
// refuse: a height that is not finite and positive, a top scale outside 0 .. 1, or a segment count out of range.
bool ExtrusionFields_Write(int key, BindingValue value);
// DYNAMIC read for one profile chip (key = ExtrusionProfile): 1 (amber) when the primary entity's extrusion uses it.
BindingValue ExtrusionFields_QueryProfile(int profile_key);
// Extrusion field keys for the shared query/write pair below.
enum
{
    EXTRUSION_FIELD_HEIGHT = 0,    // world units, > 0
    EXTRUSION_FIELD_TOP_SCALE = 1, // TAPER: 0 .. 1
    EXTRUSION_FIELD_SEGMENTS = 2,  // DOME / SPHERE: EXTRUSION_MIN_SEGMENTS .. EXTRUSION_MAX_SEGMENTS
};
// Click on a profile chip: set that profile on every selected entity that has an extrusion (a bulk edit, like the
// aim-mode chips). The profile arrives through interaction_user_data.
void ExtrusionFields_ProfileClick(UIElement *button);
#endif // EXTRUSION_FIELDS_H
