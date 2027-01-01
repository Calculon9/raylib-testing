#ifndef SPRITE_COMPONENT_H
#define SPRITE_COMPONENT_H

#include <stdbool.h>

#include "common/common.h"            // ColourRgba
#include "math/cvectors2d.h"            // Vector2d
#include "resources/texture_registry.h" // TextureId

// Sprite component: a standalone image drawn in its own rectangle INSTEAD OF the entity's polygon (a character, a
// prop, or a standing billboard under a tilted camera). Texturing the polygon itself is the TEXTURES component's job.
//
// Stores ONLY a texture handle plus placement/tint data, so it is a flat POD with no heap or Texture2D inside: it is
// trivially memcpy-safe and entity copy/spawn can never duplicate or double-free a GPU resource (the registry is the
// sole texture owner). The texture is optional: with texture_id == INVALID_TEXTURE_ID the entity keeps drawing its
// polygon, so a sprite can be attached first and given a texture later.
typedef struct SpriteComponent
{
    TextureId  texture_id; // Handle into the texture registry (INVALID_TEXTURE_ID => the polygon draws as normal).
    Vector2d   size;       // Sprite size in WORLD units (independent of the collider bounds).
    Vector2d   offset;     // World-unit offset of the sprite centre from the entity anchor_position.
    ColourRgba tint;       // Colour modulation; {255,255,255,255} = untinted.
    // Perspective ground camera only: when true and the camera is tilted, the sprite STANDS on the ground as a
    // screen-facing billboard (feet at anchor + offset, `size.x` wide, `size.y` tall in world units) and is
    // depth-sorted with other standing sprites. When false (the default), or when the camera is flat top-down, it is
    // drawn flat, centred on anchor + offset, as it always was.
    bool       upright;
} SpriteComponent;

// Parameters for creating a sprite. The texture path is stored INLINE (not a borrowed pointer) so the struct is fully
// memcpy-safe and self-contained: the prefab catalogue copies EntityCreateParams by value and outlives the parsed cJSON
// document, so a pointer into that document would dangle.
typedef struct SpriteComponentParams
{
    char       texture_path[TEXTURE_REGISTRY_PATH_MAX]; // Inline path for TextureRegistry_LoadOrGet; "" = no texture.
    Vector2d   size;
    Vector2d   offset;
    ColourRgba tint;
    bool       upright; // See SpriteComponent.upright (prefab key "upright", default false).
} SpriteComponentParams;

// Build a sprite from params. An empty texture path gives a sprite with no texture (the polygon keeps drawing). A
// non-empty path is loaded through TextureRegistry_LoadOrGet; the call returns false when that load fails or on NULL
// args.
bool SpriteComponent_Initialise(SpriteComponent *component, const SpriteComponentParams *params);

// Return whether the component holds a positive world-unit size. The texture is optional.
bool SpriteComponent_IsValid(const SpriteComponent *component);

// Whether the sprite has a loaded texture, i.e. it draws its image in place of the polygon. Drawing, culling, picking
// and the upright collision height all key off this.
bool SpriteComponent_HasTexture(const SpriteComponent *component);

#endif
