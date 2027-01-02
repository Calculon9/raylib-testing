// MOTOR fields: the selected object's motor (COMP MOTOR card).
#include "system/ui/motor_fields.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "common/common.h"
#include "entities/entity_id.h"
#include "entities/entity_registry.h"
#include "entities/entity_components.h"
#include "system/ui/entity_fields.h"
#include "system/ui/panel_shared.h"
#include "ui/binding.h"
#include "world/universe.h"
// The selected object's attached motor, or NULL when there is no selection or no motor.
// Re-resolved every call: Motor attach/remove invalidates the pointer.
static MotorComponent *MotorFields_Selected(void)
{
    EntityId id = EntityFields_SelectedId();
    return (id != INVALID_ENTITY_ID) ? EntityRegistry_GetMotor(id) : NULL;
}


// DYNAMIC read for one field of the selected object's motor. Returns BIND_NONE when there is no selection or no motor.
BindingValue MotorFields_Query(int key)
{
    const MotorComponent *motor = MotorFields_Selected();
    if (!motor)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    switch (key)
    {
    case MOTOR_FIELD_SPEED:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = motor->speed * DEGREES_PER_RADIAN };
    case MOTOR_FIELD_MAX_TORQUE:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = motor->max_torque };
    default:
        return (BindingValue){ .type = BIND_NONE };
    }
}

// DYNAMIC write for one field of the selected object's motor. The speed is entered in degrees per second and stored in
// radians per second. Rejects (false, the field reverts) a missing motor, a wrong type, a non-finite number, or a value
// the component refuses (MotorComponent_IsValid: a speed beyond MOTOR_MAX_SPEED, a torque outside 0 .. MOTOR_MAX_TORQUE).
bool MotorFields_Write(int key, BindingValue value)
{
    MotorComponent *motor = MotorFields_Selected();
    if (!motor || value.type != BIND_FLOAT || !isfinite(value.as.f))
    {
        return false;
    }
    // Build the candidate and keep it only when the whole component stays valid, so the limits live in one place.
    MotorComponent candidate = *motor;
    switch (key)
    {
    case MOTOR_FIELD_SPEED:
        candidate.speed = value.as.f * RADIANS_PER_DEGREE;
        break;
    case MOTOR_FIELD_MAX_TORQUE:
        candidate.max_torque = value.as.f;
        break;
    default:
        return false;
    }
    if (!MotorComponent_IsValid(&candidate))
    {
        return false;
    }
    *motor = candidate;
    return true;
}
