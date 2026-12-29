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
 **********************************************************************************************/
#ifndef FLUID_SYSTEM_H
#define FLUID_SYSTEM_H
typedef struct World3d World3d;
// Give every body of `world` the contents mass of its FluidComponent (0 without one).
void FluidSystem_UpdateWorld3d(World3d *world);
#endif
