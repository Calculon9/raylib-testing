#ifndef FLUID_COMPONENT_H
#define FLUID_COMPONENT_H
#include <stdbool.h>
#include "entities/entity_id.h" // EntityId (a pipe's other end)
/**********************************************************************************************
 *
 * FLUID COMPONENT
 *
 * The contents of a container (a reactor, a tank): one liquid, of a fluid type from the fluid catalogue
 * (entities/fluid_catalogue.h), and a gas in the space above it (the HEADSPACE). The container holds `capacity` of
 * volume; the liquid takes `liquid_volume` of it and the gas the rest. The gas is ideal: its pressure is
 * p = n R T / V (n the gas amount, T the temperature, V the headspace), and the liquid does not compress. So the
 * pressure follows what is put in or let out, the temperature and the room left; a later stage (leaks, heat,
 * reactions) changes those and the pressure follows.
 *
 * The liquid adds to the body's MASS but not to how it turns (FluidSystem: Body3d_SetContentsMass): a liquid that is
 * not stirred does not turn with its container, and its centre of mass is taken at the body's until the interior is
 * known (a later stage finds it from the container's cells, with the level).
 *
 * UNITS. One world unit is a metre. A density of 1 is water's (1000 kg / m^3), so a mass of 1 is a tonne and a pressure
 * of 1 is a kilopascal (a tonne per metre per second squared); the gas constant is R = 8.314e-3 kPa m^3 / (mol K). The
 * engine's other masses and densities (Substance.density 1 by default) are on the same scale.
 *
 **********************************************************************************************/
#define FLUID_GAS_CONSTANT 8.314e-3f      // kPa m^3 / (mol K)
#define FLUID_ATMOSPHERE 101.325f         // kPa: the pressure of a headspace of air at sea level
#define FLUID_DEFAULT_TEMPERATURE 293.15f // K (20 degrees C)
// The limits a fluid component accepts: keeps entered values finite and the pressure arithmetic exact enough.
#define FLUID_MAX_CAPACITY 1.0e4f    // m^3
#define FLUID_MAX_TEMPERATURE 5000.0f // K
#define FLUID_MAX_GAS 1.0e9f         // mol
#define FLUID_MAX_PRESSURE 1.0e6f    // kPa (10 GPa): what a full container's pressure reads as at most
// Default contents: a cubic metre container half full, its headspace at atmospheric pressure.
#define FLUID_DEFAULT_CAPACITY 1.0f
#define FLUID_DEFAULT_LIQUID 0.5f
// Component data: what a container holds.
typedef struct FluidComponent
{
    int fluid_type;      // The liquid: an index into the fluid catalogue (saved by name)
    float capacity;      // The container's inner volume (m^3), > 0
    float liquid_volume; // The liquid's volume (m^3), 0 .. capacity
    float gas_amount;    // The headspace's gas (mol), >= 0
    float temperature;   // Of the contents (K), > 0
    float burst_pressure; // kPa: above it the container bursts (FluidSystem); 0 never
    // A pipe from this container's bottom to another's (FluidSystem): the other FLUID body, the pipe's bore and how far
    // its valve is open. One pipe leaves a container; any number may arrive at one.
    EntityId pipe_to;    // The other container (INVALID_ENTITY_ID: no pipe)
    float pipe_area;     // m^2, 0 .. FLUID_MAX_PIPE_AREA (0: no pipe)
    float valve;         // 0 (shut) .. 1 (open): the share of the bore that flows
} FluidComponent;
// Configurable contents supplied by a prefab, the scene loader or the COMP card's defaults.
typedef struct FluidComponentParams
{
    int fluid_type;
    float capacity;
    float liquid_volume;
    float gas_amount;
    float temperature;
    float burst_pressure;
    EntityId pipe_to;
    float pipe_area;
    float valve;
} FluidComponentParams;
// The contents a new component starts with: the catalogue's first fluid, FLUID_DEFAULT_LIQUID of FLUID_DEFAULT_CAPACITY,
// the headspace at FLUID_ATMOSPHERE and FLUID_DEFAULT_TEMPERATURE, no burst pressure (it never bursts) and no pipe (its
// valve open).
FluidComponentParams FluidComponent_DefaultParams(void);
// Initialise contents from params. False when a value is not finite or is out of range (see the limits above; the liquid
// must fit the capacity and the fluid type must be >= 0).
bool FluidComponent_Initialise(FluidComponent *component, const FluidComponentParams *params);
// Whether the component holds values FluidComponent_Initialise would accept.
bool FluidComponent_IsValid(const FluidComponent *component);
// The headspace: the volume the gas has (capacity less the liquid), never below 0.
float FluidComponent_Headspace(const FluidComponent *component);
// The gas pressure (kPa, absolute): n R T over the headspace, at most FLUID_MAX_PRESSURE (a full container with gas in
// it reads as that). 0 without gas.
float FluidComponent_Pressure(const FluidComponent *component);
// The gas amount (mol) that gives the headspace `pressure` (kPa) at the component's temperature: what setting the
// pressure stores. 0 for a full container or a non-positive pressure.
float FluidComponent_GasForPressure(const FluidComponent *component, float pressure);
// The liquid's mass for a fluid of `density` (FluidType.density): density times its volume.
float FluidComponent_LiquidMass(const FluidComponent *component, float density);

