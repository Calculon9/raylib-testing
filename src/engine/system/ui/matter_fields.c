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
#include "colour/colour.h"           // Colour_ParseText / Colour_FormatText (a look's colour)
#include "resources/texture_registry.h" // A look's texture
#include "system/ui/body3d_fields.h" // Body3dFields_SelectedBody
#include "entities/substance_catalogue.h" // SubstanceCatalogue_Find / NameOf (the preset field)
#include "world/matter_body3d.h"       // MatterBody3d_Rebuild / Convert / BakeToPieces / SetCellSize (a 3D body)
#include "world/matter_body2d.h"     // The same for a 2D body
#include "world/world3d.h"           // World3d_GetBody
#include "system/ui/collider2d_fields.h" // Collider2dFields_SelectedBody (a selected 2D body)
// The fields of the card, as binding keys.
typedef enum MatterField
{
    MATTER_FIELD_CELLS = 0,    // Read-only: "N cells"
    MATTER_FIELD_CELL_SIZE,    // Edge of one matter cell (changes the resolution on the fly)
    MATTER_FIELD_DENSITY,      // Substance
    MATTER_FIELD_HARDNESS,
    MATTER_FIELD_BRITTLENESS,
    MATTER_FIELD_COHESION,
    MATTER_FIELD_VARIATION,
    MATTER_FIELD_NEW_CELL_SIZE, // The cell size the next conversion uses (not a body's value)
    MATTER_FIELD_MATERIAL,       // Read-only: the active material, "m of n"
    MATTER_FIELD_MATERIAL_CELLS, // Read-only: the active material's cells, "N cells"
    MATTER_FIELD_LOOK_TEXTURE,   // The active material's look: its texture path ("" for none; "@cell:edge" etc.)
    MATTER_FIELD_LOOK_COLOUR,    // Its colour (text; "" for the object's fill colour)
    MATTER_FIELD_LOOK_VARIETY,   // Its per-cell brightness variety, 0 .. MATTER_MAX_VARIETY
    MATTER_FIELD_GRIP,           // Substance: friction multiplier at contacts on its cells
    MATTER_FIELD_BOUNCE          // Substance: restitution multiplier at contacts on its cells
} MatterField;
// The cell size the next CONVERT uses (panel state, kept across selections).
static float s_new_cell_size = MATTER_DEFAULT_CELL_SIZE;
// The ACTIVE material (1 .. MATTER_MAX_MATERIALS): the one MATTER PAINT paints and the substance fields edit. Panel
// state, kept across selections and read clamped to the selected object's palette.
static int s_active_material = 1;
// Text of the material read-out.
static char s_material_text[48];
// Text of the look's texture path or colour (the query hands out a pointer into this).
static char s_look_text[TEXTURE_REGISTRY_PATH_MAX];
// Text of the cells read-out (the query hands out a pointer into this).
static char s_cells_text[48];
// Whether `size` is a cell size a grid accepts.
static bool CellSizeInRange(float size)
{
    return isfinite(size) && size >= MATTER_MIN_CELL_SIZE && size <= MATTER_MAX_CELL_SIZE;
}
// The selection's primary object (a 3D body, else a 2D body), as an id; INVALID_ENTITY_ID for none. `out_is_body`
// says which kind it is.
static EntityId SelectedEntity(bool *out_is_body)
{
    const Body3d *body = Body3dFields_SelectedBody();
    const Body2d *entity = body ? NULL : Collider2dFields_SelectedBody();
    *out_is_body = body != NULL;
    return body ? body->id : (entity ? entity->id : INVALID_ENTITY_ID);
}
// The selected object's id when it is matter (a matter body or a 2D matter entity), else INVALID_ENTITY_ID.
static EntityId SelectedMatterId(bool *out_is_body)
{
    const EntityId id = SelectedEntity(out_is_body);
    return (id != INVALID_ENTITY_ID && EntityRegistry_GetMatter(id)) ? id : INVALID_ENTITY_ID;
}
// The active material within `palette` (the panel's choice, held to the palette's size).
static int ActiveIn(const MatterPalette *palette)
{
    return (s_active_material > palette->count) ? palette->count : (s_active_material < 1 ? 1 : s_active_material);
}
// How many of the grid's cells hold `material`. The read-out asks every frame, so the answer is cached until the grid
// (its address or its revision) or the material changes; a count visits EMPTY and UNIFORM chunks by their records.
static int CountMaterial(const MatterGrid *grid, int material)
{
    static const MatterGrid *s_grid = NULL;
    static unsigned int s_revision = 0;
    static int s_material = 0, s_count = 0;
    if (grid == s_grid && grid->revision == s_revision && material == s_material)
    {
        return s_count;
    }
    int count = 0;
    for (int c = 0; c < MatterGrid_ChunkCount(grid); c++)
    {
        const MatterChunk *chunk = &grid->chunks[c];
        if (!chunk->cells)
        {
            count += (chunk->count != 0 && chunk->material == material) ? chunk->count : 0;
            continue;
        }
        // MIXED: every cell byte (those outside the grid are 0, so never a material).
        for (int i = 0; i < MATTER_CHUNK_CELLS; i++)
        {
            count += (chunk->cells[i] == material) ? 1 : 0;
        }
    }
    s_grid = grid;
    s_revision = grid->revision;
    s_material = material;
    s_count = count;
    return count;
}
// Make the matter object `id` again from its cells (a 3D body or a 2D body: world/matter_body3d.h, matter_body2d.h).
static bool RebuildEntity(EntityId id, bool is_body)
{
    if (is_body)
    {
        Body3d *body = World3d_GetBody(id, NULL);
        return body && MatterBody3d_Rebuild(body);
    }
    World2d *world = NULL;
    Body2d *entity = MatterBody2d_Get(id, &world);
    return entity && MatterBody2d_Rebuild(world, entity);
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
    case MATTER_FIELD_MATERIAL:
    {
        const int active = ActiveIn(&matter->palette);
        snprintf(s_material_text, sizeof s_material_text, "%d of %d", active, matter->palette.count);
        return (BindingValue){.type = BIND_STRING, .as.s = s_material_text};
    }
    case MATTER_FIELD_MATERIAL_CELLS:
        snprintf(s_material_text, sizeof s_material_text, "%d cells", CountMaterial(grid, ActiveIn(&matter->palette)));
        return (BindingValue){.type = BIND_STRING, .as.s = s_material_text};
    case MATTER_FIELD_LOOK_TEXTURE:
    {
        const char *path = TextureRegistry_GetPath(matter->palette.looks[ActiveIn(&matter->palette) - 1].texture_id);
        snprintf(s_look_text, sizeof s_look_text, "%s", path ? path : "");
        return (BindingValue){.type = BIND_STRING, .as.s = s_look_text};
    }
    case MATTER_FIELD_LOOK_COLOUR:
    {
        const ColourRgba colour = matter->palette.looks[ActiveIn(&matter->palette) - 1].colour;
        s_look_text[0] = '\0';
        if (colour.a > 0)
        {
            Colour_FormatText(colour, s_look_text, sizeof s_look_text); // Empty: the object's fill colour
        }
        return (BindingValue){.type = BIND_STRING, .as.s = s_look_text};
    }
    case MATTER_FIELD_LOOK_VARIETY:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->palette.looks[ActiveIn(&matter->palette) - 1].variety};
    case MATTER_FIELD_DENSITY:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->palette.entries[ActiveIn(&matter->palette) - 1].density};
    case MATTER_FIELD_HARDNESS:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->palette.entries[ActiveIn(&matter->palette) - 1].hardness};
    case MATTER_FIELD_BRITTLENESS:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->palette.entries[ActiveIn(&matter->palette) - 1].brittleness};
    case MATTER_FIELD_COHESION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->palette.entries[ActiveIn(&matter->palette) - 1].cohesion};
    case MATTER_FIELD_VARIATION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->palette.entries[ActiveIn(&matter->palette) - 1].variation};
    case MATTER_FIELD_GRIP:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->palette.entries[ActiveIn(&matter->palette) - 1].grip};
    case MATTER_FIELD_BOUNCE:
        return (BindingValue){.type = BIND_FLOAT, .as.f = matter->palette.entries[ActiveIn(&matter->palette) - 1].bounce};
    default:
        return (BindingValue){.type = BIND_NONE};
    }
}
// Apply a text edit to the active material's look: its texture (a path, or a generated "@" name, loaded through the
// texture registry; "" for none) or its colour (Colour_ParseText; "" for the object's fill colour). Refused (the field
// reverts) for a texture that cannot be loaded or a colour that does not parse. The look changes only how the cells are
// drawn, so nothing is rebuilt.
static bool WriteLookText(MatterField key, BindingValue value)
{
    bool is_body = false;
    const EntityId id = SelectedMatterId(&is_body);
    MatterComponent *matter = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(id) : NULL;
    if (!matter || value.type != BIND_STRING || !value.as.s)
    {
        return false;
    }
    MatterLook look = matter->palette.looks[ActiveIn(&matter->palette) - 1];
    if (key == MATTER_FIELD_LOOK_TEXTURE)
    {
        // A built-in cell look may be typed by its bare name ("bevel" for "@cell:bevel").
        static const char *const builtin[] = {"edge", "bevel", "dot", "plain"};
        char name[TEXTURE_REGISTRY_PATH_MAX];
        snprintf(name, sizeof name, "%s", value.as.s);
        for (size_t i = 0; i < sizeof builtin / sizeof builtin[0]; i++)
        {
            if (!strcmp(value.as.s, builtin[i]))
            {
                snprintf(name, sizeof name, "@cell:%s", builtin[i]);
            }
        }
        look.texture_id = INVALID_TEXTURE_ID;
        if (name[0] != '\0' && (look.texture_id = TextureRegistry_LoadOrGet(name)) == INVALID_TEXTURE_ID)
        {
            return false; // Logged by the registry
        }
    }
    else if (value.as.s[0] == '\0')
    {
        look.colour = (ColourRgba){0, 0, 0, 0}; // The object's fill colour
    }
    else if (!Colour_ParseText(value.as.s, &look.colour))
    {
        return false;
    }
    else if (look.colour.a == 0)
    {
        look.colour.a = 255; // A typed colour is meant to show (alpha 0 would mean "the fill colour")
    }
    Undo_NoteEdit();
    matter->palette.looks[ActiveIn(&matter->palette) - 1] = look;
    return true;
}
// The name of the substance preset the active material's values equal, or "custom" when they match none. NULL
// without a selected matter object.
const char *MatterFields_PresetName(void)
{
    bool is_body = false;
    const EntityId id = SelectedMatterId(&is_body);
    const MatterComponent *matter = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(id) : NULL;
    if (!matter)
    {
        return NULL;
    }
    const char *name = SubstanceCatalogue_NameOf(&matter->palette.entries[ActiveIn(&matter->palette) - 1]);
    return name ? name : SUBSTANCE_CUSTOM_NAME;
}
static bool MatterFields_Write(int key, BindingValue value); // Defined below
// The active material's look texture as stored ("" for none, "@cell:edge" and so on), or NULL without a selected matter
// object. Borrowed: valid until the next call.
const char *MatterFields_LookTexture(void)
{
    const BindingValue value = MatterFields_Query(MATTER_FIELD_LOOK_TEXTURE);
    return (value.type == BIND_STRING) ? value.as.s : NULL;
}
// Set the active material's look texture to `path` ("" for none), as one undo step. False (nothing changed) when the
// texture cannot be loaded or there is no matter object.
bool MatterFields_ApplyLookTexture(const char *path)
{
    return MatterFields_Write(MATTER_FIELD_LOOK_TEXTURE, (BindingValue){.type = BIND_STRING, .as.s = path});
}
// Copy the preset called `name` over the active material's substance and rebuild the body (the density sets the mass),
// as one undo step. False (nothing changed) for an unknown name or no matter object.
bool MatterFields_ApplyPreset(const char *name)
{
    bool is_body = false;
    const EntityId id = SelectedMatterId(&is_body);
    MatterComponent *matter = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(id) : NULL;
    const SubstancePreset *preset = SubstanceCatalogue_Find(name);
    if (!matter || !preset)
    {
        return false;
    }
    Undo_NoteEdit();
    matter->palette.entries[ActiveIn(&matter->palette) - 1] = preset->substance;
    return RebuildEntity(id, is_body);
}
// Apply an edit to the selected body's matter. The value is checked first, so a refused edit notes no undo step; an
// accepted one notes it before anything changes. A substance field is written and the body rebuilt (the density sets
// the mass); the cell size resamples the grid. False (the field reverts) for a wrong type, a refused value or no
// matter body.
static bool MatterFields_Write(int key, BindingValue value)
{
    if (key == MATTER_FIELD_LOOK_TEXTURE || key == MATTER_FIELD_LOOK_COLOUR)
    {
        return WriteLookText((MatterField)key, value);
    }
    if (value.type != BIND_FLOAT)
    {
        return false;
    }
    if ((MatterField)key == MATTER_FIELD_LOOK_VARIETY)
    {
        bool is_body = false;
        const EntityId id = SelectedMatterId(&is_body);
        MatterComponent *matter = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(id) : NULL;
        if (!matter || !isfinite(value.as.f) || value.as.f < 0.0f || value.as.f > MATTER_MAX_VARIETY)
        {
            return false;
        }
        Undo_NoteEdit();
        matter->palette.looks[ActiveIn(&matter->palette) - 1].variety = value.as.f; // A look only: nothing to rebuild
        return true;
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
        return is_body ? MatterBody3d_SetCellSize(id, value.as.f) : MatterBody2d_SetCellSize(id, value.as.f);
    }
    // A substance field: the substance as it would be, validated before it is applied.
    // The substance fields edit the active material's substance.
    const int active = ActiveIn(&matter->palette);
    Substance substance = matter->palette.entries[active - 1];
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
    case MATTER_FIELD_VARIATION:
        substance.variation = value.as.f;
        break;
    case MATTER_FIELD_GRIP:
        substance.grip = value.as.f;
        break;
    case MATTER_FIELD_BOUNCE:
        substance.bounce = value.as.f;
        break;
    default:
        return false;
    }
    if (!Substance_IsValid(&substance))
    {
        return false;
    }
    Undo_NoteEdit();
    matter->palette.entries[active - 1] = substance;
    return RebuildEntity(id, is_body); // The density decides the mass; the other fields leave it as it was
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
        {"sm.matter.variation", MATTER_FIELD_VARIATION, BIND_FLOAT},
        {"sm.matter.new_cell_size", MATTER_FIELD_NEW_CELL_SIZE, BIND_FLOAT},
        {"sm.matter.material", MATTER_FIELD_MATERIAL, BIND_STRING},
        {"sm.matter.material_cells", MATTER_FIELD_MATERIAL_CELLS, BIND_STRING},
        {"sm.matter.look_colour", MATTER_FIELD_LOOK_COLOUR, BIND_STRING},
        {"sm.matter.look_variety", MATTER_FIELD_LOOK_VARIETY, BIND_FLOAT},
        {"sm.matter.grip", MATTER_FIELD_GRIP, BIND_FLOAT},
        {"sm.matter.bounce", MATTER_FIELD_BOUNCE, BIND_FLOAT},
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
                // The read-outs (the count and the active material) take no writes.
                .write = (bindings[i].key == MATTER_FIELD_CELLS || bindings[i].key == MATTER_FIELD_MATERIAL ||
                          bindings[i].key == MATTER_FIELD_MATERIAL_CELLS)
                             ? NULL
                             : MatterFields_Write,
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
    const EntityId id = SelectedEntity(&is_body);
    if (id == INVALID_ENTITY_ID || EntityRegistry_GetMatter(id) || !CellSizeInRange(s_new_cell_size))
    {
        return false;
    }
    Undo_NoteEdit(); // The whole conversion is one step
    return is_body ? MatterBody3d_Convert(id, s_new_cell_size) : MatterBody2d_Convert(id, s_new_cell_size);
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
    return is_body ? MatterBody3d_BakeToPieces(id) : MatterBody2d_BakeToPieces(id);
}

