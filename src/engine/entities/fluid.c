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
                                  .temperature = FLUID_DEFAULT_TEMPERATURE,
                                  .pipe_to = INVALID_ENTITY_ID,
                                  .valve = 1.0f};
}

// True when every value is finite and in range (shared by Initialise and IsValid, so the two can never disagree).
static bool FluidValuesValid(int fluid_type, float capacity, float liquid_volume, float gas_amount, float temperature,
                             float burst_pressure, float pipe_area, float valve)
{
    return fluid_type >= 0 && isfinite(capacity) && capacity > 0.0f && capacity <= FLUID_MAX_CAPACITY &&
           isfinite(liquid_volume) && liquid_volume >= 0.0f && liquid_volume <= capacity && isfinite(gas_amount) &&
           gas_amount >= 0.0f && gas_amount <= FLUID_MAX_GAS && isfinite(temperature) && temperature > 0.0f &&
           temperature <= FLUID_MAX_TEMPERATURE && isfinite(burst_pressure) && burst_pressure >= 0.0f &&
           burst_pressure <= FLUID_MAX_PRESSURE && isfinite(pipe_area) && pipe_area >= 0.0f &&
           pipe_area <= FLUID_MAX_PIPE_AREA && isfinite(valve) && valve >= 0.0f && valve <= 1.0f;
}

bool FluidComponent_Initialise(FluidComponent *component, const FluidComponentParams *params)
{
    if (!component || !params ||
        !FluidValuesValid(params->fluid_type, params->capacity, params->liquid_volume, params->gas_amount,
                          params->temperature, params->burst_pressure, params->pipe_area, params->valve))
    {
        return false;
    }
    *component = (FluidComponent){.fluid_type = params->fluid_type,
                                  .capacity = params->capacity,
                                  .liquid_volume = params->liquid_volume,
                                  .gas_amount = params->gas_amount,
                                  .temperature = params->temperature,
                                  .burst_pressure = params->burst_pressure,
                                  .pipe_to = params->pipe_to,
                                  .pipe_area = params->pipe_area,
                                  .valve = params->valve};
    return true;
}

