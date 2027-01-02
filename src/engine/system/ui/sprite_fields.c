// SPRITE fields: the selected object's sprite (COMP SPRITE card).
#include "system/ui/sprite_fields.h"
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
// The selected object's attached sprite, or NULL when there is no selection or no sprite.
// Re-resolved every call: Sprite attach/remove invalidates the pointer.
SpriteComponent *SpriteFields_Selected(void)
{
    EntityId id = EntityFields_SelectedId(); // A 2D body or a 3D body
    return (id != INVALID_ENTITY_ID) ? EntityRegistry_GetSprite(id) : NULL;
}


// DYNAMIC read for one field of the selected object's sprite. BIND_NONE when there is no sprite.
BindingValue SpriteFields_Query(int key)
{
    const SpriteComponent *sprite = SpriteFields_Selected();
    if (!sprite)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    switch (key)
    {
    case SPRITE_FIELD_SIZE:
        return (BindingValue){ .type = BIND_VECTOR2D, .as.v = sprite->size };
    case SPRITE_FIELD_OFFSET:
        return (BindingValue){ .type = BIND_VECTOR2D, .as.v = sprite->offset };
    case SPRITE_FIELD_TEXTURE:
    {
        // The registry owns the path string; a sprite with no texture shows an empty field.
        const char *path = TextureRegistry_GetPath(sprite->texture_id);
        return (BindingValue){ .type = BIND_STRING, .as.s = path ? path : "" };
    }
    default:
        return (BindingValue){ .type = BIND_NONE };
    }
}

// DYNAMIC write: validate and store a committed sprite field. Rejects (false, the caller reverts) when there is no
// sprite or the value would make the sprite invalid: a non-finite vector, a size with a non-positive side, or a texture
// path that cannot be loaded. An empty path removes the texture, so the entity goes
// back to drawing its polygon.
bool SpriteFields_Write(int key, BindingValue value)
{
    SpriteComponent *sprite = SpriteFields_Selected();
    if (!sprite)
    {
        return false;
    }
    switch (key)
    {
    case SPRITE_FIELD_SIZE:
    case SPRITE_FIELD_OFFSET:
        if (value.type != BIND_VECTOR2D || !isfinite(value.as.v.x) || !isfinite(value.as.v.y))
        {
            return false;
        }
        if (key == SPRITE_FIELD_OFFSET)
        {
            sprite->offset = value.as.v;
            return true;
        }
        if (value.as.v.x <= 0.0f || value.as.v.y <= 0.0f)
        {
            return false;
        }
        sprite->size = value.as.v;
        return true;
    case SPRITE_FIELD_TEXTURE:
    {
        if (value.type != BIND_STRING || !value.as.s)
        {
            return false;
        }
        if (value.as.s[0] == '\0')
        {
            sprite->texture_id = INVALID_TEXTURE_ID;
            return true;
        }
        // Load-once through the registry (which logs a failure); a path that does not load is rejected.
        TextureId texture_id = TextureRegistry_LoadOrGet(value.as.s);
        if (texture_id == INVALID_TEXTURE_ID)
        {
            return false;
        }
        sprite->texture_id = texture_id;
        return true;
    }
    default:
        return false;
    }
}
