/**********************************************************************************************
*
WORLD ENTRY MODULE (implementation)
*
The names and labels of the world entry rules, indexed by WorldEntry, and the one rule check every move between worlds
makes (World_MoveBody and the drag's drop resolver).
*
**********************************************************************************************/
#include "world/world_entry.h"
#include <string.h>
static const char *const s_world_entry_names[WORLD_ENTRY_COUNT] = {"open", "same_kind", "closed"};
static const char *const s_world_entry_labels[WORLD_ENTRY_COUNT] = {"OPEN", "SAME KIND", "CLOSED"};
const char *WorldEntry_ToName(WorldEntry entry)
{
    return (entry >= 0 && entry < WORLD_ENTRY_COUNT) ? s_world_entry_names[entry] : NULL;
}
bool WorldEntry_FromName(const char *name, WorldEntry *out)
{
    for (int i = 0; name && out && i < WORLD_ENTRY_COUNT; i++)
    {
        if (!strcmp(name, s_world_entry_names[i]))
        {
            *out = (WorldEntry)i;
            return true;
        }
    }
    return false;
}
const char *WorldEntry_Label(WorldEntry entry)
{
    return (entry >= 0 && entry < WORLD_ENTRY_COUNT) ? s_world_entry_labels[entry] : "";
}
bool WorldEntry_AllowsMove(WorldEntry source, WorldKind body_kind, WorldEntry destination, WorldKind destination_kind,
                           const char **out_reason)
{
    const char *reason = NULL;
    if (source == WORLD_ENTRY_CLOSED)
    {
        reason = "Its world is closed: nothing leaves it";
    }
    else if (destination == WORLD_ENTRY_CLOSED)
    {
        reason = "That world is closed: nothing enters it";
    }
    else if (destination == WORLD_ENTRY_SAME_KIND && body_kind != destination_kind)
    {
        reason = destination_kind == WORLD_KIND_3D ? "That world takes 3D bodies only" : "That world takes 2D bodies only";
    }
    if (out_reason)
    {
        *out_reason = reason;
    }
    return reason == NULL;
}
