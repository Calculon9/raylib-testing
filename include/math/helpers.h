/**********************************************************************************************
*
MEMORY MANAGEMENT MODULE
*
**********************************************************************************************/
#ifndef HELPERS_H
#define HELPERS_H
#include "common/common.h"

//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------
// The one pair of angle conversion factors (float, built from PI). Multiply radians by
// DEGREES_PER_RADIAN to get degrees, and degrees by RADIANS_PER_DEGREE to get radians.
#define DEGREES_PER_RADIAN (180.0f / PI)
#define RADIANS_PER_DEGREE (PI / 180.0f)

//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------

//----------------------------------------------------------------------------------
// Global Variables Declaration (shared by several modules)
//----------------------------------------------------------------------------------

//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------

float GetRandomFloat(float min, float max);
float ClampFloat(float value, float min_value, float max_value);
int ClampInt(int value, int min_value, int max_value);
#endif
