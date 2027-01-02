/* MOTOR FIELDS MODULE: the selected object's motor (COMP MOTOR card); bound as query and write callbacks by the State Manager panel. */
#ifndef MOTOR_FIELDS_H
#define MOTOR_FIELDS_H
#include <stdbool.h>
#include "ui/binding.h" // BindingValue
// DYNAMIC read for one field of the selected object's motor. Returns BIND_NONE when there is no selection or no motor.
BindingValue MotorFields_Query(int key);
// DYNAMIC write for one field of the selected object's motor. The speed is entered in degrees per second and stored in
// radians per second. Rejects (false, the field reverts) a missing motor, a wrong type, a non-finite number, or a value
// the component refuses (MotorComponent_IsValid: a speed beyond MOTOR_MAX_SPEED, a torque outside 0 .. MOTOR_MAX_TORQUE).
bool MotorFields_Write(int key, BindingValue value);
// Motor field keys for the shared motor query/write pair below.
enum
{
    MOTOR_FIELD_SPEED = 0,      // target speed, shown in degrees per second (stored in radians per second)
    MOTOR_FIELD_MAX_TORQUE = 1, // torque limit in N m (0 = not driving)
};
#endif // MOTOR_FIELDS_H
