/**********************************************************************************************
 *
 * PORTAL SYSTEM MODULE
 *
 **********************************************************************************************/
#include "system/entities/portal_system.h"
#include "entities/entity_registry.h"
#include "system/command_system.h"
#include "world/universe.h"
#include "world/world3d.h" // 3D bodies as portals and entrants

// Where a portal or an entrant is, whichever kind of object it is (a 2D entity or a 3D body): what the rules and the
// teleport need, so the rest of this module never asks which kind it has.
typedef struct PortalPlace
{
    EntityId world_id;             // The world holding it
    Vector2d position;             // World-local (a body's centre seen from above)
    EntityId parent_id;            // An entity's parent; a body's world (bodies have no parent)
    EntityRoleFlags roles;         // An entity's roles; a body's derived ones (see PortalSystem_IsEntityEligible)
    EntityRoleFlags collision_mask; // An entity's collision role mask (restored after the move); ENTITY_ROLE_NONE for a body
    bool alive;                    // An entity's ALIVE flag; a located body is alive
} PortalPlace;

// Find `id` as a 2D entity or a 3D body and fill *out. False when it is neither.
static bool PortalSystem_Locate(const Universe *universe, EntityId id, PortalPlace *out)
{
    EntityId world_id = INVALID_ENTITY_ID;
    const Newtonoid2d *entity = Universe_GetEntityByID(universe, id, &world_id);
    if (entity)
    {
        *out = (PortalPlace){.world_id = world_id,
                             .position = entity->anchor_position,
                             .parent_id = entity->parent_id,
                             .roles = entity->roles,
                             .collision_mask = entity->collision_role_mask,
                             .alive = (entity->status_flags & ENTITY_STATUS_FLAG_ALIVE) != 0};
        return true;
    }
    World2d *body_world = NULL;
    const Body3d *body = World3d_BodyOfId(id, &body_world);
    if (!body)
    {
        return false;
    }
    // A body carries no role flags: a shot (it has a ProjectileComponent) counts as a PROJECTILE, anything else as a
    // NEWTONOID, the roles a 2D shot and a 2D body have.
    const EntityRoleFlags roles = EntityRegistry_GetProjectile(id) ? ENTITY_ROLE_PROJECTILE : ENTITY_ROLE_NEWTONOID;
    *out = (PortalPlace){.world_id = body_world->grid_space.object.id,
                         .position = {body->position.x, body->position.y},
                         .parent_id = body_world->grid_space.object.id,
                         .roles = roles,
                         .collision_mask = ENTITY_ROLE_NONE,
                         .alive = true};
    return true;
}

// The PortalComponent of a live portal (a 2D entity or a 3D body), or NULL.
static PortalComponent *PortalSystem_LivePortal(EntityId portal_id)
{
    PortalComponent *portal = EntityRegistry_GetPortal(portal_id);
    return (portal && PortalComponent_IsValid(portal) && Universe_FindObject(&G_Universe, portal_id, NULL)) ? portal
                                                                                                          : NULL;
}

// Return whether this portal is currently suppressing re-entry by an entity.
static bool PortalSystem_IsOnCooldown(const PortalComponent *portal, EntityId entity_id)
{
    return portal && portal->cooldown_frames_remaining > 0 &&
           portal->cooldown_entity_id == entity_id;
}

// Apply one side of a portal pair's cooldown state to the entering entity.
static void PortalSystem_StartCooldown(PortalComponent *portal, EntityId entity_id)
{
    if (!portal)
    {
        return;
    }

    portal->cooldown_entity_id = entity_id;
    portal->cooldown_frames_remaining = portal->cooldown_frames;
}

// Count one frame off a portal's cooldown, freeing it for its last entrant when it runs out.
static void PortalSystem_TickCooldown(PortalComponent *portal)
{
    if (!portal || portal->cooldown_frames_remaining <= 0)
    {
        return;
    }
    portal->cooldown_frames_remaining--;
    if (portal->cooldown_frames_remaining == 0)
    {
        portal->cooldown_entity_id = INVALID_ENTITY_ID;
    }
}

// Link two registered portal entities so each endpoint resolves the other as destination.
bool PortalSystem_LinkPair(EntityId first_portal_id, EntityId second_portal_id)
{
    if (first_portal_id == INVALID_ENTITY_ID || second_portal_id == INVALID_ENTITY_ID || first_portal_id == second_portal_id)
    {
        return false;
    }

    PortalComponent *first_component = PortalSystem_LivePortal(first_portal_id);
    PortalComponent *second_component = PortalSystem_LivePortal(second_portal_id);
    if (!first_component || !second_component)
    {
        return false;
    }

    if ((first_component->portal_destination_id != INVALID_ENTITY_ID &&
         first_component->portal_destination_id != second_portal_id) ||
        (second_component->portal_destination_id != INVALID_ENTITY_ID &&
         second_component->portal_destination_id != first_portal_id))
    {
        return false;
    }

    // Store the pair on the portal components and reset both cooldowns.
    first_component->portal_destination_id = second_portal_id;
    second_component->portal_destination_id = first_portal_id;
    first_component->cooldown_entity_id = INVALID_ENTITY_ID;
    second_component->cooldown_entity_id = INVALID_ENTITY_ID;
    first_component->cooldown_frames_remaining = 0;
    second_component->cooldown_frames_remaining = 0;
    return true;
}

