#include "entities/sprite.h"

#include <math.h>   // isfinite
#include <string.h> // strcmp

#include "system/texture_registry.h" // TextureRegistry_LoadOrGet / INVALID_TEXTURE_ID

// Build a sprite from params. An empty path means "no texture yet": the sprite is kept and the entity
// keeps drawing its polygon. A non-empty path that fails to load is a hard fail, so a typo is reported
// instead of silently showing nothing.
bool SpriteComponent_Initialise(SpriteComponent *component, const SpriteComponentParams *params)
{
    if (!component || !params || (int)params->mode < 0 || (int)params->mode >= SPRITE_MODE_COUNT ||
        (int)params->mapping < 0 || (int)params->mapping >= SPRITE_MAPPING_COUNT || !isfinite(params->tile_size))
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
        .upright = params->upright,
        .mode = (uint8_t)params->mode,
        .mapping = (uint8_t)params->mapping,
        .tile_size = params->tile_size > 0.0f ? params->tile_size : SPRITE_DEFAULT_TILE_SIZE};
    return true;
}

// Return whether the component's data is usable: positive size, known mode and mapping, positive tile size.
bool SpriteComponent_IsValid(const SpriteComponent *component)
{
    return component && component->size.x > 0.0f && component->size.y > 0.0f &&
           component->mode < SPRITE_MODE_COUNT && component->mapping < SPRITE_MAPPING_COUNT &&
           isfinite(component->tile_size) && component->tile_size > 0.0f;
}

// Whether the sprite has a loaded texture to draw.
bool SpriteComponent_HasTexture(const SpriteComponent *component)
{
    return component && component->texture_id != INVALID_TEXTURE_ID;
}

// Whether the sprite draws its own textured rectangle in place of the polygon.
bool SpriteComponent_DrawsRect(const SpriteComponent *component)
{
    return SpriteComponent_HasTexture(component) && component->mode == SPRITE_MODE_RECT;
}

// Name tables, indexed by the enum value.
static const char *const s_mode_names[SPRITE_MODE_COUNT] = {"rect", "fill"};
static const char *const s_mapping_names[SPRITE_MAPPING_COUNT] = {"stretch", "tile", "wrap"};

const char *SpriteMode_ToName(SpriteMode mode)
{
    return ((int)mode >= 0 && (int)mode < SPRITE_MODE_COUNT) ? s_mode_names[mode] : NULL;
}

bool SpriteMode_FromName(const char *name, SpriteMode *out)
{
    for (int i = 0; name && i < SPRITE_MODE_COUNT; i++)
    {
        if (strcmp(name, s_mode_names[i]) == 0)
        {
            *out = (SpriteMode)i;
            return true;
        }
    }
    return false;
}

const char *SpriteMapping_ToName(SpriteMapping mapping)
{
    return ((int)mapping >= 0 && (int)mapping < SPRITE_MAPPING_COUNT) ? s_mapping_names[mapping] : NULL;
}

bool SpriteMapping_FromName(const char *name, SpriteMapping *out)
{
    for (int i = 0; name && i < SPRITE_MAPPING_COUNT; i++)
    {
        if (strcmp(name, s_mapping_names[i]) == 0)
        {
            *out = (SpriteMapping)i;
            return true;
        }
    }
    return false;
}
