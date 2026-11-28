#include "entities/material.h"

#include <ctype.h>  // isspace, isdigit
#include <math.h>   // isfinite
#include <stdio.h>  // snprintf
#include <string.h> // strcmp

// Highest wall number a set can hold (one bit per possible footprint edge).
#define MATERIAL_MAX_WALL 63

MaterialSlotParams MaterialSlot_DefaultParams(void)
{
    return (MaterialSlotParams){
        .texture_path = "",
        .tint = {255, 255, 255, 255},
        .colour = {0, 0, 0, 0}, // None: the entity's fill colour
        .tile_size = MATERIAL_DEFAULT_TILE_SIZE,
        .mapping = MATERIAL_MAPPING_STRETCH,
        .covers = MATERIAL_COVERS_TOP | MATERIAL_COVERS_ALL_WALLS,
        .walls = 0};
}

bool MaterialSlot_Initialise(MaterialSlot *slot, const MaterialSlotParams *params, bool *out_texture_failed)
{
    if (out_texture_failed)
    {
        *out_texture_failed = false;
    }
    if (!slot || !params || (int)params->mapping < 0 || (int)params->mapping >= MATERIAL_MAPPING_COUNT)
    {
        return false;
    }

    // An empty path is a slot with no texture yet. A path that fails to load keeps the slot's settings without a
    // texture (the registry has logged why), so a saved scene does not lose the slot over one missing file.
    TextureId texture_id = INVALID_TEXTURE_ID;
    if (params->texture_path[0] != '\0')
    {
        texture_id = TextureRegistry_LoadOrGet(params->texture_path);
        if (texture_id == INVALID_TEXTURE_ID && out_texture_failed)
        {
            *out_texture_failed = true;
        }
    }

    bool tile_ok = isfinite(params->tile_size) && params->tile_size > 0.0f;
    *slot = (MaterialSlot){
        .texture_id = texture_id,
        .tint = params->tint,
        .colour = params->colour,
        .tile_size = tile_ok ? params->tile_size : MATERIAL_DEFAULT_TILE_SIZE,
        .mapping = (uint8_t)params->mapping,
        .covers = (uint8_t)(params->covers & (MATERIAL_COVERS_TOP | MATERIAL_COVERS_ALL_WALLS)),
        .walls = params->walls};
    return true;
}

bool MaterialComponent_Initialise(MaterialComponent *component, const MaterialComponentParams *params,
                                  int *out_failed_textures)
{
    if (out_failed_textures)
    {
        *out_failed_textures = 0;
    }
    if (!component || !params || params->slot_count < 0 || params->slot_count > MATERIAL_MAX_SLOTS)
    {
        return false;
    }

    MaterialComponent result = {0};
    for (int i = 0; i < params->slot_count; i++)
    {
        bool failed = false;
        if (!MaterialSlot_Initialise(&result.slots[i], &params->slots[i], &failed))
        {
            return false;
        }
        if (failed && out_failed_textures)
        {
            (*out_failed_textures)++;
        }
    }
    result.slot_count = (uint8_t)params->slot_count;
    *component = result;
    return true;
}

bool MaterialComponent_IsValid(const MaterialComponent *component)
{
    if (!component || component->slot_count > MATERIAL_MAX_SLOTS)
    {
        return false;
    }
    for (int i = 0; i < component->slot_count; i++)
    {
        const MaterialSlot *slot = &component->slots[i];
        if (slot->mapping >= MATERIAL_MAPPING_COUNT || !isfinite(slot->tile_size) || slot->tile_size <= 0.0f)
        {
            return false;
        }
    }
    return true;
}

// Last covering slot wins: walk from the end so the first match is the answer.
const MaterialSlot *Material_SlotForSurface(const MaterialComponent *component, MaterialSurface surface, int wall_index)
{
    if (!component)
    {
        return NULL;
    }
    for (int i = (int)component->slot_count - 1; i >= 0; i--)
    {
        const MaterialSlot *slot = &component->slots[i];
        bool covered = false;
        if (surface == MATERIAL_SURFACE_TOP)
        {
            covered = (slot->covers & MATERIAL_COVERS_TOP) != 0;
        }
        else if (wall_index >= 0 && wall_index <= MATERIAL_MAX_WALL)
        {
            covered = (slot->covers & MATERIAL_COVERS_ALL_WALLS) != 0 || ((slot->walls >> wall_index) & 1u) != 0;
        }
        if (covered)
        {
            return slot;
        }
    }
    return NULL;
}

