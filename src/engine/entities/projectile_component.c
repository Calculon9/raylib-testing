#include "entities/projectile_component.h"

// Initialise a projectile component from params. Returns false on a negative pierce count.
bool ProjectileComponent_Initialise(ProjectileComponent *component, const ProjectileComponentParams *params)
{
    if (!component || !params || params->pierce_count < 0)
    {
        return false;
    }

    *component = (ProjectileComponent){
        .owner_id = params->owner_id,
        .pierce_remaining = params->pierce_count};
    // The recent-hit list starts empty (INVALID_ENTITY_ID is not zero, so it is filled explicitly).
    for (int i = 0; i < PROJECTILE_RECENT_HITS; i++)
    {
        component->recent_hits[i] = INVALID_ENTITY_ID;
    }
    return true;
}

// Return whether the component holds a non-negative pierce count.
bool ProjectileComponent_IsValid(const ProjectileComponent *component)
{
    return component && component->pierce_remaining >= 0;
}
