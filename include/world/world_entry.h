#ifndef WORLD_ENTRY_H
#define WORLD_ENTRY_H
#include <stdbool.h>
#include "world/world_kind.h"
// A world's entry rule: whether bodies may cross its edge from or to another world (an editor drag across worlds, a
// portal; both arrive at World_MoveBody). It does not limit editing inside the world (spawning, the create menu, paste).
// Scene files store it per world as "entry" ("same_kind" or "closed"; absent = open).
typedef enum WorldEntry
{
    WORLD_ENTRY_OPEN = 0,  // Any body may move in or out; one of the other kind is converted (a 2D body becomes a 3D body)
    WORLD_ENTRY_SAME_KIND, // Only a body of the world's own kind may move in (no conversion); any may move out
    WORLD_ENTRY_CLOSED,    // Nothing moves in or out
    WORLD_ENTRY_COUNT
} WorldEntry;
// The scene-file name of a rule ("open", "same_kind", "closed"), or NULL when out of range.
const char *WorldEntry_ToName(WorldEntry entry);
// The rule called `name`; false (and *out untouched) for an unknown name.
bool WorldEntry_FromName(const char *name, WorldEntry *out);
// The short upper-case label the World Manager shows ("OPEN", "SAME KIND", "CLOSED"), or "" when out of range.
const char *WorldEntry_Label(WorldEntry entry);
// Whether a body of kind `body_kind` may leave a world with rule `source` for a world of kind `destination_kind` with rule
// `destination`. False sets *out_reason (when given) to a short status text naming which world refused it.
bool WorldEntry_AllowsMove(WorldEntry source, WorldKind body_kind, WorldEntry destination, WorldKind destination_kind,
                           const char **out_reason);
#endif // WORLD_ENTRY_H
