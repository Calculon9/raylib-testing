/**********************************************************************************************
 *
 * MOTOR SYSTEM MODULE
 *
 * Drives every 2D body that carries a MotorComponent towards its target angular velocity.
 *
 * WHERE IT RUNS. World2d_Update calls MotorSystem_Update with the physics step BEFORE the physics job, so
 * the order of one step is: motors (add torque) -> gears (couple driven gears to their drivers) ->
 * Body2d_Integrate (alpha = torque / inertia, omega += alpha * dt, advance the angle) -> contact
 * detection and solve (contacts and walls change angular_velocity). The motor writes into the body's
 * torque accumulator, the same path any other torque takes, rather than setting angular_velocity
 * directly, for three reasons: the contact solve still runs after the motor and so can resist it (an
 * obstacle slows or stalls the body, which then needs the next step's torque to recover); the motor's
 * impulse per step is bounded by max_torque * dt through the body's own inertia; and the sleep rules
 * already treat a non-zero torque as "not at rest" (Body2d_Integrate).
 *
 **********************************************************************************************/
#ifndef MOTOR_SYSTEM_H
#define MOTOR_SYSTEM_H
typedef struct World2d World2d;
// Add each motor body's torque for one physics step of `dt` seconds (see the header comment for the order of the step).
// A motor body that is asleep is woken (loud wake, as it starts to move whatever rests on it); one that is awake is held
// just short of sleeping, so a slow motor (below the sleep speed) is not put to sleep and stopped between steps.
void MotorSystem_Update(World2d *world, float dt);
#endif