bool Material_HasAnyTexture(const MaterialComponent *component)
{
    for (int i = 0; component && i < component->slot_count; i++)
    {
        if (component->slots[i].texture_id != INVALID_TEXTURE_ID)
        {
            return true;
        }
    }
    return false;
}

bool MaterialSlot_HasLook(const MaterialSlot *slot)
{
    return slot && (slot->texture_id != INVALID_TEXTURE_ID || slot->colour.a > 0);
}

// Mapping name table, indexed by the enum value.
static const char *const s_mapping_names[MATERIAL_MAPPING_COUNT] = {"stretch", "tile", "wrap"};

const char *MaterialMapping_ToName(MaterialMapping mapping)
{
    return ((int)mapping >= 0 && (int)mapping < MATERIAL_MAPPING_COUNT) ? s_mapping_names[mapping] : NULL;
}

bool MaterialMapping_FromName(const char *name, MaterialMapping *out)
{
    for (int i = 0; name && i < MATERIAL_MAPPING_COUNT; i++)
    {
        if (strcmp(name, s_mapping_names[i]) == 0)
        {
            *out = (MaterialMapping)i;
            return true;
        }
    }
    return false;
}

// Walk the set bit by bit; a run of two or more consecutive walls is written as a range.
void Material_FormatWalls(uint64_t walls, char *out, size_t out_bytes)
{
    if (!out || out_bytes == 0)
    {
        return;
    }
    out[0] = '\0';
    size_t used = 0;
    int wall = 0;
    while (wall <= MATERIAL_MAX_WALL)
    {
        if (!((walls >> wall) & 1u))
        {
            wall++;
            continue;
        }
        int run_end = wall;
        while (run_end + 1 <= MATERIAL_MAX_WALL && ((walls >> (run_end + 1)) & 1u))
        {
            run_end++;
        }
        const char *separator = (used > 0) ? ", " : "";
        int written = (run_end > wall) ? snprintf(out + used, out_bytes - used, "%s%d-%d", separator, wall, run_end)
                                       : snprintf(out + used, out_bytes - used, "%s%d", separator, wall);
        if (written < 0 || (size_t)written >= out_bytes - used)
        {
            out[out_bytes - 1] = '\0'; // Truncated: stop rather than overrun
            return;
        }
        used += (size_t)written;
        wall = run_end + 1;
    }
}

// Read one non-negative number at *cursor (skipping leading spaces); false when there is none or it exceeds the max.
static bool ReadWallNumber(const char **cursor, int *out_number)
{
    const char *p = *cursor;
    while (isspace((unsigned char)*p))
    {
        p++;
    }
    if (!isdigit((unsigned char)*p))
    {
        return false;
    }
    int number = 0;
    while (isdigit((unsigned char)*p))
    {
        number = (number * 10) + (*p - '0');
        if (number > MATERIAL_MAX_WALL)
        {
            return false;
        }
        p++;
    }
    while (isspace((unsigned char)*p))
    {
        p++;
    }
    *cursor = p;
    *out_number = number;
    return true;
}

bool Material_ParseWalls(const char *text, uint64_t *out_walls)
{
    if (!text || !out_walls)
    {
        return false;
    }

    const char *p = text;
    while (isspace((unsigned char)*p))
    {
        p++;
    }
    uint64_t walls = 0;
    if (*p == '\0')
    {
        *out_walls = 0; // Empty text is the empty set
        return true;
    }

    // Items separated by commas; each is "n" or "a-b" with a <= b.
    for (;;)
    {
        int first = 0;
        if (!ReadWallNumber(&p, &first))
        {
            return false;
        }
        int last = first;
        if (*p == '-')
        {
            p++;
            if (!ReadWallNumber(&p, &last) || last < first)
            {
                return false;
            }
        }
        for (int wall = first; wall <= last; wall++)
        {
            walls |= ((uint64_t)1u << wall);
        }
        if (*p == '\0')
        {
            break;
        }
        if (*p != ',')
        {
            return false;
        }
        p++;
    }
    *out_walls = walls;
    return true;
}
