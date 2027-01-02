/* FLUID FIELDS MODULE: the selected body's fluid, substance and label (COMP FLUID, SUBSTANCE and LABEL cards); bound as query and write callbacks by the State Manager panel. */
#ifndef FLUID_FIELDS_H
#define FLUID_FIELDS_H
#include <stdbool.h>
#include "ui/binding.h" // BindingValue
// Substance field keys for the query/write pair below, in the card's order.
enum
{
    SUBSTANCE_FIELD_DENSITY = 0,
    SUBSTANCE_FIELD_HARDNESS,
    SUBSTANCE_FIELD_BRITTLENESS,
    SUBSTANCE_FIELD_COHESION,
    SUBSTANCE_FIELD_MELTING_POINT,
    SUBSTANCE_FIELD_VARIATION,
    SUBSTANCE_FIELD_GRIP,
    SUBSTANCE_FIELD_BOUNCE,
    SUBSTANCE_FIELD_COUNT
};
// A key that is no float field (it has no textbox): the name of the preset the values equal ("custom" for none). Writing
// a name copies that preset in. The card's preset dropdown reads and writes it through the pair below.
#define SUBSTANCE_FIELD_PRESET SUBSTANCE_FIELD_COUNT
// DYNAMIC read for one field of the selected body's contents. BIND_NONE when there is no selection or no FLUID.
BindingValue FluidFields_QueryFluid(int key);
// DYNAMIC write for one field of the selected body's contents. The gas amount stays as it is when the capacity, the
// liquid or the temperature change, so the pressure follows them as a sealed container's would; typing a Pressure
// sets the gas amount that gives it. Rejects (false, the field reverts) a missing FLUID, a wrong type, a non-finite
// number, an unknown fluid name, or contents the component refuses (FluidComponent_IsValid: the liquid must fit).
bool FluidFields_WriteFluid(int key, BindingValue value);
// DYNAMIC read for one field of the selected body's SUBSTANCE. BIND_NONE when there is no selection or no SUBSTANCE.
BindingValue FluidFields_QuerySubstance(int key);
// DYNAMIC write for one field of the selected body's SUBSTANCE. The substance is checked as a whole (Substance_IsValid:
// finite, in range), and a value it refuses reverts the field.
bool FluidFields_WriteSubstance(int key, BindingValue value);
// DYNAMIC read of the selected body's name (key unused): BIND_NONE without a selection or a LABEL.
BindingValue FluidFields_QueryLabel(int key);
// DYNAMIC write of the selected body's name (key unused). Rejects (the field reverts) a missing LABEL or a name the
// component refuses (empty, too long, not printable ASCII).
bool FluidFields_WriteLabel(int key, BindingValue value);
// Fluid field keys for the shared fluid query/write pair below.
enum
{
    FLUID_FIELD_TYPE = 0,    // The fluid's name (a string)
    FLUID_FIELD_CAPACITY,    // m^3
    FLUID_FIELD_LIQUID,      // m^3
    FLUID_FIELD_TEMPERATURE, // K
    FLUID_FIELD_PRESSURE,    // kPa (derived; writing it sets the gas amount)
    FLUID_FIELD_BURST,       // kPa (0: never bursts)
    FLUID_FIELD_PIPE_TO,     // The other container's entity id (an int; -1 none)
    FLUID_FIELD_PIPE_AREA,   // m^2
    FLUID_FIELD_VALVE,       // 0 .. 1
    FLUID_FIELD_MASS,        // The liquid's mass (read-only)
};
#endif // FLUID_FIELDS_H