// Check the portal and entity rules.
bool PortalSystem_IsEntityEligible(EntityId portal_id, EntityId entrant_id)
{
    const PortalComponent *portal = PortalSystem_LivePortal(portal_id);
    PortalPlace entrant;
    if (!portal || entrant_id == INVALID_ENTITY_ID || entrant_id == portal_id ||
        !PortalSystem_Locate(&G_Universe, entrant_id, &entrant) || !entrant.alive)
    {
        return false;
    }

    if (EntityRegistry_GetPortal(entrant_id) || PortalSystem_IsOnCooldown(portal, entrant_id))
    {
        return false;
    }

    return portal->entrant_roles == ENTITY_ROLE_NONE || (entrant.roles & portal->entrant_roles) != ENTITY_ROLE_NONE;
}

// Update cooldown state for all portal entities in a world. Called once per frame during system updates.
void PortalSystem_Update(World2d *world)
{
    if (!world)
    {
        return;
    }

    Newtonoid2d *objects = (Newtonoid2d *)world->objects.items;
    for (int object_index = 0; object_index < world->objects.count; object_index++)
    {
        PortalSystem_TickCooldown(EntityRegistry_GetPortal(objects[object_index].id));
    }
}

void PortalSystem_UpdateWorld3d(World2d *world)
{
    World3d *w = world ? world->world3d : NULL;
    if (!w)
    {
        return;
    }
    // Cooldowns first, once a frame as in a 2D world, so a teleport requested below starts a full one.
    const Body3d *bodies = World3d_Bodies(w);
    const int body_count = World3d_BodyCount(w);
    for (int i = 0; i < body_count; i++)
    {
        PortalSystem_TickCooldown(EntityRegistry_GetPortal(bodies[i].id));
    }
    // A touch between two bodies that began this frame enters whichever of them is a portal, as a 2D sensor contact
    // does (DispatchSensorTrigger). The teleport is only queued (by id), so nothing here renumbers the bodies.
    int event_count = 0;
    const World3dEvent *events = World3d_Events(w, &event_count);
    for (int i = 0; i < event_count; i++)
    {
        const World3dEvent *e = &events[i];
        if (!e->begin || e->kind != WORLD3D_TOUCH_BODY || e->body < 0 || e->body >= body_count || e->other < 0 ||
            e->other >= body_count)
        {
            continue;
        }
        const EntityId a = bodies[e->body].id;
        const EntityId b = bodies[e->other].id;
        if (EntityRegistry_GetPortal(a))
        {
            PortalSystem_RequestTeleport(world->universe, a, b);
        }
        else if (EntityRegistry_GetPortal(b))
        {
            PortalSystem_RequestTeleport(world->universe, b, a);
        }
    }
}

// Validate a portal entry and defer the same-world or cross-world transfer until the command phase.
PortalTeleportResult PortalSystem_RequestTeleport(Universe *universe, EntityId portal_id, EntityId entity_id)
{
    PortalComponent *portal = PortalSystem_LivePortal(portal_id);
    if (!universe || !portal || !PortalSystem_IsEntityEligible(portal_id, entity_id))
    {
        return PORTAL_TELEPORT_REJECTED;
    }

    // Owning worlds are tracked by stable id and resolved to a World2d only where needed.
    PortalPlace entrant;
    PortalPlace portal_place;
    if (!PortalSystem_Locate(universe, entity_id, &entrant) || !PortalSystem_Locate(universe, portal_id, &portal_place) ||
        portal_place.world_id != entrant.world_id)
    {
        return PORTAL_TELEPORT_REJECTED;
    }

    EntityId destination_portal_id = portal->portal_destination_id;
    if (destination_portal_id == INVALID_ENTITY_ID || destination_portal_id == portal_id)
    {
        return PORTAL_TELEPORT_REJECTED;
    }

    PortalComponent *destination_portal = PortalSystem_LivePortal(destination_portal_id);
    PortalPlace destination;
    if (!destination_portal || !PortalSystem_Locate(universe, destination_portal_id, &destination) ||
        PortalSystem_IsOnCooldown(destination_portal, entity_id))
    {
        return PORTAL_TELEPORT_REJECTED;
    }

    World2d *destination_world = Universe_GetWorldById(universe, destination.world_id);
    // Reject a destination outside the grid or inside an absent cell (a wall).
    if (!destination_world || !Space_IsPointInPresentCell(&destination_world->grid_space.space, destination.position))
    {
        return PORTAL_TELEPORT_REJECTED;
    }

    if (!EnqueueMoveEntity(entity_id, entrant.world_id,
                           destination.world_id,
                           destination.parent_id,
                           destination.position,
                           entrant.collision_mask,
                           false)) // Teleports must not alter the user's selection.
    {
        return PORTAL_TELEPORT_REJECTED;
    }

    PortalSystem_StartCooldown(portal, entity_id);
    PortalSystem_StartCooldown(destination_portal, entity_id);
    return PORTAL_TELEPORT_QUEUED;
}
