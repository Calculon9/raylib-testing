#include "entities/sprite.h"

#include <math.h> // isfinite

#include "resources/texture_registry.h" // TextureRegistry_LoadOrGet / INVALID_TEXTURE_ID

// Build a sprite from params. An empty path means "no texture yet": the sprite is kept and the entity keeps drawing
// its polygon. A non-empty path that fails to load is a hard fail, so a typo is reported instead of silently showing
// nothing.
bool SpriteComponent_Initialise(SpriteComponent *component, const SpriteComponentParams *params)
{
    if (!component || !params)
    {
        return false;
    }

    TextureId texture_id = INVALID_TEXTURE_ID;
    if (params->texture_path[0] != '\0')
    {
        // The registry logs its own failure and returns the sentinel.
        texture_id = TextureRegistry_LoadOrGet(params->texture_path);
        if (texture_id == INVALID_TEXTURE_ID)
        {
            return false;
        }
    }

    *component = (SpriteComponent){
        .texture_id = texture_id,
        .size = params->size,
        .offset = params->offset,
        .tint = params->tint,
        .upright = params->upright};
    return true;
}

// Return whether the component's size is usable (positive and finite on both axes).
bool SpriteComponent_IsValid(const SpriteComponent *component)
{
    return component && isfinite(component->size.x) && isfinite(component->size.y) && component->size.x > 0.0f &&
           component->size.y > 0.0f;
}

// Whether the sprite has a loaded texture to draw in place of the polygon.
bool SpriteComponent_HasTexture(const SpriteComponent *component)
{
    return component && component->texture_id != INVALID_TEXTURE_ID;
}
