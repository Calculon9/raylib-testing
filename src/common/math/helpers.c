#include "math/helpers.h"
#include <time.h>

float GetRandomFloat(float min, float max)
{
    float r = 0.0;

    int r_a = rand();
    int r_b = rand();
    float r_frac = (float)r_a / (float)r_b;
    if (r_frac > 1.0)
        r_frac = 1.0 / r_frac;
    
    r = min + r_frac * (max - min);
    return r;
}

// `value` kept within min_value .. max_value. As fminf(fmaxf(value, min), max), so a NaN gives min_value (fmaxf ignores
// it) and the many clamps the engine wrote that way give the same results through this.
float ClampFloat(float value, float min_value, float max_value)
{
    return fminf(fmaxf(value, min_value), max_value);
}

// `value` kept within min_value .. max_value (min_value wins should the range be empty).
int ClampInt(int value, int min_value, int max_value)
{
    return (value > max_value) ? ((max_value < min_value) ? min_value : max_value) : ((value < min_value) ? min_value : value);
}
