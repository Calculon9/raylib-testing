// TEXTURES fields: the selected object's texture slots (COMP TEXTURES card).
#include "system/ui/textures_fields.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "common/common.h"
#include "entities/entity_id.h"
#include "entities/entity_registry.h"
#include "entities/entity_components.h"
#include "system/ui/entity_fields.h"
#include "system/ui/panel_shared.h"
#include "ui/binding.h"
#include "world/universe.h"
// The primary entity's textures, or NULL when there is no selection or it has none.
static TexturesComponent *TexturesFields_Selected(void)
{
    EntityId id = EntityFields_SelectedId(); // A 2D body or a 3D body
    return (id != INVALID_ENTITY_ID) ? EntityRegistry_GetTextures(id) : NULL;
}

// The slot a key addresses on the primary entity's textures, or NULL when that slot does not exist.
static TexturesSlot *TexturesFields_SlotForKey(int key)
{
    TexturesComponent *textures = TexturesFields_Selected();
    int slot = key / 16;
    return (textures && slot >= 0 && slot < textures->slot_count) ? &textures->slots[slot] : NULL;
}

// Display text of each slot's Walls field. The binding core copies a string value straight away, so one static buffer
// per slot is enough for the non-owning string the query returns.
static char s_sm_textures_walls_text[TEXTURES_MAX_SLOTS][64];
// Display text of each slot's Colour and Tint fields (same reasoning as the Walls text).
static char s_sm_textures_colour_text[TEXTURES_MAX_SLOTS][2][16];

// DYNAMIC read for one slot field. BIND_NONE when the slot does not exist.
BindingValue TexturesFields_Query(int key)
{
    const TexturesSlot *slot = TexturesFields_SlotForKey(key);
    if (!slot)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    switch (key % 16)
    {
    case TEXTURES_ITEM_TEXTURE:
    {
        // The registry owns the path string; a slot with no texture shows an empty field.
        const char *path = TextureRegistry_GetPath(slot->texture_id);
        return (BindingValue){ .type = BIND_STRING, .as.s = path ? path : "" };
    }
    case TEXTURES_ITEM_TILE_SIZE:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = slot->tile_size };
    case TEXTURES_ITEM_WALLS:
    {
        char *text = s_sm_textures_walls_text[key / 16];
        Textures_FormatWalls(slot->walls, text, sizeof s_sm_textures_walls_text[0]);
        return (BindingValue){ .type = BIND_STRING, .as.s = text };
    }
    case TEXTURES_ITEM_COLOUR:
    case TEXTURES_ITEM_TINT:
    {
        // A slot colour with no alpha is "none" (the LOOK fill shows), shown as an empty field.
        bool is_colour = (key % 16) == TEXTURES_ITEM_COLOUR;
        char *text = s_sm_textures_colour_text[key / 16][is_colour ? 0 : 1];
        ColourRgba value = is_colour ? slot->colour : slot->tint;
        if (is_colour && value.a == 0)
        {
            text[0] = '\0';
        }
        else
        {
            Colour_FormatText(value, text, sizeof s_sm_textures_colour_text[0][0]);
        }
        return (BindingValue){ .type = BIND_STRING, .as.s = text };
    }
    default:
        return (BindingValue){ .type = BIND_NONE };
    }
}

// DYNAMIC write for one slot field. Rejects (false, the field reverts) a texture path that cannot be loaded, a tile size
// that is not positive and finite, or wall text that does not parse ("0, 2-3"). An empty texture path clears the
// texture, so the slot's surfaces go back to the fill colour.
bool TexturesFields_Write(int key, BindingValue value)
{
    TexturesSlot *slot = TexturesFields_SlotForKey(key);
    if (!slot)
    {
        return false;
    }
    switch (key % 16)
    {
    case TEXTURES_ITEM_TEXTURE:
    {
        if (value.type != BIND_STRING || !value.as.s)
        {
            return false;
        }
        if (value.as.s[0] == '\0')
        {
            slot->texture_id = INVALID_TEXTURE_ID;
            return true;
        }
        TextureId texture_id = TextureRegistry_LoadOrGet(value.as.s); // Logs a failure itself
        if (texture_id == INVALID_TEXTURE_ID)
        {
            return false;
        }
        slot->texture_id = texture_id;
        return true;
    }
    case TEXTURES_ITEM_TILE_SIZE:
        if (value.type != BIND_FLOAT || !isfinite(value.as.f) || value.as.f <= 0.0f)
        {
            return false;
        }
        slot->tile_size = value.as.f;
        return true;
    case TEXTURES_ITEM_WALLS:
    {
        uint64_t walls = 0;
        if (value.type != BIND_STRING || !Textures_ParseWalls(value.as.s, &walls))
        {
            return false;
        }
        slot->walls = walls;
        return true;
    }
    case TEXTURES_ITEM_COLOUR:
    case TEXTURES_ITEM_TINT:
    {
        if (value.type != BIND_STRING || !value.as.s)
        {
            return false;
        }
        bool is_colour = (key % 16) == TEXTURES_ITEM_COLOUR;
        // An empty Colour (or "none") clears it, so the surfaces show the LOOK fill again; Tint always needs a colour.
        const char *text = value.as.s;
        while (*text == ' ')
        {
            text++;
        }
        if (is_colour && (text[0] == '\0' || strcmp(text, "none") == 0))
        {
            slot->colour = (ColourRgba){0, 0, 0, 0};
            return true;
        }
        ColourRgba parsed;
        if (!Colour_ParseText(text, &parsed))
        {
            return false;
        }
        if (is_colour)
        {
            slot->colour = parsed;
        }
        else
        {
            slot->tint = parsed;
        }
        return true;
    }
    default:
        return false;
    }
}

