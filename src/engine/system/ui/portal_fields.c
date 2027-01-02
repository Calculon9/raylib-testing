// PORTAL fields: the selected object's portal (COMP PORTAL card).
#include "system/ui/portal_fields.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "common/common.h"
#include "entities/entity_id.h"
#include "entities/entity_registry.h"
#include "entities/entity_components.h"
#include "system/ui/entity_fields.h"
#include "system/ui/panel_shared.h"
#include "ui/binding.h"
#include "world/universe.h"
// The selected object's attached portal, or NULL when there is no selection or no portal. The
// portal can go stale (selection changes, portal detaches), so it is re-resolved every call
// rather than address-bound.
static PortalComponent *PortalFields_Selected(void)
{
    EntityId id = EntityFields_SelectedId(); // A 2D body or a 3D body
    return (id != INVALID_ENTITY_ID) ? EntityRegistry_GetPortal(id) : NULL;
}


// DYNAMIC read for one INT field of the selected object's portal. Returns BIND_NONE when there
// is no selection or no portal.
BindingValue PortalFields_Query(int key)
{
    PortalComponent *portal = PortalFields_Selected();
    if (!portal)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    int field = (key == PORTAL_FIELD_DESTINATION) ? (int)portal->portal_destination_id
                                                  : portal->cooldown_frames;
    return (BindingValue){ .type = BIND_INT, .as.i = field };
}

// DYNAMIC write: store a committed INT into one field of the selected object's portal. Rejects
// (false, caller reverts) when there is no selection/portal, the value is the wrong type, or the
// value is negative (both fields must stay >= 0, per PortalComponent_IsValid). Only the configured
// cooldown_frames is written; the runtime cooldown_frames_remaining counter is owned by the portal
// system and left untouched.
bool PortalFields_Write(int key, BindingValue value)
{
    PortalComponent *portal = PortalFields_Selected();
    if (!portal || value.type != BIND_INT || value.as.i < 0)
    {
        return false;
    }
    if (key == PORTAL_FIELD_DESTINATION)
    {
        portal->portal_destination_id = value.as.i;
    }
    else
    {
        portal->cooldown_frames = value.as.i;
    }
    return true;
}

