#include <math.h>

#include "entities/damage.h"

// Initialise a damage component from params. Returns false when the amount is not finite and positive.
bool DamageComponent_Initialise(DamageComponent *component, const DamageComponentParams *params)
{
    if (!component || !params || !isfinite(params->amount) || params->amount <= 0.0f ||
        params->type < 0 || params->type >= DAMAGE_TYPE_COUNT)
    {
        return false;
    }

    *component = (DamageComponent){.amount = params->amount, .type = params->type};
    return true;
}

// Return whether the component holds a finite, positive amount and a known type.
bool DamageComponent_IsValid(const DamageComponent *component)
{
    return component && isfinite(component->amount) && component->amount > 0.0f &&
           component->type >= 0 && component->type < DAMAGE_TYPE_COUNT;
}