int MatterFields_ActiveMaterial(EntityId id)
{
    const MatterComponent *matter = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(id) : NULL;
    return matter ? ActiveIn(&matter->palette) : 0;
}

void MatterFields_StepMaterial(int delta)
{
    bool is_body = false;
    const EntityId id = SelectedMatterId(&is_body);
    const MatterComponent *matter = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(id) : NULL;
    if (!matter)
    {
        return;
    }
    // Panel state only (no undo step); wraps round the palette.
    const int count = matter->palette.count;
    s_active_material = ((ActiveIn(&matter->palette) - 1 + delta) % count + count) % count + 1;
}

bool MatterFields_AddMaterial(void)
{
    bool is_body = false;
    const EntityId id = SelectedMatterId(&is_body);
    MatterComponent *matter = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(id) : NULL;
    if (!matter || matter->palette.count >= MATTER_MAX_MATERIALS)
    {
        return false;
    }
    // The new material starts as a copy of the active one (so its values are a sensible start) and becomes active. No
    // cell holds it yet, so nothing physical changes until it is painted.
    Undo_NoteEdit();
    const int active = ActiveIn(&matter->palette);
    matter->palette.entries[matter->palette.count] = matter->palette.entries[active - 1];
    matter->palette.looks[matter->palette.count] = matter->palette.looks[active - 1];
    matter->palette.count++;
    s_active_material = matter->palette.count;
    return true;
}