// LEAKS. A hole in a container lets out what is at it: liquid when the hole is below the liquid's surface, else gas.
// Both follow the orifice rule Q = C A v (C the discharge coefficient of a sharp-edged hole), with the speed from
// Bernoulli: v = sqrt(2 (dp / rho + g h)) for the liquid (dp the pressure over the outside's, h the depth of the hole
// below the surface) and sqrt(2 dp / rho) for the gas. The fluid leaving pushes the container back with rho Q v.
#define FLUID_ORIFICE_COEFFICIENT 0.61f // Sharp-edged hole
#define FLUID_GAS_DENSITY 1.2e-3f       // t/m^3: the headspace gas (air) as it leaves
#define FLUID_MAX_JET_SPEED 340.0f      // m/s: the speed of sound in air, which gas from a hole does not pass
// What one leak step let out.
typedef struct FluidOutflow
{
    float speed;     // m/s, along the hole's outward normal; 0 when nothing left
    float mass_rate; // t/s leaving (rho Q): the push on the container and on what the jet hits is mass_rate * speed
    bool liquid;     // Liquid (true) or gas
} FluidOutflow;
// Let the contents out through a hole of `area` (m^2) for `dt` seconds, `head` metres below the liquid's surface
// (negative: above it), under a pull of `gravity` (m/s^2) for a liquid of `density`. Liquid drains even from a headspace
// below the outside's pressure, and air comes in behind it (the headspace is kept at least at the outside's); gas vents down to the outside's pressure, and a hole above the
// liquid lets air into a headspace below it.
FluidOutflow FluidComponent_Leak(FluidComponent *component, float density, float gravity, float area, float head,
                                 float dt);

// HEAT. The contents exchange heat with the surroundings (at FLUID_AMBIENT_TEMPERATURE) through the container's walls,
// taken as a cube's six faces of the capacity, at FLUID_HEAT_TRANSFER per square metre and kelvin (still air on a
// metal wall); a reacting liquid gives off `heat` kW per cubic metre of it. Their heat capacity is the liquid's mass
// times its specific heat plus the gas's (FLUID_GAS_HEAT_CAPACITY a mole). The temperature moves exactly (an
// exponential towards the balance of the two), so a long step cannot overshoot; the pressure follows it (p = n R T / V).
#define FLUID_AMBIENT_TEMPERATURE FLUID_DEFAULT_TEMPERATURE
#define FLUID_HEAT_TRANSFER 0.01f        // kW / (m^2 K)
#define FLUID_GAS_HEAT_CAPACITY 2.08e-2f // kJ / (mol K): air at constant volume (5/2 R)
// Let `dt` seconds of heat in and out of the contents: `density` and `specific_heat` (kJ / (t K)) of the liquid, and the
// `heat` (kW / m^3) it gives off. Keeps the temperature within the component's limits.
void FluidComponent_Exchange(FluidComponent *component, float density, float specific_heat, float heat, float dt);
// Whether the contents are past the container's burst pressure (never when that is 0).
bool FluidComponent_PastBurst(const FluidComponent *component);

// PIPES. A pipe joins two containers' bottoms. At each end the pressure is the headspace's plus the liquid above the
// end (rho g depth, the depth taken as the liquid's share of the container's inner height), and the pipe's own column
// adds rho g times the drop from the higher end. What is at the end with the higher pressure flows to the other: its
// liquid, or (when it holds none) its gas, by the orifice rule through the open bore (pipe_area x valve). A step never
// carries past the balance (it is scaled back to where the two ends' pressures meet), so the two settle level.
#define FLUID_MAX_PIPE_AREA 100.0f // m^2
// One end of a pipe: the contents there, its liquid's density, the end's height and the container's inner height.
typedef struct FluidPipeEnd
{
    FluidComponent *contents;
    float density;
    float end;    // World-local height of the pipe's end (the container's bottom)
    float height; // The container's inner height (the liquid's surface is end + height x liquid / capacity)
} FluidPipeEnd;
// Let `dt` seconds of flow through a pipe of open bore `area` (m^2) between `a` and `b` under a pull of `gravity`.
// Returns the liquid volume moved from a to b (m^3; negative from b to a; 0 when gas moved or nothing did).
float FluidComponent_PipeFlow(FluidPipeEnd *a, FluidPipeEnd *b, float gravity, float area, float dt);
#endif
