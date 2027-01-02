/* PORTAL FIELDS MODULE: the selected object's portal (COMP PORTAL card); bound as query and write callbacks by the State Manager panel. */
#ifndef PORTAL_FIELDS_H
#define PORTAL_FIELDS_H
#include <stdbool.h>
#include "ui/binding.h" // BindingValue
// DYNAMIC read for one INT field of the selected object's portal. Returns BIND_NONE when there
// is no selection or no portal.
BindingValue PortalFields_Query(int key);
// DYNAMIC write: store a committed INT into one field of the selected object's portal. Rejects
// (false, caller reverts) when there is no selection/portal, the value is the wrong type, or the
// value is negative (both fields must stay >= 0, per PortalComponent_IsValid). Only the configured
// cooldown_frames is written; the runtime cooldown_frames_remaining counter is owned by the portal
// system and left untouched.
bool PortalFields_Write(int key, BindingValue value);
// Portal field keys for the shared portal query/write pair below.
enum
{
    PORTAL_FIELD_COOLDOWN = 0,    // Configured cooldown_frames (NOT the live cooldown_frames_remaining counter).
    PORTAL_FIELD_DESTINATION = 1, // portal_destination_id
};
#endif // PORTAL_FIELDS_H
