/**********************************************************************************************
*
COLLIDER VIEW MODULE (implementation)
*
**********************************************************************************************/
#include "world/collider_view.h"

#include "entities/light.h" // SceneLight

static ColliderViewMode s_mode = COLLIDER_VIEW_LOOK;

ColliderViewMode ColliderView_GetMode(void)
{
    return s_mode;
}

void ColliderView_Cycle(void)
{
    s_mode = (ColliderViewMode)(((int)s_mode + 1) % COLLIDER_VIEW_MODE_COUNT);
}

bool ColliderView_ShowsAll(void)
{
    return s_mode != COLLIDER_VIEW_LOOK;
}

bool ColliderView_DimsLooks(void)
{
    return s_mode == COLLIDER_VIEW_COLLIDER;
}

const char *ColliderView_ModeName(ColliderViewMode mode)
{
    // One name per mode, in ColliderViewMode order (sized by the count, so a new mode cannot read past the end).
    static const char *const names[COLLIDER_VIEW_MODE_COUNT] = {"LOOK", "BOTH", "COLLIDER"};
    return (mode >= 0 && mode < COLLIDER_VIEW_MODE_COUNT) ? names[mode] : "?";
}

void ColliderView_DimLight(SceneLight *light)
{
    if (!light || !ColliderView_DimsLooks())
    {
        return;
    }
    // Every source of light is scaled alike, so the look keeps its shading, only darker.
    const float k = COLLIDER_VIEW_LOOK_DIM;
    light->strength *= k;
    light->ambient *= k;
    light->ambient_red *= k;
    light->ambient_green *= k;
    light->ambient_blue *= k;
    for (int i = 0; i < light->point_count; i++)
    {
        light->points[i].red *= k;
        light->points[i].green *= k;
        light->points[i].blue *= k;
    }
}
