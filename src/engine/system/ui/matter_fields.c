/**********************************************************************************************
*
MATTER FIELDS MODULE (implementation)
*
**********************************************************************************************/
#include "system/ui/matter_fields.h"
#include <math.h>   // isfinite
#include <stdio.h>  // snprintf
#include <string.h> // strcmp
#include "editor/undo.h"             // Undo_NoteEdit
#include "entities/entity_registry.h" // EntityRegistry_GetMatter
#include "physics/matter_grid.h"     // MatterGrid_Get, MATTER_*_CELL_SIZE
#include "system/ui/body3d_fields.h" // Body3dFields_SelectedBody
#include "world/matter_body.h"       // MatterBody_Rebuild / Convert / BakeToPieces / SetCellSize
// The fields of the card, as binding keys.
typedef enum MatterField
{
    MATTER_FIELD_CELLS = 0,    // Read-only: "N cells"
    MATTER_FIELD_CELL_SIZE,    // Edge of one matter cell (changes the resolution on the fly)
    MATTER_FIELD_DENSITY,      // Substance
    MATTER_FIELD_HARDNESS,
    MATTER_FIELD_BRITTLENESS,
    MATTER_FIELD_COHESION,
    MATTER_FIELD_MELTING_POINT,
    MATTER_FIELD_VARIATION,
    MATTER_FIELD_NEW_CELL_SIZE // The cell size the next conversion uses (not a body's value)
} MatterField;
// The cell size the next CONVERT uses (panel state, kept across selections).
static float s_new_cell_size = MATTER_DEFAULT_CELL_SIZE;
// Text of the cells read-out (the query hands out a pointer into this).
static char s_cells_text[48];
// Whether `size` is a cell size a grid accepts.
static bool CellSizeInRange(float size)
{
    return isfinite(size) && size >= MATTER_MIN_CELL_SIZE && size <= MATTER_MAX_CELL_SIZE;
}
// The selected 3D body when it is a matter body, else NULL.
static Body3d *SelectedMatterBody(void)
{
    Body3d *body = Body3dFields_SelectedBody();
    return (body && body->id != INVALID_ENTITY_ID && EntityRegistry_GetMatter(body->id)) ? body : NULL;
}
// Read one field of the selected body's matter; BIND_NONE without one (the card is hidden then). The new cell size
// belongs to the panel, so it reads whenever asked.
static BindingValue MatterFields_Query(int key)
{
    if ((MatterField)key == MATTER_FIELD_NEW_CELL_SIZE)
    {
        return (BindingValue){.type = BIND_FLOAT, .as.f = s_new_cell_size};
    }
    const Body3d *body = SelectedMatterBody();
    const MatterComponent *matter = body ? EntityRegistry_GetMatter(body->id) : NULL;
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid)
    {
        return (BindingValue){.type = BIND_NONE};
    }
    switch ((MatterField)key)
    {
    case MATTER_FIELD_CELLS:
    {
        // Just the count: the read-only field is too narrow for more.
        snprintf(s_cells_text, sizeof s_cells_text, "%d cells", grid->solid_count);
        return (BindingValue){.type = BIND_STRING, .as.s = s_cells_text};
    }
    case MATTER_FIELD_CELL_SIZE:
        return (BindingValue){.type = BIND_FLOAT, .as.f = grid->cell_size};
    case MATTER_FIELD_DENSITY:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->substance.density};
    case MATTER_FIELD_HARDNESS:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->substance.hardness};
    case MATTER_FIELD_BRITTLENESS:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->substance.brittleness};
    case MATTER_FIELD_COHESION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->substance.cohesion};
    case MATTER_FIELD_MELTING_POINT:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->substance.melting_point};
    case MATTER_FIELD_VARIATION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->substance.variation};
    default:
        return (BindingValue){.type = BIND_NONE};
    }
}
// Apply an edit to the selected body's matter. The value is checked first, so a refused edit notes no undo step; an
// accepted one notes it before anything changes. A substance field is written and the body rebuilt (the density sets
// the mass); the cell size resamples the grid. False (the field reverts) for a wrong type, a refused value or no
// matter body.
static bool MatterFields_Write(int key, BindingValue value)
{
    if (value.type != BIND_FLOAT)
    {
        return false;
    }
    if ((MatterField)key == MATTER_FIELD_NEW_CELL_SIZE)
    {
        // Panel state only: nothing in the scene changes, so no undo step.
        if (!CellSizeInRange(value.as.f))
        {
            return false;
        }
        s_new_cell_size = value.as.f;
        return true;
    }
    Body3d *body = SelectedMatterBody();
    MatterComponent *matter = body ? EntityRegistry_GetMatter(body->id) : NULL;
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid)
    {
        return false;
    }
    if ((MatterField)key == MATTER_FIELD_CELL_SIZE)
    {
        if (!CellSizeInRange(value.as.f))
        {
            return false;
        }
        if (value.as.f == grid->cell_size)
        {
            return true; // Nothing to resample
        }
        Undo_NoteEdit();
        return MatterBody_SetCellSize(body->id, value.as.f);
    }
    // A substance field: the substance as it would be, validated before it is applied.
    Substance substance = matter->substance;
    switch ((MatterField)key)
    {
    case MATTER_FIELD_DENSITY:
        substance.density = value.as.f;
        break;
    case MATTER_FIELD_HARDNESS:
        substance.hardness = value.as.f;
        break;
    case MATTER_FIELD_BRITTLENESS:
        substance.brittleness = value.as.f;
        break;
    case MATTER_FIELD_COHESION:
        substance.cohesion = value.as.f;
        break;
    case MATTER_FIELD_MELTING_POINT:
        substance.melting_point = value.as.f;
        break;
    case MATTER_FIELD_VARIATION:
        substance.variation = value.as.f;
        break;
    default:
        return false;
    }
    if (!Substance_IsValid(&substance))
    {
        return false;
    }
    Undo_NoteEdit();
    matter->substance = substance;
    return MatterBody_Rebuild(body); // The density decides the mass; the other fields leave it as it was
}
UIBinding MatterFields_ResolveBinding(const char *binding_string)
{
    static const struct
    {
        const char *name;
        MatterField key;
        BindingValueType type;
    } bindings[] = {
        {"sm.matter.cells", MATTER_FIELD_CELLS, BIND_STRING},
        {"sm.matter.cell_size", MATTER_FIELD_CELL_SIZE, BIND_FLOAT},
        {"sm.matter.density", MATTER_FIELD_DENSITY, BIND_FLOAT},
        {"sm.matter.hardness", MATTER_FIELD_HARDNESS, BIND_FLOAT},
        {"sm.matter.brittleness", MATTER_FIELD_BRITTLENESS, BIND_FLOAT},
        {"sm.matter.cohesion", MATTER_FIELD_COHESION, BIND_FLOAT},
        {"sm.matter.melting_point", MATTER_FIELD_MELTING_POINT, BIND_FLOAT},
        {"sm.matter.variation", MATTER_FIELD_VARIATION, BIND_FLOAT},
        {"sm.matter.new_cell_size", MATTER_FIELD_NEW_CELL_SIZE, BIND_FLOAT},
    };
    for (size_t i = 0; binding_string && i < sizeof bindings / sizeof bindings[0]; i++)
    {
        if (!strcmp(binding_string, bindings[i].name))
        {
            return (UIBinding){
                .kind = UI_BIND_SRC_QUERY,
                .query = MatterFields_Query,
                .query_key = (int)bindings[i].key,
                .value_type = bindings[i].type,
                .write = (bindings[i].key == MATTER_FIELD_CELLS) ? NULL : MatterFields_Write, // The count is read-only
                .write_key = (int)bindings[i].key,
            };
        }
    }
    return (UIBinding){.kind = UI_BIND_SRC_NONE};
}
bool MatterFields_SelectedIsMatter(void)
{
    return SelectedMatterBody() != NULL;
}
bool MatterFields_ConvertSelected(void)
{
    const Body3d *body = Body3dFields_SelectedBody();
    if (!body || body->id == INVALID_ENTITY_ID || EntityRegistry_GetMatter(body->id) || !CellSizeInRange(s_new_cell_size))
    {
        return false;
    }
    Undo_NoteEdit(); // The whole conversion is one step
    return MatterBody_Convert(body->id, s_new_cell_size);
}
bool MatterFields_BakeSelected(void)
{
    const Body3d *body = SelectedMatterBody();
    if (!body)
    {
        return false;
    }
    Undo_NoteEdit();
    return MatterBody_BakeToPieces(body->id);
}
