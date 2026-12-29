/**********************************************************************************************
*
FLUID CATALOGUE MODULE
*
The fluid types a container can hold (entities/fluid.h), loaded once at boot from fluids/ (its .json files) as the tile catalogue
loads tiles/ (world/tile_catalogue.h): one file a fluid, named by its file stem, in a deterministic (sorted) order. A
fluid file holds "density" (1 is water's; the units of entities/fluid.h), "viscosity" (Pa s, water 0.001; read by the
leak stage) and "colour" ([r, g, b, a], how the liquid is drawn). A component names its fluid by index; saves write the
name, so a changed set of files still finds its fluids.
*
**********************************************************************************************/
#ifndef FLUID_CATALOGUE_H
#define FLUID_CATALOGUE_H
#include <stdbool.h>
#include "common/common.h" // ColourRgba
// Longest stored fluid name (the file stem), as a tile's.
#define FLUID_NAME_MAX 64
// The largest density and viscosity a fluid file may give.
#define FLUID_MAX_DENSITY 100.0f
#define FLUID_MAX_VISCOSITY 1.0e6f
#define FLUID_MAX_DAMAGE 1.0e6f
#define FLUID_MAX_SPECIFIC_HEAT 1.0e5f
#define FLUID_MAX_HEAT 1.0e6f
// One fluid type: its name and what it is.
typedef struct FluidType
{
    char name[FLUID_NAME_MAX];
    float density;   // Mass per unit volume (1 = water), > 0
    float viscosity; // Pa s, >= 0
    ColourRgba colour;
    float damage_per_second; // Health a body loses a second in it at full contact (a corrosive, hot or toxic fluid), >= 0
    float specific_heat;     // kJ / (t K): the heat a tonne takes to warm a kelvin (water 4180), > 0
    float heat;              // kW / m^3: what it gives off while held (a reacting fluid; 0 none), >= 0
} FluidType;
// Load fluids/ (its .json files) into the catalogue (once; a second call does nothing). A malformed file is skipped with a warning.
void InitFluidCatalogue(void);
// Release the catalogue's storage (idempotent).
void DisposeFluidCatalogue(void);
// How many fluid types there are (0 before InitFluidCatalogue or with no files).
int FluidCatalogue_Count(void);
// Fluid type `index`, or NULL when out of range.
const FluidType *FluidCatalogue_Get(int index);
// The index of the fluid named `name` (case-sensitive). False when there is none.
bool FluidCatalogue_IndexFromName(const char *name, int *out_index);
#endif
