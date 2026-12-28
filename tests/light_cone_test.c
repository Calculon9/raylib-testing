// Test for the spot light's cone rules in entities/light.c (LightCone_Cosines, LightCone_Factor and
// LightComponent_LocalDirection), which the CPU light map and the lit-solid shader both follow.
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_light_cone; see tools/run_tests.ps1).
#include <math.h>
#include <stdio.h>
#include "entities/light.h"
static int g_ok = 1;
static void Expect(const char *name, int cond)
{
    printf("%-34s %s\n", name, cond ? "PASS" : "FAIL");
    g_ok &= cond;
}
static int Near(float a, float b)
{
    return fabsf(a - b) < 1e-4f;
}
int main(void)
{
    LightComponentParams params = LightComponent_DefaultParams();
    LightComponent light;
    Expect("default light initialises", LightComponent_Initialise(&light, &params));
    Expect("default light is a point light", !LightComponent_IsSpot(&light));

    params.cone_angle = 0.5f;
    params.cone_softness = 0.4f;
    params.heading = 0.0f;
    params.pitch = -1.57079633f;
    Expect("spot light initialises", LightComponent_Initialise(&light, &params));
    Expect("spot light is a spot", LightComponent_IsSpot(&light));

    float outer = 0.0f, inner = 0.0f;
    LightCone_Cosines(&light, &outer, &inner);
    Expect("outer cosine is cos(angle)", Near(outer, cosf(0.5f)));
    Expect("inner cosine is cos(angle * 0.6)", Near(inner, cosf(0.5f * 0.6f)));
    Expect("full brightness at the axis", Near(LightCone_Factor(outer, inner, 1.0f), 1.0f));
    Expect("full brightness at the inner edge", Near(LightCone_Factor(outer, inner, inner), 1.0f));
    Expect("nothing at the outer edge", Near(LightCone_Factor(outer, inner, outer), 0.0f));
    Expect("nothing outside the cone", Near(LightCone_Factor(outer, inner, outer - 0.1f), 0.0f));
    float middle = LightCone_Factor(outer, inner, 0.5f * (outer + inner));
    Expect("between the edges it fades", middle > 0.0f && middle < 1.0f);

    Vector3d down = LightComponent_LocalDirection(&light);
    Expect("default points straight down", Near(down.x, 0.0f) && Near(down.y, 0.0f) && Near(down.z, -1.0f));
    params.pitch = 0.0f;
    LightComponent_Initialise(&light, &params);
    Vector3d forward = LightComponent_LocalDirection(&light);
    Expect("heading 0, pitch 0 is forward (x)", Near(forward.x, 1.0f) && Near(forward.y, 0.0f) && Near(forward.z, 0.0f));
    params.heading = 1.57079633f;
    LightComponent_Initialise(&light, &params);
    Vector3d left = LightComponent_LocalDirection(&light);
    Expect("heading 90 degrees is left (y)", Near(left.x, 0.0f) && Near(left.y, 1.0f) && Near(left.z, 0.0f));

    params.cone_angle = 2.0f; // Beyond the half-angle limit
    Expect("cone angle past pi / 2 is rejected", !LightComponent_Initialise(&light, &params));
    return g_ok ? 0 : 1;
}
