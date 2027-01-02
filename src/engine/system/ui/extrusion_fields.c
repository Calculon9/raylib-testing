// EXTRUSION fields: the selected object's extrusion (COMP EXTRUSION card).
#include "system/ui/extrusion_fields.h"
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
// The selected object's attached extrusion, or NULL when there is no selection or no extrusion.
static ExtrusionComponent *ExtrusionFields_Selected(void)
{
    EntityId id = EntityFields_SelectedId(); // A 2D body or a 3D body
    return (id != INVALID_ENTITY_ID) ? EntityRegistry_GetExtrusion(id) : NULL;
}


// DYNAMIC read for one extrusion field. BIND_NONE when there is no extrusion.
BindingValue ExtrusionFields_Query(int key)
{
    const ExtrusionComponent *extrusion = ExtrusionFields_Selected();
    if (!extrusion)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    switch (key)
    {
    case EXTRUSION_FIELD_HEIGHT:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = extrusion->height };
    case EXTRUSION_FIELD_TOP_SCALE:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = extrusion->top_scale };
    case EXTRUSION_FIELD_SEGMENTS:
        return (BindingValue){ .type = BIND_INT, .as.i = extrusion->segments };
    default:
        return (BindingValue){ .type = BIND_NONE };
    }
}

// DYNAMIC write for one extrusion field. Rejects (false, the field reverts) anything ExtrusionComponent_IsValid would
// refuse: a height that is not finite and positive, a top scale outside 0 .. 1, or a segment count out of range.
bool ExtrusionFields_Write(int key, BindingValue value)
{
    ExtrusionComponent *extrusion = ExtrusionFields_Selected();
    if (!extrusion)
    {
        return false;
    }
    switch (key)
    {
    case EXTRUSION_FIELD_HEIGHT:
        if (value.type != BIND_FLOAT || !isfinite(value.as.f) || value.as.f <= 0.0f)
        {
            return false;
        }
        extrusion->height = value.as.f;
        return true;
    case EXTRUSION_FIELD_TOP_SCALE:
        if (value.type != BIND_FLOAT || !isfinite(value.as.f) || value.as.f < 0.0f || value.as.f > 1.0f)
        {
            return false;
        }
        extrusion->top_scale = value.as.f;
        return true;
    case EXTRUSION_FIELD_SEGMENTS:
        if (value.type != BIND_INT || value.as.i < EXTRUSION_MIN_SEGMENTS || value.as.i > EXTRUSION_MAX_SEGMENTS)
        {
            return false;
        }
        extrusion->segments = (uint8_t)value.as.i;
        return true;
    default:
        return false;
    }
}

// DYNAMIC read for one profile chip (key = ExtrusionProfile): 1 (amber) when the primary entity's extrusion uses it.
BindingValue ExtrusionFields_QueryProfile(int profile_key)
{
    const ExtrusionComponent *extrusion = ExtrusionFields_Selected();
    return (BindingValue){ .type = BIND_INT, .as.i = (extrusion && (int)extrusion->profile == profile_key) ? 1 : 0 };
}

// Click on a profile chip: set that profile on every selected entity that has an extrusion (a bulk edit, like the
// aim-mode chips). The profile arrives through interaction_user_data.
void ExtrusionFields_ProfileClick(UIElement *button)
{
    if (!button)
    {
        return;
    }
    int profile = (int)(intptr_t)button->interaction_user_data;
    if (profile < 0 || profile >= EXTRUSION_PROFILE_COUNT)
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
        ExtrusionComponent *extrusion = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetExtrusion(id) : NULL;
        if (extrusion)
        {
            extrusion->profile = (uint8_t)profile;
        }
    }
}

