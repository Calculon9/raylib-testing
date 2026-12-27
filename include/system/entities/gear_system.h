/**********************************************************************************************
 *
 * GEAR SYSTEM MODULE
 *
 * Governs gear entity behaviour and updates. Gears are entities with rotational motion
 * that are locked to a position and rotate continuously.
 *
 * MESHING is by rule, not by contact: each frame GearSystem_Update finds the gears whose teeth
 * reach into each other (equal modules; centre distance between the summed root radii and the
 * summed tip radii of their outlines), records them in GearComponent.mesh_partners and drives
 * each train from its driver (a gear with an active MOTOR) at the tooth ratio. The 2D physics pair filter skips contact
 * between two meshed gears (GearSystem_AreMeshed), so their teeth never push each other apart;
 * every other body still collides with the teeth.
 *
 **********************************************************************************************/
#ifndef GEAR_SYSTEM_H
#define GEAR_SYSTEM_H
#include <stdbool.h>
#include "entities/entity_id.h"
typedef struct World2d World2d;
// Update all gear entities in a world each frame: rebuild every gear's mesh partners, then drive each meshed train
// from its first driver (w_driven = -w_driving * teeth_driving / teeth_driven). Runs before physics.
void GearSystem_Update(World2d *world);
// Whether gear `a` is meshed with body `b` this frame (b is in a's mesh partners). False when a is not a gear.
// Symmetric, as GearSystem_Update records both sides of every mesh.
bool GearSystem_AreMeshed(EntityId a, EntityId b);
#endif
