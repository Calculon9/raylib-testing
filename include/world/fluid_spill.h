/**********************************************************************************************
 *
 * FLUID SPILLS
 *
 * Liquid let out into a 3D world (a leak's jet landing, FluidSystem) is kept in the world's volume (World3d_Volume): a
 * fill per volume cell (0 .. 1 of the cell's cubic metre) and the fluid type it holds, in chunks of the matter grid's
 * layout (MATTER_CHUNK_EDGE cells a side). A chunk exists only where there is liquid, and is freed when it dries.
 *
 * Each tick (FLUID_SPILL_TICK seconds), every awake chunk's liquid FALLS into the cell below while it has room, then
 * SPREADS: a cell gives each lower side neighbour a share of the difference, so a puddle levels out (more slowly for a
 * thicker fluid); a cell holding more than it can (fed faster than it drains) pushes the rest up. Solid volume cells,
 * the footprint's walls and the volume's edges stop it; the floor is below layer 0. A chunk where nothing moved goes to
 * sleep until liquid comes into it, or the volume's cells change. Liquid thinner than FLUID_SPILL_FILM does not spread.
 *
 * SHORTCUTS. Liquid falls along -z whatever the world's sideways pull; a cell holds one fluid (liquid moving into a cell
 * of another takes that cell's type). Spills are saved with the scene (scene_world_codec.c, "spills").
 *
 **********************************************************************************************/
#ifndef FLUID_SPILL_H
#define FLUID_SPILL_H
#include <stdbool.h>
#include "math/cvectors3d.h"
#define FLUID_SPILL_TICK 0.05f  // Seconds between ticks (20 a second)
#define FLUID_SPILL_FILM 0.01f  // The thinnest fill that still spreads (1 cm in a 1 m cell)
typedef struct World3d World3d;
typedef struct FluidSpillStore FluidSpillStore;
// Put `volume` m^3 of fluid `fluid_type` into the volume cell holding the world-local `point` (the nearest cell inside
// the volume when it is outside it; nothing when the cell is solid or the world has no volume). Wakes the cell's chunk.
void FluidSpill_Add(World3d *world, Vector3d point, int fluid_type, float volume);
// Run the world's spills for `dt` seconds (whole ticks; the rest waits for the next call).
void FluidSpill_Update(World3d *world, float dt);
// The fill (0 .. 1) of volume cell (x, y, z) and its fluid type (may be NULL). 0 outside the volume or without spills.
float FluidSpill_Fill(const World3d *world, int x, int y, int z, int *out_fluid_type);
// What of a box is under liquid (FluidSpill_Submerged): the liquid's volume inside it, that liquid's centre, and the
// fluid of the cell that gives the most of it.
typedef struct FluidSpillSubmersion
{
    float volume;      // m^3 (0: the box is dry)
    Vector3d centre;   // World-local (the box's centre when dry)
    int fluid_type;    // -1 when dry
} FluidSpillSubmersion;
// How much of the world-local box low .. high is under the world's spilt liquid: in each wet cell, the liquid fills it
// from its floor up to its fill.
FluidSpillSubmersion FluidSpill_Submerged(const World3d *world, Vector3d low, Vector3d high);
// The liquid in all of the world's spills (m^3).
float FluidSpill_Total(const World3d *world);
// Call `visit` for every wet cell of the world: its cell, fill and fluid type (the renderer draws them).
void FluidSpill_ForEachWet(const World3d *world, void (*visit)(void *context, int x, int y, int z, float fill, int fluid_type),
                           void *context);
// Free the world's spills (World3d_Destroy).
void FluidSpill_Release(World3d *world);
#endif
