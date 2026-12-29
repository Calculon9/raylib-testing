#include <math.h>
#include "entities/fluid.h"
#include "math/helpers.h" // ClampFloat

// The gas amount (mol) of `volume` m^3 of gas at `pressure` kPa and `temperature` K (the ideal gas law, n = p V / R T).
static float GasAmount(float pressure, float volume, float temperature)
{
    return (pressure > 0.0f && volume > 0.0f && temperature > 0.0f)
               ? (pressure * volume) / (FLUID_GAS_CONSTANT * temperature)
               : 0.0f;
}

FluidComponentParams FluidComponent_DefaultParams(void)
{
    const float headspace = FLUID_DEFAULT_CAPACITY - FLUID_DEFAULT_LIQUID;
    return (FluidComponentParams){.fluid_type = 0,
                                  .capacity = FLUID_DEFAULT_CAPACITY,
                                  .liquid_volume = FLUID_DEFAULT_LIQUID,
                                  .gas_amount = GasAmount(FLUID_ATMOSPHERE, headspace, FLUID_DEFAULT_TEMPERATURE),
                                  .temperature = FLUID_DEFAULT_TEMPERATURE};
}

// True when every value is finite and in range (shared by Initialise and IsValid, so the two can never disagree).
static bool FluidValuesValid(int fluid_type, float capacity, float liquid_volume, float gas_amount, float temperature)
{
    return fluid_type >= 0 && isfinite(capacity) && capacity > 0.0f && capacity <= FLUID_MAX_CAPACITY &&
           isfinite(liquid_volume) && liquid_volume >= 0.0f && liquid_volume <= capacity && isfinite(gas_amount) &&
           gas_amount >= 0.0f && gas_amount <= FLUID_MAX_GAS && isfinite(temperature) && temperature > 0.0f &&
           temperature <= FLUID_MAX_TEMPERATURE;
}

bool FluidComponent_Initialise(FluidComponent *component, const FluidComponentParams *params)
{
    if (!component || !params ||
        !FluidValuesValid(params->fluid_type, params->capacity, params->liquid_volume, params->gas_amount,
                          params->temperature))
    {
        return false;
    }
    *component = (FluidComponent){.fluid_type = params->fluid_type,
                                  .capacity = params->capacity,
                                  .liquid_volume = params->liquid_volume,
                                  .gas_amount = params->gas_amount,
                                  .temperature = params->temperature};
    return true;
}

bool FluidComponent_IsValid(const FluidComponent *component)
{
    return component && FluidValuesValid(component->fluid_type, component->capacity, component->liquid_volume,
                                         component->gas_amount, component->temperature);
}

float FluidComponent_Headspace(const FluidComponent *component)
{
    return component ? fmaxf(component->capacity - component->liquid_volume, 0.0f) : 0.0f;
}

float FluidComponent_Pressure(const FluidComponent *component)
{
    if (!component || component->gas_amount <= 0.0f)
    {
        return 0.0f;
    }
    const float headspace = FluidComponent_Headspace(component);
    const float nrt = component->gas_amount * FLUID_GAS_CONSTANT * component->temperature;
    // A full container with gas in it: the gas has nowhere to be, so it reads as the most pressure there is.
    return (headspace * FLUID_MAX_PRESSURE > nrt) ? nrt / headspace : FLUID_MAX_PRESSURE;
}

float FluidComponent_GasForPressure(const FluidComponent *component, float pressure)
{
    if (!component)
    {
        return 0.0f;
    }
    const float limited = ClampFloat(pressure, 0.0f, FLUID_MAX_PRESSURE);
    return fminf(GasAmount(limited, FluidComponent_Headspace(component), component->temperature), FLUID_MAX_GAS);
}

float FluidComponent_LiquidMass(const FluidComponent *component, float density)
{
    return (component && density > 0.0f) ? density * component->liquid_volume : 0.0f;
}
