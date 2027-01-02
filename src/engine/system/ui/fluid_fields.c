// FLUID fields: the selected body's fluid, substance and label (COMP FLUID, SUBSTANCE and LABEL cards).
#include "system/ui/fluid_fields.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "common/common.h"
#include "entities/entity_id.h"
#include "entities/entity_registry.h"
#include "entities/entity_components.h"
#include "system/ui/entity_fields.h"
#include "entities/fluid_catalogue.h"
#include "entities/substance_catalogue.h"
#include "system/ui/panel_shared.h"
#include "ui/binding.h"
#include "world/universe.h"
// The selected body's contents, or NULL when there is no selection or no FLUID. Re-resolved every call (an attach or
// remove invalidates the pointer).
static FluidComponent *FluidFields_SelectedFluid(void)
{
    EntityId id = EntityFields_SelectedId();
    return (id != INVALID_ENTITY_ID) ? EntityRegistry_GetFluid(id) : NULL;
}
// DYNAMIC read of the selected body's name (key unused): BIND_NONE without a selection or a LABEL.
BindingValue FluidFields_QueryLabel(int key)
{
    (void)key;
    EntityId id = EntityFields_SelectedId();
    const LabelComponent *label = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetLabel(id) : NULL;
    return label ? (BindingValue){.type = BIND_STRING, .as.s = label->text} : (BindingValue){.type = BIND_NONE};
}
// DYNAMIC write of the selected body's name (key unused). Rejects (the field reverts) a missing LABEL or a name the
// component refuses (empty, too long, not printable ASCII).
bool FluidFields_WriteLabel(int key, BindingValue value)
{
    (void)key;
    EntityId id = EntityFields_SelectedId();
    LabelComponent *label = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetLabel(id) : NULL;
    LabelComponent candidate;
    if (!label || value.type != BIND_STRING || !LabelComponent_Initialise(&candidate, value.as.s))
    {
        return false;
    }
    *label = candidate;
    return true;
}
// The primary entity's SUBSTANCE, or NULL when there is no selection or it has none (valid until an attach or remove).
static Substance *FluidFields_SelectedSubstance(void)
{
    EntityId id = EntityFields_SelectedId();
    return (id != INVALID_ENTITY_ID) ? EntityRegistry_GetSubstance(id) : NULL;
}
// The address of the field a key names in `substance`, or NULL for an unknown key.
static float *SubstanceFieldOf(Substance *substance, int key)
{
    float *fields[SUBSTANCE_FIELD_COUNT] = {&substance->density,        &substance->hardness, &substance->brittleness,
                                            &substance->cohesion,       &substance->melting_point,
                                            &substance->variation,      &substance->grip,     &substance->bounce};
    return (key >= 0 && key < SUBSTANCE_FIELD_COUNT) ? fields[key] : NULL;
}
// DYNAMIC read for one field of the selected body's SUBSTANCE. BIND_NONE when there is no selection or no SUBSTANCE.
BindingValue FluidFields_QuerySubstance(int key)
{
    Substance *substance = FluidFields_SelectedSubstance();
    if (substance && key == SUBSTANCE_FIELD_PRESET)
    {
        const char *name = SubstanceCatalogue_NameOf(substance);
        return (BindingValue){.type = BIND_STRING, .as.s = name ? name : SUBSTANCE_CUSTOM_NAME};
    }
    float *field = substance ? SubstanceFieldOf(substance, key) : NULL;
    return field ? (BindingValue){.type = BIND_FLOAT, .as.f = *field} : (BindingValue){.type = BIND_NONE};
}
// DYNAMIC write for one field of the selected body's SUBSTANCE. The substance is checked as a whole (Substance_IsValid:
// finite, in range), and a value it refuses reverts the field.
bool FluidFields_WriteSubstance(int key, BindingValue value)
{
    Substance *substance = FluidFields_SelectedSubstance();
    if (substance && key == SUBSTANCE_FIELD_PRESET)
    {
        // A preset name copies its values in (an unknown name, "custom" included, reverts the field).
        const SubstancePreset *preset = (value.type == BIND_STRING) ? SubstanceCatalogue_Find(value.as.s) : NULL;
        if (!preset)
        {
            return false;
        }
        *substance = preset->substance;
        return true;
    }
    if (!substance || value.type != BIND_FLOAT || !isfinite(value.as.f))
    {
        return false;
    }
    Substance candidate = *substance;
    float *field = SubstanceFieldOf(&candidate, key);
    if (!field)
    {
        return false;
    }
    *field = value.as.f;
    if (!Substance_IsValid(&candidate))
    {
        return false;
    }
    *substance = candidate;
    return true;
}// DYNAMIC read for one field of the selected body's contents. BIND_NONE when there is no selection or no FLUID.
BindingValue FluidFields_QueryFluid(int key)
{
    const FluidComponent *fluid = FluidFields_SelectedFluid();
    if (!fluid)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    const FluidType *type = FluidCatalogue_Get(fluid->fluid_type);
    switch (key)
    {
    case FLUID_FIELD_TYPE:
        return (BindingValue){ .type = BIND_STRING, .as.s = type ? type->name : UI_NO_VALUE_TEXT };
    case FLUID_FIELD_CAPACITY:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = fluid->capacity };
    case FLUID_FIELD_LIQUID:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = fluid->liquid_volume };
    case FLUID_FIELD_TEMPERATURE:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = fluid->temperature };
    case FLUID_FIELD_PRESSURE:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = FluidComponent_Pressure(fluid) };
    case FLUID_FIELD_BURST:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = fluid->burst_pressure };
    case FLUID_FIELD_PIPE_TO:
        return (BindingValue){ .type = BIND_INT, .as.i = (fluid->pipe_to == INVALID_ENTITY_ID) ? -1 : (int)fluid->pipe_to };
    case FLUID_FIELD_PIPE_AREA:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = fluid->pipe_area };
    case FLUID_FIELD_VALVE:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = fluid->valve };
    case FLUID_FIELD_MASS:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = type ? FluidComponent_LiquidMass(fluid, type->density) : 0.0f };
    default:
        return (BindingValue){ .type = BIND_NONE };
    }
}
// DYNAMIC write for one field of the selected body's contents. The gas amount stays as it is when the capacity, the
// liquid or the temperature change, so the pressure follows them as a sealed container's would; typing a Pressure
// sets the gas amount that gives it. Rejects (false, the field reverts) a missing FLUID, a wrong type, a non-finite
// number, an unknown fluid name, or contents the component refuses (FluidComponent_IsValid: the liquid must fit).
bool FluidFields_WriteFluid(int key, BindingValue value)
{
    FluidComponent *fluid = FluidFields_SelectedFluid();
    if (!fluid)
    {
        return false;
    }
    FluidComponent candidate = *fluid;
    if (key == FLUID_FIELD_PIPE_TO)
    {
        // An entity id, as a launcher's target is typed; a negative one removes the pipe's other end.
        if (value.type != BIND_INT)
        {
            return false;
        }
        candidate.pipe_to = (value.as.i < 0) ? INVALID_ENTITY_ID : (EntityId)value.as.i;
    }
    else if (key == FLUID_FIELD_TYPE)
    {
        if (value.type != BIND_STRING || !FluidCatalogue_IndexFromName(value.as.s, &candidate.fluid_type))
        {
            return false;
        }
    }
    else
    {
        if (value.type != BIND_FLOAT || !isfinite(value.as.f))
        {
            return false;
        }
        switch (key)
        {
        case FLUID_FIELD_CAPACITY:
            candidate.capacity = value.as.f;
            break;
        case FLUID_FIELD_LIQUID:
            candidate.liquid_volume = value.as.f;
            break;
        case FLUID_FIELD_TEMPERATURE:
            candidate.temperature = value.as.f;
            break;
        case FLUID_FIELD_BURST:
            candidate.burst_pressure = value.as.f;
            break;
        case FLUID_FIELD_PIPE_AREA:
            candidate.pipe_area = value.as.f;
            break;
        case FLUID_FIELD_VALVE:
            candidate.valve = value.as.f;
            break;
        case FLUID_FIELD_PRESSURE:
            candidate.gas_amount = FluidComponent_GasForPressure(&candidate, value.as.f);
            break;
        default:
            return false;
        }
    }
    if (!FluidComponent_IsValid(&candidate))
    {
        return false;
    }
    *fluid = candidate;
    return true;
}
