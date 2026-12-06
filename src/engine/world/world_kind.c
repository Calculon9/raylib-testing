/**********************************************************************************************
*
WORLD KIND MODULE (implementation)
*
The names of the world kinds as scene files store them ("engine": "2d" | "3d"), indexed by WorldKind.
*
**********************************************************************************************/
#include "world/world_kind.h"

#include <string.h>

static const char *const s_world_kind_names[WORLD_KIND_COUNT] = {"2d", "3d"};

const char *WorldKind_ToName(WorldKind kind)
{
    return (kind >= 0 && kind < WORLD_KIND_COUNT) ? s_world_kind_names[kind] : NULL;
}

bool WorldKind_FromName(const char *name, WorldKind *out)
{
    for (int i = 0; name && out && i < WORLD_KIND_COUNT; i++)
    {
        if (!strcmp(name, s_world_kind_names[i]))
        {
            *out = (WorldKind)i;
            return true;
        }
    }
    return false;
}
