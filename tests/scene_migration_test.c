// Scene migration check (SceneMigrate, schema 5 -> 6): spin became a MOTOR component. An old driver gear (is_driver,
// drive_angular_velocity) and an auto-spinning rotor (auto_spin, spin_rate; 2.0 rad/s when the rate is not positive)
// load as motors with those speeds; a gear that was not a driver gets none; the old keys are gone afterwards.
// Only the migration is linked (scene_migrations.c, the sun it also migrates, cJSON), so no world or registry is needed.
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_scene_migration; see tools/run_tests.ps1).
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "entities/motor.h"
#include "persistence/scene_internal.h"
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
// The loader's failure recorder, which scene_migrations.c calls (the real one lives in scene_load.c).
bool SceneLoad_Fail(SceneLoadCtx *ctx, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vsnprintf(ctx->error, sizeof ctx->error, fmt, args);
    va_end(args);
    return false;
}
// The "components" object of entity `index` of the root world.
static cJSON *ComponentsOf(const cJSON *root, int index)
{
    const cJSON *world = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(root, "worlds"), 0);
    cJSON *entity = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(world, "entities"), index);
    return cJSON_GetObjectItemCaseSensitive(entity, "components");
}
// Whether `motor` is a valid motor object of speed `speed` and the default torque limit (checked through the component's own rules).
static bool IsMotorOf(const cJSON *motor, float speed)
{
    const cJSON *s = cJSON_GetObjectItemCaseSensitive(motor, "speed");
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(motor, "max_torque");
    MotorComponent probe;
    const MotorComponentParams params = {.speed = cJSON_IsNumber(s) ? (float)s->valuedouble : NAN,
                                         .max_torque = cJSON_IsNumber(t) ? (float)t->valuedouble : NAN};
    return cJSON_IsNumber(s) && cJSON_IsNumber(t) && MotorComponent_Initialise(&probe, &params) &&
           fabsf(probe.speed - speed) < 1e-6f && probe.max_torque == MOTOR_DEFAULT_MAX_TORQUE;
}
int main(void)
{
    // A schema 5 scene with five entities: a driver gear (1.5 rad/s), a gear that is not a driver, an auto-spinning rotor
    // with a rate of 0 (-> 2.0), a rotor with spin_rate 3 and one with auto_spin off, and a plain entity.
    static const char *s_old =
        "{\"schema_version\":5,\"worlds\":[{\"sid\":1,\"engine\":\"2d\",\"entities\":["
        "{\"sid\":2,\"components\":{\"gear\":{\"tooth_count\":12,\"module\":0.1,\"is_driver\":true,"
        "\"drive_angular_velocity\":1.5,\"lock_position\":true,\"auto_spin\":true,\"spin_rate\":0,\"rotation_sign\":1}}},"
        "{\"sid\":3,\"components\":{\"gear\":{\"tooth_count\":18,\"module\":0.1,\"is_driver\":false,"
        "\"drive_angular_velocity\":0,\"lock_position\":true,\"auto_spin\":true,\"spin_rate\":0,\"rotation_sign\":-1}}},"
        "{\"sid\":4,\"components\":{\"rotor\":{\"lock_position\":true,\"auto_spin\":true,\"spin_rate\":0}}},"
        "{\"sid\":5,\"components\":{\"rotor\":{\"lock_position\":true,\"auto_spin\":true,\"spin_rate\":3}}},"
        "{\"sid\":6,\"components\":{\"rotor\":{\"lock_position\":true,\"auto_spin\":false,\"spin_rate\":0}}},"
        "{\"sid\":7}]}]}";
    cJSON *root = cJSON_Parse(s_old);
    CHECK(root != NULL);
    SceneLoadCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    CHECK(SceneMigrate(&ctx, root, 5));

    // Driver gear: a motor at its drive_angular_velocity; old keys removed, meshing keys kept.
    cJSON *gear = cJSON_GetObjectItemCaseSensitive(ComponentsOf(root, 0), "gear");
    CHECK(IsMotorOf(cJSON_GetObjectItemCaseSensitive(ComponentsOf(root, 0), "motor"), 1.5f));
    CHECK(!cJSON_GetObjectItemCaseSensitive(gear, "is_driver") && !cJSON_GetObjectItemCaseSensitive(gear, "drive_angular_velocity") &&
          !cJSON_GetObjectItemCaseSensitive(gear, "auto_spin") && !cJSON_GetObjectItemCaseSensitive(gear, "spin_rate"));
    CHECK(cJSON_GetObjectItemCaseSensitive(gear, "tooth_count")->valueint == 12 && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(gear, "lock_position")));
    // A gear that was not a driver gets no motor (and loses the old keys).
    CHECK(!cJSON_GetObjectItemCaseSensitive(ComponentsOf(root, 1), "motor"));
    CHECK(!cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(ComponentsOf(root, 1), "gear"), "is_driver"));
    // Rotors: spin_rate 0 -> 2.0 rad/s, spin_rate 3 -> 3, auto_spin off -> no motor.
    CHECK(IsMotorOf(cJSON_GetObjectItemCaseSensitive(ComponentsOf(root, 2), "motor"), 2.0f));
    CHECK(IsMotorOf(cJSON_GetObjectItemCaseSensitive(ComponentsOf(root, 3), "motor"), 3.0f));
    CHECK(!cJSON_GetObjectItemCaseSensitive(ComponentsOf(root, 4), "motor"));
    cJSON *rotor = cJSON_GetObjectItemCaseSensitive(ComponentsOf(root, 2), "rotor");
    CHECK(!cJSON_GetObjectItemCaseSensitive(rotor, "auto_spin") && !cJSON_GetObjectItemCaseSensitive(rotor, "spin_rate") &&
          cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(rotor, "lock_position")));
    // The plain entity is untouched (it has no components object at all).
    CHECK(ComponentsOf(root, 5) == NULL);
    cJSON_Delete(root);

    // A driver gear with drive_angular_velocity 0 spins at the historic 2.0 rad/s seed; a file already at schema 6 is left alone.
    root = cJSON_Parse("{\"schema_version\":5,\"worlds\":[{\"sid\":1,\"engine\":\"2d\",\"entities\":["
                       "{\"sid\":2,\"components\":{\"gear\":{\"tooth_count\":12,\"module\":0.1,\"is_driver\":true}}}]}]}");
    CHECK(SceneMigrate(&ctx, root, 5));
    CHECK(IsMotorOf(cJSON_GetObjectItemCaseSensitive(ComponentsOf(root, 0), "motor"), 2.0f));
    cJSON_Delete(root);
    root = cJSON_Parse("{\"schema_version\":6,\"worlds\":[{\"sid\":1,\"engine\":\"2d\",\"entities\":["
                       "{\"sid\":2,\"components\":{\"rotor\":{\"lock_position\":true,\"auto_spin\":true}}}]}]}");
    CHECK(SceneMigrate(&ctx, root, 6));
    CHECK(!cJSON_GetObjectItemCaseSensitive(ComponentsOf(root, 0), "motor"));
    cJSON_Delete(root);

    // An older file (schema 4) passes through the same step.
    root = cJSON_Parse("{\"schema_version\":4,\"worlds\":[{\"sid\":1,\"entities\":["
                       "{\"sid\":2,\"components\":{\"rotor\":{\"lock_position\":true,\"auto_spin\":true,\"spin_rate\":1.25}}}]}]}");
    CHECK(SceneMigrate(&ctx, root, 4));
    CHECK(IsMotorOf(cJSON_GetObjectItemCaseSensitive(ComponentsOf(root, 0), "motor"), 1.25f));
    cJSON_Delete(root);

    if (s_failures == 0)
    {
        printf("scene migration: all checks passed\n");
        return 0;
    }
    printf("scene migration: %d check(s) failed\n", s_failures);
    return 1;
}
