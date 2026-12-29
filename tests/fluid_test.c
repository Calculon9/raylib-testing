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

    // Leaks: Q = C A v with Bernoulli's speed. An open tank (atmospheric headspace) a metre deep: v = sqrt(2 g h).
    printf("Leaks:\n");
    const float g = 9.81f, area = 1.0e-3f, dt = 0.01f;
    FluidComponent tank = fluid;
    FluidOutflow out = FluidComponent_Leak(&tank, 1.0f, g, area, 1.0f, dt);
    Check(out.liquid && Near(out.speed, sqrtf(2.0f * g)), "an open tank's hole a metre down: v = sqrt(2 g h)");
    // (The volume lost is a small difference of two floats near 0.5, so it is compared to within float spacing there.)
    Check(fabsf((fluid.liquid_volume - tank.liquid_volume) - FLUID_ORIFICE_COEFFICIENT * area * out.speed * dt) < 1e-7f &&
              fabsf(out.mass_rate - FLUID_ORIFICE_COEFFICIENT * area * out.speed) < 1e-4f * out.mass_rate,
          "the liquid lost and the mass rate are C A v");
    Check(FluidComponent_Pressure(&tank) >= FLUID_ATMOSPHERE * 0.9999f, "air comes in behind the liquid");
    // Pressurised, the hole at the surface: v = sqrt(2 dp / rho).
    FluidComponent pressed = pumped;
    out = FluidComponent_Leak(&pressed, 1.0f, g, area, 1.0e-6f, dt);
    Check(Near(out.speed, sqrtf(2.0f * (500.0f - FLUID_ATMOSPHERE) + 2.0f * g * 1.0e-6f)), "pressure drives the liquid");
    // Above the liquid, gas vents down to the outside's pressure and no further; a headspace below it takes air in.
    FluidComponent venting = pumped;
    for (int i = 0; i < 2000; i++)
    {
        out = FluidComponent_Leak(&venting, 1.0f, g, area, -0.1f, dt);
    }
    Check(!out.liquid && Near(FluidComponent_Pressure(&venting), FLUID_ATMOSPHERE) &&
              venting.liquid_volume == pumped.liquid_volume,
          "gas vents to the outside's pressure, the liquid stays");
    FluidComponent thin = fluid;
    thin.gas_amount *= 0.5f;
    out = FluidComponent_Leak(&thin, 1.0f, g, area, -0.1f, dt);
    Check(out.mass_rate == 0.0f && Near(FluidComponent_Pressure(&thin), FLUID_ATMOSPHERE), "a thin headspace takes air in");

    // Heat: a hot container cools to the surroundings, a reacting one settles where its heat and the walls' loss balance,
    // and the pressure follows the temperature; past its burst pressure it bursts.
    printf("Heat:\n");
    FluidComponent hot_tank = fluid;
    hot_tank.temperature = 400.0f;
    const float hot_pressure = FluidComponent_Pressure(&hot_tank);
    FluidComponent_Exchange(&hot_tank, 1.0f, 4180.0f, 0.0f, 1.0e7f);
    Check(fabsf(hot_tank.temperature - FLUID_AMBIENT_TEMPERATURE) < 0.01f, "a hot container cools to the surroundings");
    Check(Near(FluidComponent_Pressure(&hot_tank) / hot_pressure, FLUID_AMBIENT_TEMPERATURE / 400.0f),
          "its pressure falls with its temperature");
    FluidComponent reacting = fluid;
    const float walls = 6.0f * FLUID_HEAT_TRANSFER; // A cubic metre's six faces
    FluidComponent_Exchange(&reacting, 1.0f, 4180.0f, 2.0f, 1.0e7f);
    Check(fabsf(reacting.temperature - (FLUID_AMBIENT_TEMPERATURE + 2.0f * FLUID_DEFAULT_LIQUID / walls)) < 0.01f,
          "a reacting liquid settles where its heat and the walls' loss balance");
    FluidComponent slow = fluid;
    FluidComponent_Exchange(&slow, 1.0f, 4180.0f, 2.0f, 1.0f);
    Check(slow.temperature > FLUID_AMBIENT_TEMPERATURE && slow.temperature < FLUID_AMBIENT_TEMPERATURE + 0.01f,
          "half a tonne of water warms slowly (under a hundredth of a kelvin in a second at 1 kW)");
    FluidComponent bursting = pumped;
    Check(!FluidComponent_PastBurst(&bursting), "no burst pressure: never bursts");
    bursting.burst_pressure = 400.0f;
    Check(FluidComponent_PastBurst(&bursting), "500 kPa is past a 400 kPa burst pressure");
    bad = params;
    bad.burst_pressure = -1.0f;
    Check(!FluidComponent_Initialise(&fluid, &bad), "a negative burst pressure is refused");

    printf(s_failures ? "FLUID FAILED\n" : "fluid ok\n");
    return s_failures ? 1 : 0;
}
