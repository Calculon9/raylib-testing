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
#include "entities/entity_id.h"
typedef struct World3d World3d;
// BODIES IN LIQUID. A body whose bounds reach into the world's spilt liquid is floated (rho V g up at the liquid's
// centre, V the part of its bounds under), slowed (drag by that share and the fluid's viscosity) and hurt by the fluid's
// hazard (FluidType.damage_per_second, by that share). A liquid jet hurts what it hits by the hazard and by its force
// (its dynamic pressure rho v^2 / 2 past FLUID_JET_HARM_FROM kPa). A body with health BREATHES: while the top share of
// its height is under, its breath (FLUID_BREATH_SECONDS) runs down, and once out it drowns (FLUID_DROWN_DAMAGE a
// second); out of the liquid it gets its breath back. A defeated body is removed. Shortcut: the bounds box stands for
// the body's shape. Breath is not saved (a loaded body starts with a full breath).
#define FLUID_BREATH_SECONDS 10.0f // A full breath
#define FLUID_BREATH_RECOVERY 2.0f // Seconds of breath regained a second with the head out
#define FLUID_DROWN_DAMAGE 10.0f   // Health a second once out of breath
// Give every body of `world` the contents mass of its FluidComponent (0 without one), let `dt` seconds of the contents
// out of every breached container, run the world's spills and what they do to the bodies in them.
void FluidSystem_UpdateWorld3d(World3d *world, float dt);
// The breath body `id` has left (seconds; FLUID_BREATH_SECONDS when it has not been under).
float FluidSystem_Breath(EntityId id);
#endif
