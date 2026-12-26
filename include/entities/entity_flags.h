#ifndef ENTITY_FLAGS_H
#define ENTITY_FLAGS_H

// Roles classify entities; collision masks use the same role bitset.
typedef enum EntityRoleFlags
{
    ENTITY_ROLE_NONE = 0,
    ENTITY_ROLE_WALL = 1 << 1,
    ENTITY_ROLE_NEWTONOID = 1 << 2,
    ENTITY_ROLE_PROJECTILE = 1 << 3,
    ENTITY_ROLE_EFFECT = 1 << 4,
    ENTITY_ROLE_CAMERA = 1 << 5,
} EntityRoleFlags;

// Default collision mask for standard entities and solid world boundaries.
#define ENTITY_DEFAULT_COLLISION_ROLE_MASK \
    (ENTITY_ROLE_WALL | ENTITY_ROLE_NEWTONOID | ENTITY_ROLE_PROJECTILE)

// Entity runtime state such as alive or sleeping. Bit 6 is free (the unused CLOCKED flag was removed).
typedef enum EntityStatusFlags
{
    ENTITY_STATUS_FLAG_NONE = 0,
    ENTITY_STATUS_FLAG_ALIVE = 1 << 0,
    ENTITY_STATUS_FLAG_SLEEPING = 1 << 1,
    ENTITY_STATUS_FLAG_WOKEN = 1 << 2, // Transient: woken (loudly) since the last wake pass; lets the wake propagate one hop.
    // Presentation / editor flags. Both are ON for every new entity (see ENTITY_STATUS_DEFAULT_PRESENTATION).
    ENTITY_STATUS_FLAG_VISIBLE = 1 << 3,    // Drawn in the world. Clear to hide a trigger, sensor or marker; it still simulates and
                                            // stays selectable, and its selection highlight still draws, so it can be found and edited.
    ENTITY_STATUS_FLAG_SELECTABLE = 1 << 4, // Pickable by click, hover and marquee. Clear for scenery that should not grab clicks
                                            // (programmatic selection and the entity tree still work).
    ENTITY_STATUS_FLAG_LANDED = 1 << 5,     // Transient: an airborne body reached the ground (z = 0) this physics step. Set and
                                            // cleared by Newtonoid_Integrate; a projectile that lands is consumed (ProjectileSystem_Update).
} EntityStatusFlags;

// The presentation flags every newly created entity starts with. Newtonoid_ConfigureMetadata ORs these into the
// creation flags, so no creation site has to remember them.
#define ENTITY_STATUS_DEFAULT_PRESENTATION (ENTITY_STATUS_FLAG_VISIBLE | ENTITY_STATUS_FLAG_SELECTABLE)

// Capabilities describe gameplay behaviours an entity supports.
typedef enum EntityCapabilityFlags
{
    ENTITY_CAPABILITY_NONE = 0,
    ENTITY_CAPABILITY_DAMAGEABLE = 1 << 0,
    ENTITY_CAPABILITY_VELOCITY_ALIGNED = 1 << 1,
    ENTITY_CAPABILITY_AFFECT_OWNER = 1 << 2,
    ENTITY_CAPABILITY_SENSOR = 1 << 7,
} EntityCapabilityFlags;

// Constraints restrict how an entity participates in physics and contact response.
typedef enum EntityConstraintFlags
{
    ENTITY_CONSTRAINT_NONE = 0,
    // PINNED: translation is locked (inverse mass 0, velocity wiped) but the body keeps its rotational inertia,
    // so it can still spin on the spot. Used by rotors, gears and portals (a fixed pivot or trigger).
    ENTITY_CONSTRAINT_PINNED = 1 << 6,
    ENTITY_CONSTRAINT_NO_CONTACT_RESPONSE = 1 << 8,
    // STATIC: fully immovable scenery such as buildings. No translation AND no rotation: inverse mass and inverse
    // inertia are both 0, velocities are zeroed every step and the body is never integrated or put to sleep.
    // Other bodies collide with it as with a wall. Two static bodies never generate contacts with each other.
    ENTITY_CONSTRAINT_STATIC = 1 << 9,
} EntityConstraintFlags;

#endif