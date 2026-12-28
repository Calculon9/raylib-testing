#include <math.h>
#include "entities/motor.h"
#include "math/helpers.h" // ClampFloat
// The values a new motor starts with.
MotorComponentParams MotorComponent_DefaultParams(void)
{
    return (MotorComponentParams){.speed = MOTOR_DEFAULT_SPEED, .max_torque = MOTOR_DEFAULT_MAX_TORQUE};
}
// True when both values are finite and in range (shared by Initialise and IsValid, so the two can never disagree).
static bool MotorValuesValid(float speed, float max_torque)
{
    return isfinite(speed) && fabsf(speed) <= MOTOR_MAX_SPEED && isfinite(max_torque) && max_torque >= 0.0f &&
           max_torque <= MOTOR_MAX_TORQUE;
}
// Initialise a motor from params. Returns false when a value is out of range (see the header).
bool MotorComponent_Initialise(MotorComponent *component, const MotorComponentParams *params)
{
    if (!component || !params || !MotorValuesValid(params->speed, params->max_torque))
    {
        return false;
    }
    *component = (MotorComponent){.speed = params->speed, .max_torque = params->max_torque};
    return true;
}
// Return whether the component holds values MotorComponent_Initialise would accept.
bool MotorComponent_IsValid(const MotorComponent *component)
{
    return component && MotorValuesValid(component->speed, component->max_torque);
}
// Whether the motor drives its body (a positive max_torque).
bool MotorComponent_IsActive(const MotorComponent *component)
{
    return component && component->max_torque > 0.0f;
}
// The torque this step. Body2d_Integrate turns an accumulated torque into alpha = torque / inertia and advances
// omega += alpha * dt, so the torque that lands on `speed` exactly is inertia * (speed - omega) / dt. Whatever torque is
// already on the body is part of the same step's net torque, so it is subtracted: a constant opposing load is then
// cancelled while the motor has the headroom, and the body holds its speed. The result is clamped to the motor's limit.
float MotorComponent_StepTorque(const MotorComponent *component, float angular_velocity, float inertia,
                                float external_torque, float dt)
{
    if (!MotorComponent_IsActive(component) || inertia <= 0.0f || dt <= 0.0f)
    {
        return 0.0f;
    }
    const float wanted = (inertia * (component->speed - angular_velocity) / dt) - external_torque;
    return ClampFloat(wanted, -component->max_torque, component->max_torque);
}
