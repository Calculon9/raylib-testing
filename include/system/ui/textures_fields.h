/* TEXTURES FIELDS MODULE: the selected object's texture slots (COMP TEXTURES card); bound as query and write callbacks by the State Manager panel. */
#ifndef TEXTURES_FIELDS_H
#define TEXTURES_FIELDS_H
#include <stdbool.h>
#include "ui/binding.h" // BindingValue
#include "ui/ui.h"      // UIElement
// Every slot control carries a key packing its slot index and what it edits: key = slot * 16 + item. The fields and
// chips edit the PRIMARY entity's textures only (slots differ per entity, so a bulk edit has no clear meaning); the
// fields lock in multi-select like every other value field.

// What a slot key's low nibble names.
enum
{
    TEXTURES_ITEM_TEXTURE = 0,   // Texture path field
    TEXTURES_ITEM_TILE_SIZE = 1, // Tile size field
    TEXTURES_ITEM_WALLS = 2,     // Walls field
    TEXTURES_ITEM_STRETCH = 3,   // Mapping chips: STRETCH, TILE, WRAP (in TexturesMapping order)
    TEXTURES_ITEM_TILE = 4,
    TEXTURES_ITEM_WRAP = 5,
    TEXTURES_ITEM_TOP = 6,       // Coverage chips
    TEXTURES_ITEM_ALL_WALLS = 7,
    TEXTURES_ITEM_COLOUR = 8,    // Flat colour field (empty = none)
    TEXTURES_ITEM_TINT = 9,      // Texture tint field
};
#define TEXTURES_KEY(slot, item) (((slot) * 16) + (item))
// DYNAMIC read for one slot field. BIND_NONE when the slot does not exist.
BindingValue TexturesFields_Query(int key);
// DYNAMIC write for one slot field. Rejects (false, the field reverts) a texture path that cannot be loaded, a tile size
// that is not positive and finite, or wall text that does not parse ("0, 2-3"). An empty texture path clears the
// texture, so the slot's surfaces go back to the fill colour.
bool TexturesFields_Write(int key, BindingValue value);
// DYNAMIC read for one slot chip: 1 (amber) when the slot uses that mapping or has that coverage flag, else 0.
BindingValue TexturesFields_QueryChip(int key);
// Click on a slot chip: a mapping chip selects that mapping; a coverage chip toggles its flag. The packed key arrives
// through interaction_user_data.
void TexturesFields_ChipClick(UIElement *button);
// Click on a slot's REMOVE: drop that slot from the primary entity's textures, moving the later slots up one place
// (so their order, and which one wins an overlap, is kept). The slot index arrives through interaction_user_data.
void TexturesFields_RemoveSlotClick(UIElement *button);
// Click on ADD SLOT: append a blank slot (no texture, covering TOP and ALL WALLS) to the primary entity's textures, up
// to TEXTURES_MAX_SLOTS. Being last, it wins every surface it covers until it is narrowed down.
void TexturesFields_AddSlotClick(UIElement *button);
#endif // TEXTURES_FIELDS_H
