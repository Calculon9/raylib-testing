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
    float lifetime_remaining;                     // Seconds until the projectile expires (ticked by ProjectileSystem_Update; 0 = no expiry, e.g. a component attached from COMP)
    EntityId recent_hits[PROJECTILE_RECENT_HITS]; // Targets already hit (reserved for piercing; not exercised yet).
    int template_id;                              // Projectile template (index into the runtime template table) this was fired from; 0 = bolt
} ProjectileComponent;

typedef struct ProjectileComponentParams
{
    EntityId owner_id;
    int pierce_count;
    float lifetime_seconds; // Seconds the projectile lives (>= 0, finite; 0 = never expires); copied to lifetime_remaining at spawn
    int template_id;        // Template index recorded on the component (>= 0; the caller sets it at spawn, 0 = bolt for COMP ADD)
} ProjectileComponentParams;

// Initialise a projectile component from params. Returns false on a negative pierce count or a negative or non-finite lifetime.
bool ProjectileComponent_Initialise(ProjectileComponent *component, const ProjectileComponentParams *params);

// Return whether the component holds a non-negative pierce count and a finite non-negative remaining lifetime.
bool ProjectileComponent_IsValid(const ProjectileComponent *component);

#endif
