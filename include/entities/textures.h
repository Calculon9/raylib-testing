#ifndef TEXTURES_COMPONENT_H
#define TEXTURES_COMPONENT_H

#include <stdbool.h>
#include <stdint.h>

#include "common/common.h"            // ColourRgba
#include "resources/texture_registry.h" // TextureId, TEXTURE_REGISTRY_PATH_MAX

// A TEXTURES component gives an entity's surfaces textures: up to TEXTURES_MAX_SLOTS texture slots, each covering some of
// the entity's surfaces. It is only a look: what a thing is MADE of (its hardness, grip and the like) is a Substance
// (entities/substance.h), and a "material" is a substance with a look (a matter palette entry, a volume tile). The surfaces
// come from the footprint, so no face list is stored:
//   - TOP is the footprint polygon (a building's roof, or the only face of a flat body);
//   - WALL i is the wall along footprint edge i (vertex i to vertex i + 1), on entities with an EXTRUSION.
// When several slots cover the same surface the LAST one wins, so a later slot layers over an earlier one (brick on
// every wall, then a door on wall 0). A surface no slot covers keeps the entity's fill colour (its base look). A slot
// with no texture paints its surfaces in its own colour, or leaves the fill colour when it has none.
//
// The slots are stored inline (a fixed array and a count), so the component is a plain struct like every other one: it is
// copied byte for byte on spawn, copy and save, with no heap to duplicate or free. The registry owns the textures.

#define TEXTURES_MAX_SLOTS 4

// How a slot lays its texture onto a surface. Either way the texture is fixed to the entity, so it moves and turns
// with the body.
typedef enum TexturesMapping
{
    TEXTURES_MAPPING_STRETCH = 0, // One copy fills each surface (a flat face's bounds, or each wall)
    TEXTURES_MAPPING_TILE,        // Repeats every tile_size world units (round the perimeter on walls, from the ground up)
    TEXTURES_MAPPING_WRAP,        // Walls: one copy once round the whole perimeter (a label on a can); flat faces as STRETCH
    TEXTURES_MAPPING_COUNT
} TexturesMapping;

// Which surfaces a slot covers besides the specific walls in TexturesSlot.walls.
#define TEXTURES_COVERS_TOP 0x01u       // The footprint polygon (roof / flat face)
#define TEXTURES_COVERS_ALL_WALLS 0x02u // Every wall, including walls added later

// World units one tile covers when no tile size is given.
#define TEXTURES_DEFAULT_TILE_SIZE 1.0f

// One texture slot.
typedef struct TexturesSlot
{
    TextureId  texture_id; // INVALID_TEXTURE_ID: the slot paints its surfaces in `colour` (or the entity's fill colour)
    ColourRgba tint;       // Texture colouring; {255,255,255,255} = untinted
    ColourRgba colour;     // Flat colour of an untextured slot's surfaces; alpha 0 = none (the entity's fill colour)
    float      tile_size;  // TILE only: world units per tile (> 0)
    uint8_t    mapping;    // TexturesMapping (stored narrow to keep the slot small)
    uint8_t    covers;     // TEXTURES_COVERS_* flags
    uint64_t   walls;      // Bit i = wall i (one bit per possible edge: MAX_SHAPE_VERTICES is 64)
} TexturesSlot;

typedef struct TexturesComponent
{
    TexturesSlot slots[TEXTURES_MAX_SLOTS];
    uint8_t      slot_count; // 0 .. TEXTURES_MAX_SLOTS
} TexturesComponent;

// Parameters for one slot. The texture path is stored INLINE (not a borrowed pointer) for the same reason as
// SpriteComponentParams: prefab and scene params are copied by value and outlive the parsed JSON.
typedef struct TexturesSlotParams
{
    char            texture_path[TEXTURE_REGISTRY_PATH_MAX]; // "" = no texture
    ColourRgba      tint;
    ColourRgba      colour; // Alpha 0 = none (see TexturesSlot.colour)
    float           tile_size; // <= 0 means TEXTURES_DEFAULT_TILE_SIZE
    TexturesMapping mapping;
    uint8_t         covers;
    uint64_t        walls;
} TexturesSlotParams;

typedef struct TexturesComponentParams
{
    TexturesSlotParams slots[TEXTURES_MAX_SLOTS];
    int                slot_count;
} TexturesComponentParams;

// A blank slot: no texture, untinted, STRETCH, one-unit tiles, covering TOP and ALL WALLS. A new TEXTURES starts with
// one of these, so entering a texture textures the whole entity.
TexturesSlotParams TexturesSlot_DefaultParams(void);

// Build one slot. An empty path gives a slot with no texture; a non-empty path is loaded through
// TextureRegistry_LoadOrGet and *out_texture_failed reports a load that failed (the slot is still built, with no
// texture, so its settings are kept). Returns false on NULL args or an out-of-range mapping.
bool TexturesSlot_Initialise(TexturesSlot *slot, const TexturesSlotParams *params, bool *out_texture_failed);

// Build a component from params (each slot through TexturesSlot_Initialise). *out_failed_textures (may be NULL)
// receives how many slot textures failed to load. Returns false on NULL args or a slot count outside 0 .. MAX.
bool TexturesComponent_Initialise(TexturesComponent *component, const TexturesComponentParams *params,
                                  int *out_failed_textures);

// Whether the component's data is usable: a slot count in range and every used slot with a known mapping and a
// positive, finite tile size.
bool TexturesComponent_IsValid(const TexturesComponent *component);

// The surfaces a slot resolution can ask about.
typedef enum TexturesSurface
{
    TEXTURES_SURFACE_TOP = 0,
    TEXTURES_SURFACE_WALL
} TexturesSurface;

// The slot that draws a surface (wall_index is used for TEXTURES_SURFACE_WALL), or NULL when no slot covers it. The last
// covering slot wins. A returned slot may have no texture; the caller then draws the plain fill colour.
const TexturesSlot *Textures_SlotForSurface(const TexturesComponent *component, TexturesSurface surface, int wall_index);

// Whether a slot changes how its surfaces look: it has a texture, or a colour (alpha above zero).
bool TexturesSlot_HasLook(const TexturesSlot *slot);

// Mapping names for the scene file and prefabs ("stretch", "tile", "wrap"). ToName returns NULL for an out-of-range
// value; FromName returns false (leaving *out untouched) for an unknown name.
const char *TexturesMapping_ToName(TexturesMapping mapping);
bool TexturesMapping_FromName(const char *name, TexturesMapping *out);

// The specific-walls set as text, for the COMP field and logs: ascending numbers with runs as ranges ("0, 2-4").
// Writes "" for an empty set. Always NUL-terminates within out_bytes.
void Textures_FormatWalls(uint64_t walls, char *out, size_t out_bytes);

// Parse wall text ("0, 2-4", spaces optional) into a set. Accepts numbers 0 .. 63 and ascending ranges separated by
// commas; an empty string is the empty set. Returns false (out untouched) for anything else.
bool Textures_ParseWalls(const char *text, uint64_t *out_walls);

#endif
