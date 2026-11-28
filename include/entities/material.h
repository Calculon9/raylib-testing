#ifndef MATERIAL_COMPONENT_H
#define MATERIAL_COMPONENT_H

#include <stdbool.h>
#include <stdint.h>

#include "common/common.h"            // ColourRgba
#include "system/texture_registry.h" // TextureId, TEXTURE_REGISTRY_PATH_MAX

// A MATERIAL gives an entity's surfaces textures: up to MATERIAL_MAX_SLOTS texture slots, each covering some of the
// entity's surfaces. The surfaces come from the footprint, so no face list is stored:
//   - TOP is the footprint polygon (a building's roof, or the only face of a flat body);
//   - WALL i is the wall along footprint edge i (vertex i to vertex i + 1), on entities with an EXTRUSION.
// When several slots cover the same surface the LAST one wins, so a later slot layers over an earlier one (brick on
// every wall, then a door on wall 0). A surface no slot covers keeps the entity's fill colour (its base look). A slot
// with no texture paints its surfaces in its own colour, or leaves the fill colour when it has none.
//
// The slots are stored inline (a fixed array and a count), so the component is a plain struct like every other one: it is
// copied byte for byte on spawn, copy and save, with no heap to duplicate or free. The registry owns the textures.

#define MATERIAL_MAX_SLOTS 4

// How a slot lays its texture onto a surface. Either way the texture is fixed to the entity, so it moves and turns
// with the body.
typedef enum MaterialMapping
{
    MATERIAL_MAPPING_STRETCH = 0, // One copy fills each surface (a flat face's bounds, or each wall)
    MATERIAL_MAPPING_TILE,        // Repeats every tile_size world units (round the perimeter on walls, from the ground up)
    MATERIAL_MAPPING_WRAP,        // Walls: one copy once round the whole perimeter (a label on a can); flat faces as STRETCH
    MATERIAL_MAPPING_COUNT
} MaterialMapping;

// Which surfaces a slot covers besides the specific walls in MaterialSlot.walls.
#define MATERIAL_COVERS_TOP 0x01u       // The footprint polygon (roof / flat face)
#define MATERIAL_COVERS_ALL_WALLS 0x02u // Every wall, including walls added later

// World units one tile covers when no tile size is given.
#define MATERIAL_DEFAULT_TILE_SIZE 1.0f

// One texture slot.
typedef struct MaterialSlot
{
    TextureId  texture_id; // INVALID_TEXTURE_ID: the slot paints its surfaces in `colour` (or the entity's fill colour)
    ColourRgba tint;       // Texture colouring; {255,255,255,255} = untinted
    ColourRgba colour;     // Flat colour of an untextured slot's surfaces; alpha 0 = none (the entity's fill colour)
    float      tile_size;  // TILE only: world units per tile (> 0)
    uint8_t    mapping;    // MaterialMapping (stored narrow to keep the slot small)
    uint8_t    covers;     // MATERIAL_COVERS_* flags
    uint64_t   walls;      // Bit i = wall i (one bit per possible edge: MAX_SHAPE_VERTICES is 64)
} MaterialSlot;

typedef struct MaterialComponent
{
    MaterialSlot slots[MATERIAL_MAX_SLOTS];
    uint8_t      slot_count; // 0 .. MATERIAL_MAX_SLOTS
} MaterialComponent;

// Parameters for one slot. The texture path is stored INLINE (not a borrowed pointer) for the same reason as
// SpriteComponentParams: prefab and scene params are copied by value and outlive the parsed JSON.
typedef struct MaterialSlotParams
{
    char            texture_path[TEXTURE_REGISTRY_PATH_MAX]; // "" = no texture
    ColourRgba      tint;
    ColourRgba      colour; // Alpha 0 = none (see MaterialSlot.colour)
    float           tile_size; // <= 0 means MATERIAL_DEFAULT_TILE_SIZE
    MaterialMapping mapping;
    uint8_t         covers;
    uint64_t        walls;
} MaterialSlotParams;

typedef struct MaterialComponentParams
{
    MaterialSlotParams slots[MATERIAL_MAX_SLOTS];
    int                slot_count;
} MaterialComponentParams;

// A blank slot: no texture, untinted, STRETCH, one-unit tiles, covering TOP and ALL WALLS. A new MATERIAL starts with
// one of these, so entering a texture textures the whole entity.
MaterialSlotParams MaterialSlot_DefaultParams(void);

// Build one slot. An empty path gives a slot with no texture; a non-empty path is loaded through
// TextureRegistry_LoadOrGet and *out_texture_failed reports a load that failed (the slot is still built, with no
// texture, so its settings are kept). Returns false on NULL args or an out-of-range mapping.
bool MaterialSlot_Initialise(MaterialSlot *slot, const MaterialSlotParams *params, bool *out_texture_failed);

// Build a component from params (each slot through MaterialSlot_Initialise). *out_failed_textures (may be NULL)
// receives how many slot textures failed to load. Returns false on NULL args or a slot count outside 0 .. MAX.
bool MaterialComponent_Initialise(MaterialComponent *component, const MaterialComponentParams *params,
                                  int *out_failed_textures);

// Whether the component's data is usable: a slot count in range and every used slot with a known mapping and a
// positive, finite tile size.
bool MaterialComponent_IsValid(const MaterialComponent *component);

// The surfaces a slot resolution can ask about.
typedef enum MaterialSurface
{
    MATERIAL_SURFACE_TOP = 0,
    MATERIAL_SURFACE_WALL
} MaterialSurface;

// The slot that draws a surface (wall_index is used for MATERIAL_SURFACE_WALL), or NULL when no slot covers it. The last
// covering slot wins. A returned slot may have no texture; the caller then draws the plain fill colour.
const MaterialSlot *Material_SlotForSurface(const MaterialComponent *component, MaterialSurface surface, int wall_index);

// Whether the component textures anything at all (some slot has a texture). Lets the renderer skip the material
// path for a blank MATERIAL.
bool Material_HasAnyTexture(const MaterialComponent *component);

// Whether a slot changes how its surfaces look: it has a texture, or a colour (alpha above zero).
bool MaterialSlot_HasLook(const MaterialSlot *slot);

// Mapping names for the scene file and prefabs ("stretch", "tile", "wrap"). ToName returns NULL for an out-of-range
// value; FromName returns false (leaving *out untouched) for an unknown name.
const char *MaterialMapping_ToName(MaterialMapping mapping);
bool MaterialMapping_FromName(const char *name, MaterialMapping *out);

// The specific-walls set as text, for the COMP field and logs: ascending numbers with runs as ranges ("0, 2-4").
// Writes "" for an empty set. Always NUL-terminates within out_bytes.
void Material_FormatWalls(uint64_t walls, char *out, size_t out_bytes);

// Parse wall text ("0, 2-4", spaces optional) into a set. Accepts numbers 0 .. 63 and ascending ranges separated by
// commas; an empty string is the empty set. Returns false (out untouched) for anything else.
bool Material_ParseWalls(const char *text, uint64_t *out_walls);

#endif
