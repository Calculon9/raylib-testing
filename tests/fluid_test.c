// Headless check of a container's contents (entities/fluid.h): the ideal gas in the headspace, the liquid's mass and the
// limits the component accepts. Exits 1 when a check fails.
#include <math.h>
#include <stdio.h>
#include "entities/fluid.h"

static int s_failures = 0;

// Report one check and count a failure.
static void Check(int ok, const char *what)
{
    printf("  %s: %s\n", ok ? "ok  " : "FAIL", what);
    s_failures += ok ? 0 : 1;
}

// Whether a and b agree to a part in ten thousand.
static int Near(float a, float b)
{
    return fabsf(a - b) <= 1e-4f * fmaxf(fabsf(a), fabsf(b));
}

int main(void)
{
    printf("Fluid contents:\n");
    FluidComponentParams params = FluidComponent_DefaultParams();
    FluidComponent fluid;
    Check(FluidComponent_Initialise(&fluid, &params), "the defaults are valid");
    Check(Near(FluidComponent_Pressure(&fluid), FLUID_ATMOSPHERE), "a new container's headspace is at atmospheric pressure");
    Check(Near(FluidComponent_Headspace(&fluid), FLUID_DEFAULT_CAPACITY - FLUID_DEFAULT_LIQUID),
          "the headspace is the capacity less the liquid");

    // Sealed: the gas amount stays, so the pressure follows the temperature and the room left (p V / T constant).
    FluidComponent hot = fluid;
    hot.temperature *= 2.0f;
    Check(Near(FluidComponent_Pressure(&hot), 2.0f * FLUID_ATMOSPHERE), "twice the temperature, twice the pressure");
    FluidComponent fuller = fluid;
    fuller.liquid_volume = FLUID_DEFAULT_CAPACITY - (0.5f * FluidComponent_Headspace(&fluid));
    Check(Near(FluidComponent_Pressure(&fuller), 2.0f * FLUID_ATMOSPHERE), "half the headspace, twice the pressure");

    // Setting a pressure stores the gas amount that gives it.
    FluidComponent pumped = fluid;
    pumped.gas_amount = FluidComponent_GasForPressure(&pumped, 500.0f);
    Check(Near(FluidComponent_Pressure(&pumped), 500.0f), "a pressure set reads back");

    // A full container with gas in it reads as the most pressure there is; without gas, none.
    FluidComponent full = fluid;
    full.liquid_volume = full.capacity;
    Check(FluidComponent_Pressure(&full) == FLUID_MAX_PRESSURE && FluidComponent_IsValid(&full),
          "a full container with gas reads FLUID_MAX_PRESSURE");
    full.gas_amount = 0.0f;
    Check(FluidComponent_Pressure(&full) == 0.0f, "no gas, no pressure");

    // The liquid's mass is its density times its volume (density 1 is water's: a tonne a cubic metre).
    Check(Near(FluidComponent_LiquidMass(&fluid, 1.8f), 1.8f * FLUID_DEFAULT_LIQUID), "the liquid's mass");

    // Out of range values are refused.
    FluidComponentParams bad = params;
    bad.liquid_volume = bad.capacity * 1.5f;
    Check(!FluidComponent_Initialise(&fluid, &bad), "more liquid than the capacity is refused");
    bad = params;
    bad.temperature = 0.0f;
    Check(!FluidComponent_Initialise(&fluid, &bad), "a temperature of 0 K is refused");
    bad = params;
    bad.capacity = NAN;
    Check(!FluidComponent_Initialise(&fluid, &bad), "a capacity that is not a number is refused");

    printf(s_failures ? "FLUID FAILED\n" : "fluid ok\n");
    return s_failures ? 1 : 0;
}
