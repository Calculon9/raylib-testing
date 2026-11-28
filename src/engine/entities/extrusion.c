#include <math.h>
#include <string.h>
#include "entities/extrusion.h"

// A zero top_scale is a valid TAPER (a pyramid), so Initialise keeps whatever it is given (clamped); callers that build
// default params (COMP, prefabs, older scene files) start from EXTRUSION_DEFAULT_TOP_SCALE instead.
#define EXTRUSION_HALF_PI 1.57079632679f

bool ExtrusionComponent_Initialise(ExtrusionComponent *component, const ExtrusionComponentParams *params)
{
    if (!component || !params || !isfinite(params->height) || params->height <= 0.0f || !isfinite(params->top_scale) ||
        (int)params->profile < 0 || (int)params->profile >= EXTRUSION_PROFILE_COUNT)
    {
        return false;
    }
    int segments = params->segments > 0 ? params->segments : EXTRUSION_DEFAULT_SEGMENTS;
    segments = segments < EXTRUSION_MIN_SEGMENTS ? EXTRUSION_MIN_SEGMENTS
               : segments > EXTRUSION_MAX_SEGMENTS ? EXTRUSION_MAX_SEGMENTS
                                                   : segments;
    float top_scale = fminf(1.0f, fmaxf(0.0f, params->top_scale));
    *component = (ExtrusionComponent){
        .height = params->height, .top_scale = top_scale, .profile = (uint8_t)params->profile,
        .segments = (uint8_t)segments};
    return true;
}

bool ExtrusionComponent_IsValid(const ExtrusionComponent *component)
{
    return component && isfinite(component->height) && component->height > 0.0f && isfinite(component->top_scale) &&
           component->top_scale >= 0.0f && component->top_scale <= 1.0f && component->profile < EXTRUSION_PROFILE_COUNT &&
           component->segments >= EXTRUSION_MIN_SEGMENTS && component->segments <= EXTRUSION_MAX_SEGMENTS;
}

// BOX and TAPER are two rings. DOME follows a quarter circle (angle 0 at the ground to 90 degrees at the top: height
// h sin a, scale cos a). SPHERE follows a half circle (angle -90 to +90 degrees: height h (1 + sin a) / 2, scale cos a).
int Extrusion_BuildRings(const ExtrusionComponent *component, ExtrusionRing *out, int capacity)
{
    if (!ExtrusionComponent_IsValid(component) || !out || capacity < 2)
    {
        return 0;
    }
    float h = component->height;
    switch ((ExtrusionProfile)component->profile)
    {
    case EXTRUSION_PROFILE_TAPER:
        out[0] = (ExtrusionRing){0.0f, 1.0f};
        out[1] = (ExtrusionRing){h, component->top_scale};
        return 2;
    case EXTRUSION_PROFILE_DOME:
    case EXTRUSION_PROFILE_SPHERE:
    {
        bool sphere = component->profile == EXTRUSION_PROFILE_SPHERE;
        int rings = component->segments + 1;
        if (rings > capacity)
        {
            rings = capacity;
        }
        for (int i = 0; i < rings; i++)
        {
            float t = (float)i / (float)(rings - 1);
            float angle = sphere ? (-EXTRUSION_HALF_PI + (t * 2.0f * EXTRUSION_HALF_PI)) : (t * EXTRUSION_HALF_PI);
            float lift = sphere ? (h * 0.5f * (1.0f + sinf(angle))) : (h * sinf(angle));
            float scale = cosf(angle);
            out[i] = (ExtrusionRing){lift, scale < 0.0001f ? 0.0f : scale};
        }
        return rings;
    }
    case EXTRUSION_PROFILE_BOX:
    default:
        out[0] = (ExtrusionRing){0.0f, 1.0f};
        out[1] = (ExtrusionRing){h, 1.0f};
        return 2;
    }
}

float Extrusion_ScaleAtHeight(const ExtrusionRing *rings, int ring_count, float height)
{
    if (!rings || ring_count < 1)
    {
        return 1.0f;
    }
    if (height <= rings[0].height)
    {
        return rings[0].scale;
    }
    for (int i = 1; i < ring_count; i++)
    {
        if (height <= rings[i].height)
        {
            float span = rings[i].height - rings[i - 1].height;
            float t = span > 0.0f ? (height - rings[i - 1].height) / span : 1.0f;
            return rings[i - 1].scale + ((rings[i].scale - rings[i - 1].scale) * t);
        }
    }
    return rings[ring_count - 1].scale;
}

// Profile name table, indexed by the enum value.
static const char *const s_profile_names[EXTRUSION_PROFILE_COUNT] = {"box", "taper", "dome", "sphere"};

const char *ExtrusionProfile_ToName(ExtrusionProfile profile)
{
    return ((int)profile >= 0 && (int)profile < EXTRUSION_PROFILE_COUNT) ? s_profile_names[profile] : NULL;
}

bool ExtrusionProfile_FromName(const char *name, ExtrusionProfile *out)
{
    for (int i = 0; name && i < EXTRUSION_PROFILE_COUNT; i++)
    {
        if (strcmp(name, s_profile_names[i]) == 0)
        {
            *out = (ExtrusionProfile)i;
            return true;
        }
    }
    return false;
}
