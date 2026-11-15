#ifndef PROJECTILE_COMPONENT_H
#define PROJECTILE_COMPONENT_H

#include <stdbool.h>

#include "entities/entity_id.h"

// Number of recently hit targets a piercing projectile remembers (declared for later use; unused for now).
#define PROJECTILE_RECENT_HITS 4

// Per-projectile data. Physics identity stays on Newtonoid2d (ENTITY_ROLE_PROJECTILE, role mask, capabilities).
typedef struct ProjectileComponent
{
    EntityId owner_id;                            // Shooter. A projectile skips its owner unless AFFECT_OWNER is set.
    int pierce_remaining;                         // Further damaging hits survived. 0 = consumed on the first hit.
    EntityId recent_hits[PROJECTILE_RECENT_HITS]; // Targets already hit (reserved for piercing; not exercised yet).
} ProjectileComponent;

typedef struct ProjectileComponentParams
{
    EntityId owner_id;
    int pierce_count;
} ProjectileComponentParams;

// Initialise a projectile component from params. Returns false on a negative pierce count.
bool ProjectileComponent_Initialise(ProjectileComponent *component, const ProjectileComponentParams *params);

// Return whether the component holds a non-negative pierce count.
bool ProjectileComponent_IsValid(const ProjectileComponent *component);

#endif
