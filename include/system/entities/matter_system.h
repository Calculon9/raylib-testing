/**********************************************************************************************
 *
 * MATTER SYSTEM MODULE
 *
 * The destruction step of the destructible MATTER bodies (world/matter_body.h) of a 3D world. Each frame it works in two
 * calls, because the touch events of World3d_Update are indexed by body and the indices go stale when a body is removed:
 *   1. MatterSystem_ReadHits, straight after the update: turns every hard enough begin touch on a matter body into an
 *      id-based MatterHit (world/matter_debris.h), leaving out bodies that are exempt.
 *   2. MatterSystem_UpdateWorld3d, later in the frame: ages the exemptions, applies the stored hits (impact energy to a
 *      removal radius, then MatterBody_RemoveInRadius, which splits the body and makes debris), and moves the particles.
 * Bodies without a MatterComponent are never touched.
 *
 **********************************************************************************************/
#ifndef MATTER_SYSTEM_H
#define MATTER_SYSTEM_H
#include "entities/entity_id.h"
#include "math/cvectors.h" // Vector3d
struct World2d;
// Read the touch events of the 3D world's last update into its list of hits (a begin touch with a closing speed of at
// least MATTER_HIT_MIN_SPEED on a matter body that is not exempt, one hit per damaged body; a body-body touch can damage
// both). Hits beyond MATTER_MAX_HITS are dropped. Replaces the previous list.
void MatterSystem_ReadHits(struct World2d *world);
// Apply the hits read by MatterSystem_ReadHits, then step the world's particles by `dt` seconds under the world's gravity.
// For a hit: with m the touch's effective mass and v its speed, the energy 0.5 m v^2 over the substance's hardness times a
// cell's volume is the number of cells' worth of matter N (below 1 removes nothing), and the radius is
// cell_size * cbrt(3N / 4pi) * (1 + MATTER_SHATTER_GAIN * brittleness), at most MATTER_MAX_RADIUS_CELLS cells; the centre is
// the contact point moved half a cell into the body.
void MatterSystem_UpdateWorld3d(struct World2d *world, float dt);
// Most bodies one blast reaches (the first in body order; the rest are left alone). The Blast tool's radius and speed
// are tool settings (GRAPHICS_TOOL_BLAST_RADIUS / _SPEED in system/graphics_settings.h), set from its right-click card.
#define MATTER_BLAST_MAX_BODIES 64
// A blast in `world` at `centre` (world-local): every matter body within `radius` of it loses the matter cells inside
// the sphere, pulverised (MatterBody_RemoveInRadius at MATTER_BLAST_SEVERITY: mostly single cells, the odd chip) and
// flying away from the centre (what is cut off whole still splits off as bodies), and every body in reach (its bounding
// sphere touches the sphere) is thrown away from the centre at up to `speed`, falling off to nothing at the edge of its
// reach. Bodies held still (static, pinned) only lose matter. The caller notes the undo step.
void MatterSystem_Blast(struct World2d *world, Vector3d centre, float radius, float speed);
// Make the body `id` of `world` undamageable for `seconds` seconds (a nudge: it should hop, not break). Asking again
// restarts the time; with the list full the exemption nearest to ending is replaced.
void MatterSystem_Exempt(struct World2d *world, EntityId id, float seconds);
#endif // MATTER_SYSTEM_H