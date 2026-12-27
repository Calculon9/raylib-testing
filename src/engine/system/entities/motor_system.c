/**********************************************************************************************
 *
 * MOTOR SYSTEM MODULE
 *
 **********************************************************************************************/
#include "system/entities/motor_system.h"
#include "entities/entity_registry.h"
#include "world/world2d.h"
// Add each motor body's torque for one physics step (see the header).
void MotorSystem_Update(World2d *world, float dt)
{
    if (!world || dt <= 0.0f)
    {
        return;
    }
    Body2d *objects = (Body2d *)world->bodies.items;
    for (int object_index = 0; object_index < world->bodies.count; object_index++)
    {
        Body2d *object = &objects[object_index];
        const MotorComponent *motor = EntityRegistry_GetMotor(object->id);
        // A STATIC body never moves; an inactive motor (max_torque 0) does nothing at all.
        if (!MotorComponent_IsActive(motor) || (object->constraints & ENTITY_CONSTRAINT_STATIC))
        {
            continue;
        }
        // The body's current inverse inertia (rebuilt from mass, constraints and geometry; a position-locked body
        // keeps its rotational inertia). A body that cannot turn (no mass, so infinite resistance) is skipped.
        Body2d_RefreshMassProperties(object);
        if (object->inverse_inertia <= 0.0f)
        {
            continue;
        }
        // A moving motor keeps its body awake: wake a sleeper (the motor is about to set it turning), or hold an awake
        // body's sleep timer short of sleeping. A zero-speed motor (a brake) lets the body rest like any other.
        if (motor->speed != 0.0f)
        {
            if (object->status_flags & ENTITY_STATUS_FLAG_SLEEPING)
            {
                Body2d_Wake(object);
            }
            else
            {
                Body2d_HoldSleep(object, dt);
            }
        }
        // Accumulate the torque; Body2d_Integrate turns it into alpha = torque / inertia for this step.
        object->torque += MotorComponent_StepTorque(motor, object->angular_velocity, 1.0f / object->inverse_inertia,
                                                    object->torque, dt);
    }
}
