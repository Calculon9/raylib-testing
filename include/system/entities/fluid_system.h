/**********************************************************************************************
 *
 * FLUID SYSTEM MODULE
 *
 * Keeps each 3D body that holds a FluidComponent (entities/fluid.h) as heavy as its contents: the liquid's mass (its
 * fluid's density times its volume) is the body's contents mass (Body3d_SetContentsMass), which adds to the mass the
 * solver moves but not to how the body turns. It runs once a frame for every 3D world, before the world's physics, so
 * an edit of the contents, a load, or a body remade from its params (which resets the contents mass) is followed at
 * the next step.
 *
 * LEAKS. A FLUID body that is also a MATTER body is a container with walls of cells. Its INTERIOR is found once, while it
 * is sealed: the empty cells a flood fill from the grid's edge does not reach, kept as their box in the body's axes (so
 * it survives the grid being trimmed or replaced by a break). Whenever the cells change, the flood is run again; if it
 * now reaches the interior, the interior's faces onto empty cells outside it (or the grid's edge) are its OPENINGS,
 * grouped by the side they face (up to six, one per axis direction). Each opening leaks by FluidComponent_Leak, with
 * its depth below a level taken as the interior box's lowest share by the fill (a shortcut for a turned box). Liquid
 * leaves as a JET: a ballistic curve traced by ray segments, whose first body takes the jet's push (mass rate times
 * speed) and which stops at the static world; cosmetic drops (the matter debris particles, in the fluid's colour)
 * follow the curve. The container is pushed back by the same amount. Where the jet ends, its liquid goes into
 * the world's volume as a spill (world/fluid_spill.h), which this system then runs.
 *
 **********************************************************************************************/
#ifndef FLUID_SYSTEM_H
#define FLUID_SYSTEM_H
typedef struct World3d World3d;
// Give every body of `world` the contents mass of its FluidComponent (0 without one), and let `dt` seconds of the
// contents out of every breached container.
void FluidSystem_UpdateWorld3d(World3d *world, float dt);
#endif
