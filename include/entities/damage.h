#ifndef DAMAGE_COMPONENT_H
#define DAMAGE_COMPONENT_H

#include <stdbool.h>

// Damage categories. Reserved for future resistances; only PHYSICAL is used today.
typedef enum DamageType
{
    DAMAGE_TYPE_PHYSICAL = 0,
    DAMAGE_TYPE_COUNT
} DamageType;

// Held only by damage dealers (the "give" side). HealthComponent is the receive side.
typedef struct DamageComponent
{
    float amount;     // Health removed per hit (> 0).
    DamageType type;  // Damage category (PHYSICAL only for now).
} DamageComponent;

typedef struct DamageComponentParams
{
    float amount;
    DamageType type;
} DamageComponentParams;

// Initialise a damage component from params. Returns false when the amount is not finite and positive.
bool DamageComponent_Initialise(DamageComponent *component, const DamageComponentParams *params);

// Return whether the component holds a finite, positive amount and a known type.
bool DamageComponent_IsValid(const DamageComponent *component);

#endif
