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
#include "world/matter_body.h"       // MatterBody_Rebuild / Convert / BakeToPieces / SetCellSize (a 3D body)
#include "world/matter_entity.h"     // The same for a 2D entity
#include "world/world3d.h"           // World3d_BodyOfId
#include "system/ui/collider2d_fields.h" // Collider2dFields_SelectedEntity (a selected 2D entity)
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
// The selection's primary object (a 3D body, else a 2D entity), as an id; INVALID_ENTITY_ID for none. `out_is_body`
// says which kind it is.
static EntityId SelectedObject(bool *out_is_body)
{
    const Body3d *body = Body3dFields_SelectedBody();
    const Newtonoid2d *entity = body ? NULL : Collider2dFields_SelectedEntity();
    *out_is_body = body != NULL;
    return body ? body->id : (entity ? entity->id : INVALID_ENTITY_ID);
}
// The selected object's id when it is matter (a matter body or a 2D matter entity), else INVALID_ENTITY_ID.
static EntityId SelectedMatterId(bool *out_is_body)
{
    const EntityId id = SelectedObject(out_is_body);
    return (id != INVALID_ENTITY_ID && EntityRegistry_GetMatter(id)) ? id : INVALID_ENTITY_ID;
}
// Make the matter object `id` again from its cells (a 3D body or a 2D entity: world/matter_body.h, matter_entity.h).
static bool RebuildObject(EntityId id, bool is_body)
{
    if (is_body)
    {
        Body3d *body = World3d_BodyOfId(id, NULL);
        return body && MatterBody_Rebuild(body);
    }
    World2d *world = NULL;
    Newtonoid2d *entity = MatterEntity_Get(id, &world);
    return entity && MatterEntity_Rebuild(world, entity);
}
// Read one field of the selected body's matter; BIND_NONE without one (the card is hidden then). The new cell size
// belongs to the panel, so it reads whenever asked.
static BindingValue MatterFields_Query(int key)
{
    if ((MatterField)key == MATTER_FIELD_NEW_CELL_SIZE)
    {
        return (BindingValue){.type = BIND_FLOAT, .as.f = s_new_cell_size};
    }
    bool is_body = false;
    const EntityId id = SelectedMatterId(&is_body);
    const MatterComponent *matter = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(id) : NULL;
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
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->palette.entries[0].density};
    case MATTER_FIELD_HARDNESS:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->palette.entries[0].hardness};
    case MATTER_FIELD_BRITTLENESS:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->palette.entries[0].brittleness};
    case MATTER_FIELD_COHESION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->palette.entries[0].cohesion};
    case MATTER_FIELD_MELTING_POINT:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->palette.entries[0].melting_point};
    case MATTER_FIELD_VARIATION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->palette.entries[0].variation};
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
    bool is_body = false;
    const EntityId id = SelectedMatterId(&is_body);
    MatterComponent *matter = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(id) : NULL;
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
        return is_body ? MatterBody_SetCellSize(id, value.as.f) : MatterEntity_SetCellSize(id, value.as.f);
    }
    // A substance field: the substance as it would be, validated before it is applied.
    // The panel edits material 1's substance (a list of the palette's materials comes with painting).
    Substance substance = matter->palette.entries[0];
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
    matter->palette.entries[0] = substance;
    return RebuildObject(id, is_body); // The density decides the mass; the other fields leave it as it was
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
    bool is_body = false;
    return SelectedMatterId(&is_body) != INVALID_ENTITY_ID;
}
bool MatterFields_ConvertSelected(void)
{
    bool is_body = false;
    const EntityId id = SelectedObject(&is_body);
    if (id == INVALID_ENTITY_ID || EntityRegistry_GetMatter(id) || !CellSizeInRange(s_new_cell_size))
    {
        return false;
    }
    Undo_NoteEdit(); // The whole conversion is one step
    return is_body ? MatterBody_Convert(id, s_new_cell_size) : MatterEntity_Convert(id, s_new_cell_size);
}
bool MatterFields_BakeSelected(void)
{
    bool is_body = false;
    const EntityId id = SelectedMatterId(&is_body);
    if (id == INVALID_ENTITY_ID)
    {
        return false;
    }
    Undo_NoteEdit();
    return is_body ? MatterBody_BakeToPieces(id) : MatterEntity_BakeToPieces(id);
}