bool MatterFields_RemoveMaterial(void)
{
    bool is_body = false;
    const EntityId id = SelectedMatterId(&is_body);
    MatterComponent *matter = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(id) : NULL;
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid || matter->palette.count <= 1)
    {
        return false; // An object always keeps one material
    }
    // The active material's cells become material 1 (or 2, when 1 itself goes, which then moves down to 1), and every
    // later material moves down one, so the palette has no gap.
    Undo_NoteEdit();
    const int removed = ActiveIn(&matter->palette);
    int map[MATTER_GRID_MAX_MATERIAL + 1];
    for (int m = 0; m <= MATTER_GRID_MAX_MATERIAL; m++)
    {
        map[m] = (m > removed) ? m - 1 : m;
    }
    map[removed] = 1; // Material 1 is either kept (removed > 1) or the old material 2 moved down (removed == 1)
    MatterGrid_RemapMaterials(grid, map);
    Body3d *body = is_body ? World3d_GetBody(id, NULL) : NULL;
    for (int p = 0; body && p < body->piece_count; p++)
    {
        // The body's own pieces name materials too (0 reads as 1); the derived hull names none.
        Body3dPiece *piece = &body->pieces[p];
        const int named = (piece->material >= 1 && piece->material <= MATTER_GRID_MAX_MATERIAL) ? piece->material : 1;
        piece->material = (piece->role == PIECE_ROLE_MATTER_HULL) ? 0 : map[named];
    }
    for (int i = removed - 1; i < matter->palette.count - 1; i++)
    {
        matter->palette.entries[i] = matter->palette.entries[i + 1];
        matter->palette.looks[i] = matter->palette.looks[i + 1];
    }
    matter->palette.count--;
    s_active_material = (removed > matter->palette.count) ? matter->palette.count : removed;
    return RebuildEntity(id, is_body);
}

bool MatterFields_FillAll(void)
{
    bool is_body = false;
    const EntityId id = SelectedMatterId(&is_body);
    MatterComponent *matter = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(id) : NULL;
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid)
    {
        return false;
    }
    // Every matter cell becomes the active material.
    const int active = ActiveIn(&matter->palette);
    int map[MATTER_GRID_MAX_MATERIAL + 1];
    for (int m = 0; m <= MATTER_GRID_MAX_MATERIAL; m++)
    {
        map[m] = active;
    }
    Undo_NoteEdit();
    if (MatterGrid_RemapMaterials(grid, map) == 0)
    {
        return true; // Already all that material
    }
    return RebuildEntity(id, is_body);
}
