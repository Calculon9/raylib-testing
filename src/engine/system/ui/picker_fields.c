// Catalogue pickers: dropdown buttons on the State Manager cards that choose a preset, fluid, texture or material by name.
#include "system/ui/picker_fields.h"
#include <stdint.h> // intptr_t (the picker rides in a callback's user data)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "entities/entity_registry.h"
#include "entities/fluid_catalogue.h"
#include "entities/substance_catalogue.h"
#include "resources/texture_catalogue.h"
#include "system/ui/body3d_fields.h"
#include "system/ui/dropdown.h"
#include "system/ui/entity_fields.h"
#include "system/ui/fluid_fields.h"
#include "system/ui/matter_fields.h"
#include "system/ui/panel_shared.h"
#include "system/ui/sprite_fields.h"
#include "system/ui/textures_fields.h"
#include "system/view_host_system.h"
// ---------------------------------------------------------------------------------------------------------------
// Catalogue pickers: a button that shows the current preset, fluid or texture and opens the shared dropdown
// (system/ui/dropdown.h) with the catalogue's names; picking one writes it through the card's own writer, so it is checked as a typed value
// would be. The substance presets and the textures are re-read from their folders as the list opens (nothing holds an
// index into them: a component stores a path); the fluids are loaded once (a component holds an index into them), so a new
// fluid file needs a restart.
// ---------------------------------------------------------------------------------------------------------------
typedef enum SmPicker
{
    SM_PICKER_SUBSTANCE,      // The SUBSTANCE card's preset
    SM_PICKER_MATTER,         // The Matter card's preset (for its active material)
    SM_PICKER_FLUID,          // The FLUID card's fluid
    SM_PICKER_PIECE_MATERIAL, // The COLLIDER card's chosen piece of a matter body: the palette material it weighs as
    SM_PICKER_SPRITE_TEXTURE, // The SPRITE card's texture
    SM_PICKER_MATTER_TEXTURE, // The Matter card's look texture (for its active material)
    SM_PICKER_SLOT_TEXTURE,   // The TEXTURES card's slot textures: this one and the next TEXTURES_MAX_SLOTS - 1
    SM_PICKER_COUNT = SM_PICKER_SLOT_TEXTURE + TEXTURES_MAX_SLOTS
} SmPicker;
_Static_assert(TEXTURE_CATALOGUE_MAX <= DROPDOWN_MAX_ITEMS, "The texture list must fit the dropdown's item slots");
static struct SmPickerState
{
    UIElement *button;
    char shown[96]; // The text it shows now (rewritten only when it changes)
} s_pickers[SM_PICKER_COUNT];
static ViewHostSystem *s_host = NULL; // The panel the dropdown lists open inside (set by PickerFields_Register)
// Whether the picker chooses a texture (its list is the texture catalogue and its value a path).
static bool SmPicker_IsTexture(SmPicker picker)
{
    return picker >= SM_PICKER_SPRITE_TEXTURE;
}
// The button's text before the name.
static const char *SmPicker_Caption(SmPicker picker)
{
    if (picker == SM_PICKER_PIECE_MATERIAL)
    {
        return "Material: ";
    }
    return SmPicker_IsTexture(picker) ? "Texture: " : (picker == SM_PICKER_FLUID ? "Fluid: " : "Preset: ");
}
// The matter component of the selected body (whose palette the material picker lists), or NULL.
static const MatterComponent *SmPicker_SelectedMatter(void)
{
    const EntityId id = EntityFields_SelectedId();
    return (id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(id) : NULL;
}
// The number of a material as text ("1" ..), kept in static storage: a dropdown value and a picker's current value.
static const char *SmPicker_MaterialNumber(int material)
{
    static char numbers[MATTER_MAX_MATERIALS + 1][8];
    const int slot = (material >= 1 && material <= MATTER_MAX_MATERIALS) ? material : 0;
    snprintf(numbers[slot], sizeof numbers[slot], "%d", material);
    return numbers[slot];
}
// How many items the picker lists.
static int SmPicker_Count(SmPicker picker)
{
    if (picker == SM_PICKER_PIECE_MATERIAL)
    {
        const MatterComponent *matter = SmPicker_SelectedMatter();
        return matter ? matter->palette.count : 0;
    }
    if (SmPicker_IsTexture(picker))
    {
        return TextureCatalogue_Count();
    }
    return (picker == SM_PICKER_FLUID) ? FluidCatalogue_Count() : SubstanceCatalogue_Count();
}
// The text of item `index`, or "" when out of range.
static const char *SmPicker_ItemLabel(SmPicker picker, int index)
{
    if (picker == SM_PICKER_PIECE_MATERIAL)
    {
        // "2: steel" (the preset its values equal), or just "2".
        static char labels[MATTER_MAX_MATERIALS][64];
        const MatterComponent *matter = SmPicker_SelectedMatter();
        if (!matter || index < 0 || index >= matter->palette.count)
        {
            return "";
        }
        const char *name = SubstanceCatalogue_NameOf(&matter->palette.entries[index]);
        snprintf(labels[index], sizeof labels[index], name ? "%d: %s" : "%d", index + 1, name);
        return labels[index];
    }
    if (SmPicker_IsTexture(picker))
    {
        return TextureCatalogue_Label(index);
    }
    if (picker == SM_PICKER_FLUID)
    {
        const FluidType *fluid = FluidCatalogue_Get(index);
        return fluid ? fluid->name : "";
    }
    const SubstancePreset *preset = SubstanceCatalogue_Get(index);
    return preset ? preset->name : "";
}
// The value item `index` writes: its name, or for a texture its path ("" for none), or a material's number.
static const char *SmPicker_ItemValue(SmPicker picker, int index)
{
    if (picker == SM_PICKER_PIECE_MATERIAL)
    {
        return SmPicker_MaterialNumber(index + 1);
    }
    if (SmPicker_IsTexture(picker))
    {
        const char *path = TextureCatalogue_Path(index);
        return path ? path : "";
    }
    return SmPicker_ItemLabel(picker, index);
}
// The value the selected body has for this picker (a name, or a texture path), or NULL when it has no such component.
static const char *SmPicker_Current(SmPicker picker)
{
    BindingValue value = {.type = BIND_NONE};
    switch (picker)
    {
    case SM_PICKER_SUBSTANCE:
        value = FluidFields_QuerySubstance(SUBSTANCE_FIELD_PRESET);
        break;
    case SM_PICKER_MATTER:
        return MatterFields_PresetName();
    case SM_PICKER_FLUID:
        value = FluidFields_QueryFluid(FLUID_FIELD_TYPE);
        break;
    case SM_PICKER_PIECE_MATERIAL:
    {
        const int material = Body3dFields_PieceMaterial();
        return (material > 0) ? SmPicker_MaterialNumber(material) : NULL;
    }
    case SM_PICKER_SPRITE_TEXTURE:
        value = SpriteFields_Query(SPRITE_FIELD_TEXTURE);
        break;
    case SM_PICKER_MATTER_TEXTURE:
        return MatterFields_LookTexture();
    default:
        value = TexturesFields_Query(TEXTURES_KEY(picker - SM_PICKER_SLOT_TEXTURE, TEXTURES_ITEM_TEXTURE));
        break;
    }
    return (value.type == BIND_STRING) ? value.as.s : NULL;
}
// Write the value to the selected body, as the card's field would. False when it is refused.
static bool SmPicker_Apply(SmPicker picker, const char *value)
{
    const BindingValue text = {.type = BIND_STRING, .as.s = value};
    switch (picker)
    {
    case SM_PICKER_SUBSTANCE:
        return FluidFields_WriteSubstance(SUBSTANCE_FIELD_PRESET, text);
    case SM_PICKER_MATTER:
        return MatterFields_ApplyPreset(value);
    case SM_PICKER_FLUID:
        return FluidFields_WriteFluid(FLUID_FIELD_TYPE, text);
    case SM_PICKER_PIECE_MATERIAL:
        return Body3dFields_SetPieceMaterial(atoi(value));
    case SM_PICKER_SPRITE_TEXTURE:
        return SpriteFields_Write(SPRITE_FIELD_TEXTURE, text);
    case SM_PICKER_MATTER_TEXTURE:
        return MatterFields_ApplyLookTexture(value);
    default:
        return TexturesFields_Write(TEXTURES_KEY(picker - SM_PICKER_SLOT_TEXTURE, TEXTURES_ITEM_TEXTURE), text);
    }
}
// Dropdown callbacks: the item text, and a pick (`user` carries the picker).
static const char *SmPicker_Label(int index, void *user)
{
    return SmPicker_ItemLabel((SmPicker)(intptr_t)user, index);
}
static void SmPicker_Pick(int index, void *user)
{
    const SmPicker picker = (SmPicker)(intptr_t)user;
    SmPicker_Apply(picker, SmPicker_ItemValue(picker, index));
}
// Open the picker's list under its button, the current value lit.
static void SmPicker_Open(SmPicker picker)
{
    // Read the folder again so a file added since the last open shows up (not the fluids: see above).
    if (SmPicker_IsTexture(picker))
    {
        TextureCatalogue_Refresh();
    }
    else if (picker != SM_PICKER_FLUID)
    {
        SubstanceCatalogue_Refresh();
    }
    const char *current = SmPicker_Current(picker);
    const int count = SmPicker_Count(picker);
    int selected = -1;
    for (int i = 0; current && i < count; i++)
    {
        selected = !strcmp(SmPicker_ItemValue(picker, i), current) ? i : selected;
    }
    Dropdown_Open(&(DropdownDesc){.anchor = s_pickers[picker].button,
                                  .host = s_host,
                                  .count = (count < DROPDOWN_MAX_ITEMS) ? count : DROPDOWN_MAX_ITEMS,
                                  .label = SmPicker_Label,
                                  .selected = selected,
                                  .on_pick = SmPicker_Pick,
                                  .user = (void *)(intptr_t)picker});
}
// Every picker button opens its own list: the picker is in the button's user data.
static void HandlePickerClick(UIElement *button)
{
    SmPicker_Open((SmPicker)(intptr_t)button->interaction_user_data);
}
// Find the picker buttons under `root`, wire their clicks and mark them as dropdowns; `host` is the panel the lists open inside.
void PickerFields_Register(UIElement *root, ViewHostSystem *host)
{
    s_host = host;
    TextureCatalogue_Refresh(); // So a stored texture path reads as its file's name before any list is opened
    for (int i = 0; i < SM_PICKER_COUNT; i++)
    {
        static const char *const ids[] = {"sm_substance_preset", "sm_matter_preset", "sm_fluid_type", "sm_piece_material",
                                          "sm_sprite_texture", "sm_matter_look_texture"};
        char slot_id[32];
        const char *id = (i < SM_PICKER_SLOT_TEXTURE) ? ids[i] : slot_id;
        snprintf(slot_id, sizeof slot_id, "sm_tex_slot%d_texture", i - SM_PICKER_SLOT_TEXTURE);
        s_pickers[i].button = PanelShared_Find(root, "StateManager", id);
        s_pickers[i].shown[0] = '\0'; // Its text is written on the next refresh
        if (s_pickers[i].button)
        {
            s_pickers[i].button->on_click = HandlePickerClick;
            s_pickers[i].button->interaction_user_data = (void *)(intptr_t)i;
            Dropdown_MarkButton(s_pickers[i].button);
        }
    }
}
// The piece-material picker's button (the COLLIDER card enables it only for a matter piece), or NULL.
UIElement *PickerFields_PieceMaterialButton(void)
{
    return s_pickers[SM_PICKER_PIECE_MATERIAL].button;
}
// Show each picker's current name on its button (written only when it changes).
void PickerFields_Refresh(void)
{
    for (int i = 0; i < SM_PICKER_COUNT; i++)
    {
        const char *value = SmPicker_Current((SmPicker)i);
        const char *name = !value ? UI_NO_VALUE_TEXT : value;
        if (value && SmPicker_IsTexture((SmPicker)i))
        {
            name = TextureCatalogue_LabelForPath(value);
        }
        else if (value && i == SM_PICKER_PIECE_MATERIAL)
        {
            name = SmPicker_ItemLabel(SM_PICKER_PIECE_MATERIAL, atoi(value) - 1); // "2: steel"
        }
        char text[sizeof s_pickers[i].shown];
        snprintf(text, sizeof text, "%s%s", SmPicker_Caption((SmPicker)i), name);
        if (s_pickers[i].button && strcmp(text, s_pickers[i].shown) != 0)
        {
            PanelShared_SetButtonText(s_pickers[i].button, text);
            snprintf(s_pickers[i].shown, sizeof s_pickers[i].shown, "%s", text);
        }
    }
}
