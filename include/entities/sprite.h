#ifndef SPRITE_COMPONENT_H
#define SPRITE_COMPONENT_H

#include <stdbool.h>
#include <stdint.h>

#include "common/common.h"            // ColourRgba
#include "math/cvectors.h"            // Vector2d
#include "system/texture_registry.h" // TextureId

// How a sprite shows its texture.
typedef enum SpriteMode
{
    SPRITE_MODE_RECT = 0, // Its own rectangle (size, offset, optional upright), drawn INSTEAD of the polygon
    SPRITE_MODE_FILL,     // The texture is mapped onto the entity's own polygon; the outline is kept
    SPRITE_MODE_COUNT
} SpriteMode;

// How a FILL sprite lays its texture onto the polygon. Either way the texture is fixed to the entity, so it moves and
// turns with the body.
typedef enum SpriteMapping
{
    SPRITE_MAPPING_STRETCH = 0, // One copy fills the polygon's bounds
    SPRITE_MAPPING_TILE,        // The texture repeats every `tile_size` world units
    SPRITE_MAPPING_WRAP,        // Buildings: one copy round the whole perimeter (a label on a can); flat faces as STRETCH
    SPRITE_MAPPING_COUNT
} SpriteMapping;

// World units one tile covers when no tile size is given.
#define SPRITE_DEFAULT_TILE_SIZE 1.0f

// Sprite component. Stores ONLY a texture handle plus placement/tint data, so it is a flat POD with
// no heap or Texture2D inside: it is trivially memcpy-safe and entity copy/spawn can never duplicate
// or double-free a GPU resource (the registry is the sole texture owner).
//
// The texture is optional: with texture_id == INVALID_TEXTURE_ID the entity keeps drawing its plain
// polygon, so a sprite can be attached first and given a texture later.
typedef struct SpriteComponent
{
    TextureId  texture_id; // Handle into the texture registry (INVALID_TEXTURE_ID => the polygon draws as normal).
    Vector2d   size;       // RECT: sprite size in WORLD units (independent of the collider bounds).
    Vector2d   offset;     // RECT: world-unit offset of the sprite centre from the entity anchor_position.
    ColourRgba tint;       // Colour modulation; {255,255,255,255} = untinted.
    // RECT, perspective ground camera only: when true and the camera is tilted, the sprite STANDS on
    // the ground as a screen-facing billboard (feet at anchor + offset, `size.x` wide, `size.y` tall in
    // world units) and is depth-sorted with other standing sprites. When false (the default), or when
    // the camera is flat top-down, it is drawn flat, centred on anchor + offset, as it always was.
    bool       upright;
    uint8_t    mode;       // SpriteMode (stored narrow so the component stays 32 bytes)
    uint8_t    mapping;    // SpriteMapping (FILL only)
    float      tile_size;  // FILL + TILE: world units one copy of the texture covers (> 0)
} SpriteComponent;

// Parameters for creating a sprite. The texture path is stored INLINE (not a borrowed pointer) so
// the struct is fully memcpy-safe and self-contained: the prefab catalogue copies EntityCreateParams
// by value and outlives the parsed cJSON document, so a pointer into that document would dangle.
// This mirrors the catalogue's own fixed-buffer convention (e.g. CatalogueEntry.prefab_id).
typedef struct SpriteComponentParams
{
    char          texture_path[TEXTURE_REGISTRY_PATH_MAX]; // Inline path for TextureRegistry_LoadOrGet; "" = no texture.
    Vector2d      size;
    Vector2d      offset;
    ColourRgba    tint;
    bool          upright;   // See SpriteComponent.upright (prefab key "upright", default false).
    SpriteMode    mode;      // Prefab / scene key "mode": "rect" (default) or "fill"
    SpriteMapping mapping;   // Prefab / scene key "mapping": "stretch" (default), "tile" or "wrap"
    float         tile_size; // Prefab / scene key "tile_size"; <= 0 means SPRITE_DEFAULT_TILE_SIZE
} SpriteComponentParams;

// Build a sprite from params. An empty texture path gives a sprite with no texture (the polygon keeps
// drawing). A non-empty path is loaded through TextureRegistry_LoadOrGet; the call returns false when
// that load fails, on NULL args, or on an out-of-range mode or mapping or a non-finite tile size.
bool SpriteComponent_Initialise(SpriteComponent *component, const SpriteComponentParams *params);

// Return whether the component holds a positive world-unit size, a known mode and mapping and a
// positive tile size. The texture is optional.
bool SpriteComponent_IsValid(const SpriteComponent *component);

// Whether the sprite has a loaded texture to draw (otherwise the entity draws its polygon).
bool SpriteComponent_HasTexture(const SpriteComponent *component);

// Whether the sprite draws its own textured rectangle in place of the polygon: a RECT sprite with a texture. Drawing,
// culling, picking and the upright height all key off this; a FILL sprite keeps the polygon as the shape.
bool SpriteComponent_DrawsRect(const SpriteComponent *component);

// Name tables for the scene file and prefabs ("rect" / "fill", "stretch" / "tile" / "wrap"). ToName returns
// NULL for an out-of-range value; FromName returns false (leaving *out untouched) for an unknown name.
const char *SpriteMode_ToName(SpriteMode mode);
bool SpriteMode_FromName(const char *name, SpriteMode *out);
const char *SpriteMapping_ToName(SpriteMapping mapping);
bool SpriteMapping_FromName(const char *name, SpriteMapping *out);

#endif