// DYNAMIC read for one slot chip: 1 (amber) when the slot uses that mapping or has that coverage flag, else 0.
BindingValue TexturesFields_QueryChip(int key)
{
    const TexturesSlot *slot = TexturesFields_SlotForKey(key);
    int item = key % 16;
    bool on = false;
    if (slot && item >= TEXTURES_ITEM_STRETCH && item <= TEXTURES_ITEM_WRAP)
    {
        on = slot->mapping == (uint8_t)(item - TEXTURES_ITEM_STRETCH);
    }
    else if (slot && item == TEXTURES_ITEM_TOP)
    {
        on = (slot->covers & TEXTURES_COVERS_TOP) != 0;
    }
    else if (slot && item == TEXTURES_ITEM_ALL_WALLS)
    {
        on = (slot->covers & TEXTURES_COVERS_ALL_WALLS) != 0;
    }
    return (BindingValue){ .type = BIND_INT, .as.i = on ? 1 : 0 };
}

// Click on a slot chip: a mapping chip selects that mapping; a coverage chip toggles its flag. The packed key arrives
// through interaction_user_data.
void TexturesFields_ChipClick(UIElement *button)
{
    if (!button)
    {
        return;
    }
    int key = (int)(intptr_t)button->interaction_user_data;
    TexturesSlot *slot = TexturesFields_SlotForKey(key);
    int item = key % 16;
    if (!slot)
    {
        return;
    }
    if (item >= TEXTURES_ITEM_STRETCH && item <= TEXTURES_ITEM_WRAP)
    {
        slot->mapping = (uint8_t)(item - TEXTURES_ITEM_STRETCH);
    }
    else if (item == TEXTURES_ITEM_TOP)
    {
        slot->covers ^= TEXTURES_COVERS_TOP;
    }
    else if (item == TEXTURES_ITEM_ALL_WALLS)
    {
        slot->covers ^= TEXTURES_COVERS_ALL_WALLS;
    }
}

// Click on a slot's REMOVE: drop that slot from the primary entity's textures, moving the later slots up one place
// (so their order, and which one wins an overlap, is kept). The slot index arrives through interaction_user_data.
void TexturesFields_RemoveSlotClick(UIElement *button)
{
    TexturesComponent *textures = TexturesFields_Selected();
    if (!button || !textures)
    {
        return;
    }
    int slot = (int)(intptr_t)button->interaction_user_data;
    if (slot < 0 || slot >= textures->slot_count)
    {
        return;
    }
    for (int i = slot; i + 1 < textures->slot_count; i++)
    {
        textures->slots[i] = textures->slots[i + 1];
    }
    textures->slot_count--;
    textures->slots[textures->slot_count] = (TexturesSlot){0};
}

// Click on ADD SLOT: append a blank slot (no texture, covering TOP and ALL WALLS) to the primary entity's textures, up
// to TEXTURES_MAX_SLOTS. Being last, it wins every surface it covers until it is narrowed down.
void TexturesFields_AddSlotClick(UIElement *button)
{
    (void)button;
    TexturesComponent *textures = TexturesFields_Selected();
    if (!textures || textures->slot_count >= TEXTURES_MAX_SLOTS)
    {
        return;
    }
    TexturesSlotParams params = TexturesSlot_DefaultParams();
    if (TexturesSlot_Initialise(&textures->slots[textures->slot_count], &params, NULL))
    {
        textures->slot_count++;
    }
}

