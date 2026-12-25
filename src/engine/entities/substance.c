/**********************************************************************************************
*
SUBSTANCE MODULE (implementation)
*
**********************************************************************************************/
#include "entities/substance.h"
#include <math.h> // isfinite
Substance Substance_Default(void)
{
    return (Substance){.density = 1.0f, .hardness = 2000.0f, .brittleness = 0.3f, .cohesion = 0.5f,
                       .melting_point = 1000.0f, .variation = 0.5f, .grip = 1.0f, .bounce = 1.0f};
}
// Whether a surface multiplier (grip, bounce) is usable: finite, 0 .. SUBSTANCE_MAX_SCALE.
static bool ScaleIsValid(float scale)
{
    return isfinite(scale) && scale >= 0.0f && scale <= SUBSTANCE_MAX_SCALE;
}
bool Substance_IsValid(const Substance *substance)
{
    return substance && isfinite(substance->density) && substance->density > 0.0f && isfinite(substance->hardness) &&
           substance->hardness > 0.0f && isfinite(substance->brittleness) && substance->brittleness >= 0.0f &&
           substance->brittleness <= 1.0f && isfinite(substance->cohesion) && substance->cohesion >= 0.0f &&
           substance->cohesion <= 1.0f && isfinite(substance->melting_point) && isfinite(substance->variation) &&
           substance->variation >= 0.0f && substance->variation <= 1.0f && ScaleIsValid(substance->grip) &&
           ScaleIsValid(substance->bounce);
}
