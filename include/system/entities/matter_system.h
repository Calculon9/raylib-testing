/**********************************************************************************************
 *
 * MATTER SYSTEM MODULE
 *
 * The destruction step of the destructible MATTER bodies (world/matter_body3d.h) of a 3D world. Each frame it works in two
 * calls, because the touch events of World3d_Update are indexed by body and the indices go stale when a body is removed:
 *   1. MatterSystem_ReadHits, straight after the update: turns every hard enough begin touch on a matter body into an
 *      id-based MatterHit (world/matter_debris.h), leaving out bodies that are exempt.
 *   2. MatterSystem_UpdateWorld3d, later in the frame: ages the exemptions, applies the stored hits (impact energy to a
 *      removal radius, then MatterBody3d_RemoveInRadius, which splits the body and makes debris), and moves the particles.
 * Bodies without a MatterComponent are never touched.
 *
 **********************************************************************************************/
#ifndef MATTER_SYSTEM_H
#define MATTER_SYSTEM_H
#include "entities/entity_id.h"
#include "math/cvectors2d.h" // Vector3d
struct World;
struct World2d;
struct World3d;
// Read the touch events of the 3D world's last update into its list of hits (a begin touch with a closing speed of at
// least MATTER_HIT_MIN_SPEED on a matter body that is not exempt, one hit per damaged body; a body-body touch can damage
// both). They join the hits still waiting from the last update (see MATTER_HIT_BUDGET_SECONDS); hits beyond
// MATTER_MAX_HITS are dropped.
void MatterSystem_ReadHits(struct World3d *world);
// Time one update may spend applying hits (MatterSystem_UpdateWorld3d / _UpdateWorld2d). The hits are applied in order
// until it is spent (always at least one); the rest wait for the next update, so a burst of impacts is spread over a
// few frames instead of stalling one. Each object broken in the update is rebuilt once, after its hits.
#define MATTER_HIT_BUDGET_SECONDS 0.004
// Apply the hits read by MatterSystem_ReadHits within MATTER_HIT_BUDGET_SECONDS (the rest wait for the next update), each
// broken body rebuilt once at the end, then step the world's particles by `dt` seconds under the world's gravity.
// For a hit: with m the touch's effective mass and v its speed, the energy 0.5 m v^2 over the substance's hardness times a
// cell's volume is the number of cells' worth of matter N (below 1 removes nothing), and the radius is
// cell_size * cbrt(3N / 4pi) * (1 + MATTER_SHATTER_GAIN * brittleness), at most MATTER_MAX_RADIUS_CELLS cells; the centre is
// the contact point moved half a cell into the body.
void MatterSystem_UpdateWorld3d(struct World3d *world, float dt);
// Make the debris and particles of the earlier frames' breaks in `world` (3D or 2D): a break leaves its removed matter
// for the next frame (world/matter_debris.h, DEFERRED FRAGMENTS). Called once a frame for every world, paused or not, so
// a blast in a paused world still shows its debris a frame later.
void MatterSystem_FinishBreaks(struct World *world);
// Most bodies one blast reaches (the first in body order; the rest are left alone). The Blast tool's radius and speed
// are tool settings (GRAPHICS_TOOL_BLAST_RADIUS / _SPEED in system/graphics_settings.h), set from its right-click card.
#define MATTER_BLAST_MAX_BODIES 64
// A blast in `world` at `centre` (world-local): every matter body within `radius` of it loses the matter cells inside
// the sphere, pulverised (MatterBody3d_RemoveInRadius at MATTER_BLAST_SEVERITY: mostly single cells, the odd chip) and
// flying away from the centre (what is cut off whole still splits off as bodies), and every body in reach (its bounding
// sphere touches the sphere) is thrown away from the centre at up to `speed`, falling off to nothing at the edge of its
// reach. Bodies held still (static, pinned) only lose matter. The caller notes the undo step. In a 2D world the same
// for its 2D entities: matter entities lose the cells in the disc round the centre's x and y (MatterBody2d_RemoveInRadius)
// and every entity in reach is thrown away from it across the plane.
void MatterSystem_Blast(struct World *world, Vector3d centre, float radius, float speed);
// The same destruction step for the 2D MATTER entities of a 2D world (world/matter_body2d.h), in its own two calls:
//   MatterSystem_ReadHits2d, inside World2d_Update after contact detection and before the solve: every cached contact
//     touching a matter entity with a closing speed (from the bodies' velocities at the contact point, before the solve)
//     of at least MATTER_HIT_MIN_SPEED becomes a hit on it (both sides of an entity pair), unless it is exempt.
//   MatterSystem_UpdateWorld2d, after World2d_Update: ages the exemptions, applies the hits as MatterSystem_UpdateWorld3d
//     does except that the removal is a disc in the plane (radius cell_size * sqrt(N / pi) * (1 + MATTER_SHATTER_GAIN
//     * brittleness)), and moves the world's particles (they fall back to the ground under its height gravity).
// Nothing is made until a 2D world has a matter entity that is hit.
void MatterSystem_ReadHits2d(struct World2d *world);
void MatterSystem_UpdateWorld2d(struct World2d *world, float dt);
// Make the body `id` of `world` undamageable for `seconds` seconds (a nudge: it should hop, not break). Asking again
// restarts the time; with the list full the exemption nearest to ending is replaced.
void MatterSystem_Exempt(struct World *world, EntityId id, float seconds);
#endif // MATTER_SYSTEM_H