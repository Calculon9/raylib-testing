#ifndef ROTOR_ENTITY_H
#define ROTOR_ENTITY_H

#include "physics/body2d.h"

/**********************************************************************************************
 *
 * ROTOR COMPONENT
 *
 * Game-logic state for rotor entities. Rotation is stored in Body2d.angular_velocity; what keeps a rotor\n * turning is a MOTOR component (MotorComponent), not this one.
 *
 **********************************************************************************************/

// Component data for rotor entities. Holds the resolved physics-flag policy so the
// attach/detach lifecycle hooks read a single resolved source rather than re-deriving.
typedef struct RotorComponent
{
    // --- Resolved physics-flag policy (opt-in; copied from RotorComponentParams) ---
    // The create/parse path defaults this to historic behaviour (lock_position=true); the attach
    // path may opt out to leave the body movable.
    bool lock_position;           // true: attach locks the body in place (PINNED).
} RotorComponent;

// Configurable rotor component values supplied by a prefab or caller.
typedef struct RotorComponentParams
{
    // --- Opt-in physics-flag policy (default to historic behaviour on the create path) ---
    // The create/parse path must set lock_position=true explicitly (C zero-initialises omitted
    // fields to false), preserving today's locked rotor.
    bool lock_position;           // true: attaching the rotor locks the body's position.
} RotorComponentParams;

// Create an allocated rotor entity from the supplied creation parameters.
Body2d *RotorEntity_Create(const Body2dParams *params);

// Initialise rotor component state from caller/prefab-configurable values. Seeds the
// resolved physics-flag policy (position lock) so the attach lifecycle hook
// and detach release rule read a single resolved source. Mirrors GearComponent_Initialise.
bool RotorComponent_Initialise(RotorComponent *component, const RotorComponentParams *params);

#endif
