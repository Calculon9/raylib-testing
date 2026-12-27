// Motor check (MotorComponent, MotorSystem_Update with the real Body2d_Integrate): a motor reaches its target speed and
// holds it, its angular impulse per step is limited by max_torque * dt, a zero torque limit does nothing, a load that
// exceeds the limit stalls the body below the target, and a motor keeps its body awake. The entity registry is stubbed (the
// motor components live in a table here), so no world, window or registry is needed.
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_motor; see tools/run_tests.ps1).
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "entities/motor.h"
#include "system/entities/motor_system.h"
#include "world/world2d.h"
static int s_failures = 0;
#define CHECK(cond)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(cond))                                                                                                   \
        {                                                                                                              \
            printf("FAIL line %d: %s\n", __LINE__, #cond);                                                             \
            s_failures++;                                                                                              \
        }                                                                                                              \
    } while (0)
// A step of 1/60 s, the engine's usual frame time.
#define STEP (1.0f / 60.0f)
//----------------------------------------------------------------------------------
// Registry stub: the body with id 1 has motor s_motor while s_has_motor is set.
//----------------------------------------------------------------------------------
static MotorComponent s_motor;
static bool s_has_motor;
// The stubbed registry lookup motor_system.c calls.
MotorComponent *EntityRegistry_GetMotor(EntityId entity_id)
{
    return (entity_id == 1 && s_has_motor) ? &s_motor : NULL;
}
// A unit-mass-density square body (id 1) of the given mass, with no gravity or motion.
static Body2d MakeBody(float mass)
{
    ColourRgba colour = {0}; // The colour is irrelevant to the physics
    Body2d body = Body2d_MakeSymmetric(4, 0.5f, colour, mass, (Vector2d){0.0f, 0.0f},
                                       (Vector2d){0.0f, 0.0f}, (Vector2d){0.0f, 0.0f});
    body.id = 1;
    Body2d_RefreshMassProperties(&body);
    return body;
}
// Install a motor of `speed` (rad/s) and `max_torque` (N m) on body id 1.
static void SetMotor(float speed, float max_torque)
{
    s_motor = (MotorComponent){.speed = speed, .max_torque = max_torque};
    s_has_motor = true;
}
// One physics step as the engine orders it for a motor body: the motor adds its torque, then the body integrates.
static void Step(World2d *world, Body2d *body)
{
    MotorSystem_Update(world, STEP);
    Body2d_Integrate(body, STEP, 0.0f);
}
int main(void)
{
    Body2d body = MakeBody(2.0f);
    World2d world;
    memset(&world, 0, sizeof world);
    world.bodies.items = &body;
    world.bodies.count = 1;
    const float inertia = body.inertia;
    CHECK(inertia > 0.0f);

    // 1. Component rules: defaults valid, a negative torque / non-finite speed refused, torque 0 inactive.
    {
        MotorComponent motor;
        MotorComponentParams params = MotorComponent_DefaultParams();
        CHECK(MotorComponent_Initialise(&motor, &params) && MotorComponent_IsActive(&motor));
        params.max_torque = -1.0f;
        CHECK(!MotorComponent_Initialise(&motor, &params));
        params = (MotorComponentParams){.speed = NAN, .max_torque = 1.0f};
        CHECK(!MotorComponent_Initialise(&motor, &params));
        params = (MotorComponentParams){.speed = 1.0f, .max_torque = 0.0f};
        CHECK(MotorComponent_Initialise(&motor, &params) && !MotorComponent_IsActive(&motor));
    }

    // 2. A strong motor on a free body reaches its target speed in one step, then holds it.
    SetMotor(3.0f, 1000.0f);
    Step(&world, &body);
    CHECK(fabsf(body.angular_velocity - 3.0f) < 1e-3f);
    for (int i = 0; i < 120; i++)
    {
        Step(&world, &body);
    }
    CHECK(fabsf(body.angular_velocity - 3.0f) < 1e-3f);
    // The motor adds no linear motion.
    CHECK(body.velocity.x == 0.0f && body.velocity.y == 0.0f);

    // 3. A weak motor is limited to max_torque * dt of impulse per step: it takes I * speed / max_torque seconds
    // (0.5 s here), rises linearly (half speed after half the time) and never overshoots.
    body = MakeBody(2.0f);
    world.bodies.items = &body;
    const float speed = 4.0f;
    SetMotor(speed, inertia * speed / 0.5f);
    for (int i = 0; i < 15; i++)
    {
        Step(&world, &body);
    }
    CHECK(fabsf(body.angular_velocity - speed * 0.5f) < 0.02f);
    float peak = 0.0f;
    for (int i = 0; i < 60; i++)
    {
        Step(&world, &body);
        peak = fmaxf(peak, body.angular_velocity);
    }
    CHECK(fabsf(body.angular_velocity - speed) < 1e-3f);
    CHECK(peak <= speed + 1e-3f);
    // Reversing the target: it takes the same limited impulse to go through zero to -speed.
    s_motor.speed = -speed;
    for (int i = 0; i < 15; i++)
    {
        Step(&world, &body);
    }
    CHECK(body.angular_velocity < speed && body.angular_velocity > -speed);

    // 4. max_torque 0 does nothing; so does a body with no motor component.
    body = MakeBody(2.0f);
    world.bodies.items = &body;
    SetMotor(5.0f, 0.0f);
    for (int i = 0; i < 60; i++)
    {
        Step(&world, &body);
    }
    CHECK(body.angular_velocity == 0.0f);
    s_has_motor = false;
    for (int i = 0; i < 60; i++)
    {
        Step(&world, &body);
    }
    CHECK(body.angular_velocity == 0.0f);

    // 5. Against a load. A constant opposing torque below the limit is cancelled: the body still holds its speed.
    body = MakeBody(2.0f);
    world.bodies.items = &body;
    SetMotor(2.0f, 100.0f);
    for (int i = 0; i < 120; i++)
    {
        body.torque = -5.0f; // The load, applied before the motor each step
        Step(&world, &body);
    }
    CHECK(fabsf(body.angular_velocity - 2.0f) < 1e-3f);
    // A viscous load (torque = -c * omega) larger than the limit can carry stalls the body below the target at
    // omega = max_torque / c: here 8 / 2 = 4 rad/s against a target of 10.
    body = MakeBody(2.0f);
    world.bodies.items = &body;
    SetMotor(10.0f, 8.0f);
    for (int i = 0; i < 1200; i++)
    {
        body.torque = -2.0f * body.angular_velocity;
        Step(&world, &body);
    }
    CHECK(fabsf(body.angular_velocity - 4.0f) < 0.05f);
    CHECK(body.angular_velocity < 10.0f);
    // The same limit with a bigger load (c = 4) settles lower (2 rad/s): the stall point follows the torque budget.
    body = MakeBody(2.0f);
    world.bodies.items = &body;
    for (int i = 0; i < 1200; i++)
    {
        body.torque = -4.0f * body.angular_velocity;
        Step(&world, &body);
    }
    CHECK(fabsf(body.angular_velocity - 2.0f) < 0.05f);
    // A load that stops the body (an obstacle: the solver resets omega to 0 after every step) leaves it stalled, and
    // each step the motor re-applies only max_torque * dt of impulse.
    body = MakeBody(2.0f);
    world.bodies.items = &body;
    for (int i = 0; i < 30; i++)
    {
        Step(&world, &body);
        CHECK(body.angular_velocity <= 8.0f * STEP / inertia + 1e-4f);
        body.angular_velocity = 0.0f;
    }

    // 6. A motor keeps its body awake. A sleeping motor body is woken; a slow motor (below the sleep speed of about
    // 0.45 rad/s) is not put to sleep and stopped, even after much longer than the 0.3 s sleep timer.
    body = MakeBody(2.0f);
    world.bodies.items = &body;
    SetMotor(0.2f, 1000.0f);
    Body2d_Sleep(&body);
    CHECK(body.status_flags & ENTITY_STATUS_FLAG_SLEEPING);
    Step(&world, &body);
    CHECK(!(body.status_flags & ENTITY_STATUS_FLAG_SLEEPING));
    for (int i = 0; i < 300; i++)
    {
        Step(&world, &body);
    }
    CHECK(!(body.status_flags & ENTITY_STATUS_FLAG_SLEEPING));
    CHECK(fabsf(body.angular_velocity - 0.2f) < 1e-3f);

    ClearLArray(&body.surface.surface_vectors);
    if (s_failures == 0)
    {
        printf("motor: all checks passed\n");
        return 0;
    }
    printf("motor: %d check(s) failed\n", s_failures);
    return 1;
}