bool FluidComponent_IsValid(const FluidComponent *component)
{
    return component && FluidValuesValid(component->fluid_type, component->capacity, component->liquid_volume,
                                         component->gas_amount, component->temperature, component->burst_pressure,
                                         component->pipe_area, component->valve);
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

FluidOutflow FluidComponent_Leak(FluidComponent *component, float density, float gravity, float area, float head,
                                 float dt)
{
    FluidOutflow out = {0};
    if (!component || !(density > 0.0f) || !(area > 0.0f) || !(dt > 0.0f))
    {
        return out;
    }
    const float gauge = FluidComponent_Pressure(component) - FLUID_ATMOSPHERE;
    if (head > 0.0f && component->liquid_volume > 0.0f)
    {
        // Liquid (Bernoulli from the surface to the hole): v = sqrt(2 (dp / rho + g h)), dp the pressure above the
        // outside's. A headspace below the outside's pressure is taken as air let in (dp 0), so the liquid still drains.
        const float speed = fminf(sqrtf(2.0f * (fmaxf(gauge, 0.0f) / density + fmaxf(gravity, 0.0f) * head)),
                                  FLUID_MAX_JET_SPEED);
        const float volume = fminf(FLUID_ORIFICE_COEFFICIENT * area * speed * dt, component->liquid_volume);
        component->liquid_volume -= volume;
        component->gas_amount = fmaxf(component->gas_amount, GasAmount(FLUID_ATMOSPHERE, FluidComponent_Headspace(component),
                                                                       component->temperature)); // Air in behind it
        out = (FluidOutflow){.speed = speed, .mass_rate = density * volume / dt, .liquid = true};
        return out;
    }
    const float outside_amount = GasAmount(FLUID_ATMOSPHERE, FluidComponent_Headspace(component), component->temperature);
    if (gauge <= 0.0f)
    {
        // The hole is above the liquid and the headspace is at or below the outside's pressure: air comes in.
        component->gas_amount = fmaxf(component->gas_amount, outside_amount);
        return out;
    }
    // Gas: the same orifice rule with the gas's density, at most the speed of sound; the headspace loses the share of
    // its gas that leaves, never going below the outside's pressure.
    const float speed = fminf(sqrtf(2.0f * gauge / FLUID_GAS_DENSITY), FLUID_MAX_JET_SPEED);
    const float volume = FLUID_ORIFICE_COEFFICIENT * area * speed * dt;
    const float share = fminf(volume / fmaxf(FluidComponent_Headspace(component), 1.0e-6f), 1.0f);
    component->gas_amount = fmaxf(component->gas_amount * (1.0f - share), outside_amount);
    out = (FluidOutflow){.speed = speed, .mass_rate = FLUID_GAS_DENSITY * volume / dt, .liquid = false};
    return out;
}

void FluidComponent_Exchange(FluidComponent *component, float density, float specific_heat, float heat, float dt)
{
    if (!component || !(dt > 0.0f))
    {
        return;
    }
    // C dT/dt = P - k (T - T_ambient): C the heat capacity, P the heat given off, k the walls' conductance. The exact
    // step goes from T towards the balance T_ambient + P / k by the share 1 - e^(-k dt / C).
    const float capacity = fmaxf(fmaxf(density, 0.0f) * component->liquid_volume * fmaxf(specific_heat, 0.0f) +
                                     component->gas_amount * FLUID_GAS_HEAT_CAPACITY,
                                 1.0e-6f);
    const float walls = 6.0f * powf(component->capacity, 2.0f / 3.0f) * FLUID_HEAT_TRANSFER;
    const float power = fmaxf(heat, 0.0f) * component->liquid_volume;
    const float balance = FLUID_AMBIENT_TEMPERATURE + power / walls;
    const float moved = balance + (component->temperature - balance) * expf(-walls * dt / capacity);
    component->temperature = ClampFloat(moved, 1.0f, FLUID_MAX_TEMPERATURE);
}

bool FluidComponent_PastBurst(const FluidComponent *component)
{
    return component && component->burst_pressure > 0.0f && FluidComponent_Pressure(component) > component->burst_pressure;
}

// The pressure at pipe end `e` (kPa): its headspace's, its liquid's weight above the end, and the pipe's column of a
// liquid of `pipe_density` from the end down to the height `low`.
static float PipeEndPressure(const FluidPipeEnd *e, float gravity, float pipe_density, float low)
{
    const FluidComponent *c = e->contents;
    const float depth = e->height * (c->liquid_volume / c->capacity);
    return FluidComponent_Pressure(c) + e->density * gravity * depth + pipe_density * gravity * (e->end - low);
}

// The pressure difference driving the pipe (a's end less b's), the pipe holding the liquid of the end that has it.
static float PipeDrive(const FluidPipeEnd *a, const FluidPipeEnd *b, float gravity)
{
    const float low = fminf(a->end, b->end);
    const float pipe_density = (a->contents->liquid_volume > 0.0f) ? a->density
                               : (b->contents->liquid_volume > 0.0f) ? b->density : 0.0f;
    return PipeEndPressure(a, gravity, pipe_density, low) - PipeEndPressure(b, gravity, pipe_density, low);
}

// Move `amount` from `from` to `to`: liquid (m^3; the receiver takes the giver's fluid when it holds none) or gas (mol).
static void PipeMove(FluidComponent *from, FluidComponent *to, float amount, bool liquid)
{
    if (liquid)
    {
        if (to->liquid_volume <= 0.0f)
        {
            to->fluid_type = from->fluid_type;
        }
        from->liquid_volume -= amount;
        to->liquid_volume += amount;
    }
    else
    {
        from->gas_amount -= amount;
        to->gas_amount += amount;
    }
}

float FluidComponent_PipeFlow(FluidPipeEnd *a, FluidPipeEnd *b, float gravity, float area, float dt)
{
    if (!a || !b || !a->contents || !b->contents || a->contents == b->contents || !(area > 0.0f) || !(dt > 0.0f))
    {
        return 0.0f;
    }
    const float drive = PipeDrive(a, b, gravity);
    FluidPipeEnd *from = (drive >= 0.0f) ? a : b;
    FluidPipeEnd *to = (drive >= 0.0f) ? b : a;
    const float push = fabsf(drive);
    const bool liquid = from->contents->liquid_volume > 0.0f;
    float amount;
    if (liquid)
    {
        // Liquid: Q = C A v, v = sqrt(2 dp / rho); no more than the giver holds or the receiver has room for.
        const float speed = fminf(sqrtf(2.0f * push / from->density), FLUID_MAX_JET_SPEED);
        amount = fminf(FLUID_ORIFICE_COEFFICIENT * area * speed * dt, from->contents->liquid_volume);
        amount = fminf(amount, 0.999f * FluidComponent_Headspace(to->contents));
    }
    else
    {
        // Gas: the orifice rule with the gas's density, as the moles in the volume that leaves.
        const float speed = fminf(sqrtf(2.0f * push / FLUID_GAS_DENSITY), FLUID_MAX_JET_SPEED);
        const float share = fminf(FLUID_ORIFICE_COEFFICIENT * area * speed * dt /
                                      fmaxf(FluidComponent_Headspace(from->contents), 1.0e-6f),
                                  1.0f);
        amount = from->contents->gas_amount * share;
    }
    if (!(amount > 0.0f))
    {
        return 0.0f;
    }
    // No further than the balance: try the move, and when the drive turns over, scale it back by the secant (the
    // drive is near linear in what moves) to where it would be 0.
    FluidComponent from_copy = *from->contents, to_copy = *to->contents;
    FluidPipeEnd from_trial = *from, to_trial = *to;
    from_trial.contents = &from_copy;
    to_trial.contents = &to_copy;
    PipeMove(&from_copy, &to_copy, amount, liquid);
    const float after = PipeDrive(&from_trial, &to_trial, gravity);
    if (after < 0.0f)
    {
        amount *= push / (push - after);
    }
    PipeMove(from->contents, to->contents, amount, liquid);
    if (!liquid)
    {
        return 0.0f;
    }
    return (from == a) ? amount : -amount;
}