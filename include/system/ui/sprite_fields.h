/* SPRITE FIELDS MODULE: the selected object's sprite (COMP SPRITE card); bound as query and write callbacks by the State Manager panel. */
#ifndef SPRITE_FIELDS_H
#define SPRITE_FIELDS_H
#include <stdbool.h>
#include "entities/sprite.h" // SpriteComponent
#include "ui/binding.h" // BindingValue
// The selected object's attached sprite, or NULL when there is no selection or no sprite.
// Re-resolved every call: Sprite attach/remove invalidates the pointer.
SpriteComponent *SpriteFields_Selected(void);
// DYNAMIC read for one field of the selected object's sprite. BIND_NONE when there is no sprite.
BindingValue SpriteFields_Query(int key);
// DYNAMIC write: validate and store a committed sprite field. Rejects (false, the caller reverts) when there is no
// sprite or the value would make the sprite invalid: a non-finite vector, a size with a non-positive side, or a texture
// path that cannot be loaded. An empty path removes the texture, so the entity goes
// back to drawing its polygon.
bool SpriteFields_Write(int key, BindingValue value);
// Sprite field keys for the shared sprite query/write pair below.
enum
{
    SPRITE_FIELD_SIZE = 0,      // size (world units, both > 0)
    SPRITE_FIELD_OFFSET = 1,    // offset from the anchor (world units)
    SPRITE_FIELD_TEXTURE = 2,   // texture path ("" = none)
};
#endif // SPRITE_FIELDS_H
