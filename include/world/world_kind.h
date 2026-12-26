#ifndef WORLD_KIND_H
#define WORLD_KIND_H

#include <stdbool.h>

// Which engine simulates a world, fixed when the world is created (see docs/REPOSITORY_GUIDE.md, 3D worlds): the 2D / 2.5D
// engine (World2d, today's worlds) or the 3D engine. A scene can mix kinds, and either kind can be seen in the 2D or
// the 3D view; the kind decides only the simulation. Scene files store it per world as "engine": "2d" | "3d".
typedef enum WorldKind
{
    WORLD_KIND_2D = 0, // The 2D / 2.5D engine: footprints with height, today's solver
    WORLD_KIND_3D,     // The 3D engine: rigid bodies in the world's World3d (world/world3d.h)
    WORLD_KIND_COUNT
} WorldKind;

// The scene-file name of a kind ("2d", "3d"), or NULL when out of range.
const char *WorldKind_ToName(WorldKind kind);

// The kind called `name`; false (and *out untouched) for an unknown name.
bool WorldKind_FromName(const char *name, WorldKind *out);

#endif // WORLD_KIND_H
