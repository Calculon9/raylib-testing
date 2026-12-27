#ifndef MOTOR_COMPONENT_H
#define MOTOR_COMPONENT_H
#include <stdbool.h>
/**********************************************************************************************
 *
 * MOTOR COMPONENT
 *
 * A motor turns a body towards a TARGET angular velocity (`speed`) using at most `max_torque`.
 * Each physics step MotorSystem_Update adds the torque that would reach the target within that
 * step, clamped to +/- max_torque, so the angular impulse per step never exceeds max_torque * dt.
 * It therefore reaches its speed (in I * speed / max_torque seconds, I being the body's moment of
 * inertia), then holds it against any load up to max_torque; a heavier load or an obstacle slows or
 * stalls the body below the target. It is NOT a constant-power drive: the available torque is the
 * same at any speed.
 *
 * The component is kind-neutral data: it says nothing about gears or rotors. A gear train's DRIVER
 * is simply a gear that has a motor (max_torque > 0); a rotor spins because it has one. It works on
 * 2D bodies only for now (EntityComponent_AppliesTo): a 3D body would need a 3D motor system that
 * drives angular velocity about an axis (a vector axis in the component, a world-space torque through
 * Body3d's inverse inertia basis, and the 3D sleep rules); the component's speed / max_torque
 * fields would carry over unchanged.
 *
 * Units: speed in radians per second (shown and entered in degrees per second in the COMP tab),
 * max_torque in newton metres (N m).
 *
 **********************************************************************************************/
// Default target speed: 2 rad/s, the spin that rotors and gears were seeded with before motors existed.
#define MOTOR_DEFAULT_SPEED 2.0f
// Default maximum torque (N m). Old scenes' auto-spinning rotors and driver gears migrate to this. The old seed set the
// spin instantly, so the value must bring a normal body to speed within a few steps: a body of inertia I reaches
// `speed` in I * speed / max_torque seconds. Gears and rotors in scenes have inertia of order 0.1 to 10 (mass of about 1
// and radius of about 0.5 to 3 units), so 1000 N m reaches 2 rad/s in at most 0.02 s (about one step at 60 Hz).
#define MOTOR_DEFAULT_MAX_TORQUE 1000.0f
// Largest speed (rad/s) and torque (N m) a motor accepts: keeps entered values finite and the step arithmetic exact enough.
#define MOTOR_MAX_SPEED 1000.0f
#define MOTOR_MAX_TORQUE 1.0e7f
// Component data for motor entities.
typedef struct MotorComponent
{
    float speed;      // Target angular velocity in rad/s; the sign is the direction (positive = counter-clockwise).
    float max_torque; // Largest torque the motor applies, in N m (>= 0). 0 = not driving: the motor does nothing.
} MotorComponent;
// Configurable motor values supplied by a prefab, a migration or the COMP card's defaults.
typedef struct MotorComponentParams
{
    float speed;      // Target angular velocity in rad/s (|speed| <= MOTOR_MAX_SPEED).
    float max_torque; // Maximum torque in N m (0 .. MOTOR_MAX_TORQUE).
} MotorComponentParams;
// The values a new motor starts with: MOTOR_DEFAULT_SPEED and MOTOR_DEFAULT_MAX_TORQUE.
MotorComponentParams MotorComponent_DefaultParams(void);
// Initialise a motor from params. Returns false when a value is not finite or is out of range (see the limits above).
bool MotorComponent_Initialise(MotorComponent *component, const MotorComponentParams *params);
// Return whether the component holds values MotorComponent_Initialise would accept.
bool MotorComponent_IsValid(const MotorComponent *component);
// Whether the motor drives its body: it exists and has a positive max_torque.
bool MotorComponent_IsActive(const MotorComponent *component);
// The torque (N m) a motor adds this step to move a body of `inertia` (kg m^2) and angular velocity `angular_velocity`
// towards its speed within `dt` seconds: the torque that would reach the speed exactly, taking `external_torque`
// (what is already accumulated on the body, a load or a nudge) into account, clamped to +/- max_torque. Zero for an
// inactive motor, a non-positive inertia or dt.
float MotorComponent_StepTorque(const MotorComponent *component, float angular_velocity, float inertia,
                                float external_torque, float dt);
#endif
