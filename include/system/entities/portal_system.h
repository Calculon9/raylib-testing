/**********************************************************************************************
 *
 * PORTAL SYSTEM MODULE
 *
 * Governs portal entity behaviour, linking, and teleportation mechanics. Portals are
 * entities with sensor collision that can teleport entering entities to linked destinations.
 *
 * Both kinds of object take part: a portal or an entrant may be a 2D entity or a 3D body (world3d.h), as both are
 * entity ids with components. A teleport is a CMD_MOVE_ENTITY, which changes the entrant's form when the destination
 * portal is in a world of the other kind. 2D worlds trigger portals from sensor contacts (world2d_physics.c); 3D worlds
 * from their touch events (PortalSystem_UpdateWorld3d).
 *
 **********************************************************************************************/
#ifndef PORTAL_SYSTEM_H
#define PORTAL_SYSTEM_H

#include <stdbool.h>
#include "entities/entity_id.h"
#include "entities/portal.h"

typedef struct World World;
typedef struct World2d World2d;
typedef struct World3d World3d;
typedef struct Universe Universe;

// Portal teleportation result codes for RequestTeleport operations.
typedef enum PortalTeleportResult
{
    PORTAL_TELEPORT_REJECTED = 0,
    PORTAL_TELEPORT_QUEUED = 1
} PortalTeleportResult;

// Link two live portals (2D entities or 3D bodies with a PortalComponent) so each endpoint resolves the other as
// destination.
bool PortalSystem_LinkPair(EntityId first_portal_id, EntityId second_portal_id);

// Check the portal and entrant rules that are independent of world ownership: the entrant is a live object other
// than the portal, is not itself a portal, is not on the portal's cooldown, and has one of the portal's entrant roles
// (a 3D body's roles are its own flags, as an entity's are).
bool PortalSystem_IsEntityEligible(EntityId portal_id, EntityId entrant_id);

// Update cooldown state for all portal entities in a world. Called once per frame during system updates.
void PortalSystem_Update(World2d *world);

// The portal work of a 3D world for the frame, after World3d_Update and before anything removes bodies (event indices
// name body indices): tick its body portals' cooldowns, and request a teleport for every touch that began between a
// body portal and another body.
void PortalSystem_UpdateWorld3d(World3d *world);

// Validate a portal entry and defer the same-world or cross-world transfer until the command phase.
PortalTeleportResult PortalSystem_RequestTeleport(Universe *universe, EntityId portal_id, EntityId entity_id);

#endif
