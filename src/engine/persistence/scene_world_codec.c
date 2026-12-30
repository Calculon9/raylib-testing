/**********************************************************************************************
 *
 * SCENE WORLD CODEC
 *
 * Writes one world: its fields, frame, grid, container friction and restitution, cells (palette plus run-length
 * string) and its entities, followed by the sleep persistence sections.
 *
 **********************************************************************************************/

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "common/common.h"
#include "memory/cmemory.h"
#include "math/coordinate_space.h"
#include "persistence/scene_internal.h"
#include "world/world.h"
#include "world/world_kind.h"   // "engine": the kind of each world
#include "world/world3d.h"      // World3d (a saved 3D world)
#include "world/fluid_spill.h"   // A 3D world's spills, saved by cell
#include "entities/fluid_catalogue.h" // Spilt fluids saved by name
#include "system/post_process.h" // World style names (PostFX_WorldStyleName / FromName)
#include "entities/entity_registry.h" // EntityRegistry_RemoveComponent (the root's previous world components)

// Distinct cell kinds allowed in one world's palette (palette indices are stored as uint16_t).
#define SCENE_MAX_PALETTE 4096

//----------------------------------------------------------------------------------
// Cells
//----------------------------------------------------------------------------------

// The cell every grid starts with: present, no tile, no effect, identity warp.
static Cell SceneCell_Default(void)
{
    Cell cell = {0};
    cell.flags = CELL_FLAG_PRESENT;
    cell.warp_basis = IDENTITY_BASIS_2D;
    return cell;
}

// True when two cells hold identical authored state (the fields listed in Cell_CopyAuthored). Compared field by
// field because the struct may hold padding.
static bool SceneCell_Equal(const Cell *a, const Cell *b)
{
    return a->flags == b->flags && a->effect.type_flags == b->effect.type_flags &&
           a->effect.magnitude == b->effect.magnitude && a->effect.duration == b->effect.duration &&
           a->value == b->value && a->warp_basis.u.x == b->warp_basis.u.x && a->warp_basis.u.y == b->warp_basis.u.y &&
           a->warp_basis.v.x == b->warp_basis.v.x && a->warp_basis.v.y == b->warp_basis.v.y &&
           a->tile_type == b->tile_type;
}

// Write one palette entry holding only the fields that differ from the default cell ("{}" for the default).
static void SceneCell_WriteEntry(SceneWriteCtx *ctx, const Cell *cell)
{
    const Cell defaults = SceneCell_Default();
    const char *names[16];
    bool first = true;

    SceneWrite_Printf(ctx, "{");
    if (cell->flags != defaults.flags)
    {
        size_t count = CellFlags_ToNames(cell->flags, names, sizeof names / sizeof names[0]);
        SceneWrite_Printf(ctx, "\"flags\":");
        SceneWrite_NameArray(ctx, names, count);
        first = false;
    }
    if (cell->effect.type_flags != 0 || cell->effect.magnitude != 0.0f || cell->effect.duration != 0.0f)
    {
        size_t count = CellEffectFlags_ToNames(cell->effect.type_flags, names, sizeof names / sizeof names[0]);
        SceneWrite_Printf(ctx, first ? "\"effect\":{\"types\":" : ",\"effect\":{\"types\":");
        SceneWrite_NameArray(ctx, names, count);
        SceneWrite_Printf(ctx, ",\"magnitude\":");
        SceneWrite_Float(ctx, cell->effect.magnitude);
        SceneWrite_Printf(ctx, ",\"duration\":");
        SceneWrite_Float(ctx, cell->effect.duration);
        SceneWrite_Printf(ctx, "}");
        first = false;
    }
    if (cell->value != 0.0f)
    {
        SceneWrite_Printf(ctx, first ? "\"value\":" : ",\"value\":");
        SceneWrite_Float(ctx, cell->value);
        first = false;
    }
    if (cell->warp_basis.u.x != 1.0f || cell->warp_basis.u.y != 0.0f || cell->warp_basis.v.x != 0.0f ||
        cell->warp_basis.v.y != 1.0f)
    {
        SceneWrite_Printf(ctx, first ? "\"warp_u\":" : ",\"warp_u\":");
        SceneWrite_Vec2(ctx, cell->warp_basis.u);
        SceneWrite_Printf(ctx, ",\"warp_v\":");
        SceneWrite_Vec2(ctx, cell->warp_basis.v);
        first = false;
    }
    if (cell->tile_type != 0)
    {
        // The catalogue index shifts when tile files are added or removed, so the NAME is saved.
        const char *tile_name = TilePalette_NameForType(cell->tile_type);
        if (tile_name && strcmp(tile_name, "<unknown>") != 0)
        {
            SceneWrite_Printf(ctx, first ? "\"tile\":" : ",\"tile\":");
            SceneWrite_String(ctx, tile_name);
        }
        else
        {
            ctx->warnings++; // Unknown tile index: saved as the default tile.
        }
    }
    SceneWrite_Printf(ctx, "}");
}

// Write "cells":{"palette":[...],"runs":"idx:count,..."} for a world's grid. Cells are classified into a palette of
// distinct authored states, then the row-major cell array (index = row * columns + column) is run-length encoded.
static void SceneWorldCodec_WriteCells(SceneWriteCtx *ctx, const Space2d *space)
{
    size_t cell_total = (size_t)space->columns * (size_t)space->rows;
    if (space->columns <= 0 || space->rows <= 0 || !space->cells.items || (size_t)space->cells.count < cell_total)
    {
        SceneWrite_Fail(ctx, "A world has an inconsistent cell grid");
        return;
    }

    Cell *palette = (Cell *)TryAllocateBytes(sizeof(Cell) * SCENE_MAX_PALETTE);
    uint16_t *indices = (uint16_t *)TryAllocateBytes(sizeof(uint16_t) * cell_total);
    if (!palette || !indices)
    {
        SceneWrite_Fail(ctx, "Out of memory while encoding cells");
    }
    else
    {
        int palette_count = 1;
        palette[0] = SceneCell_Default(); // Index 0 is always the default cell.
        int last_hit = 0;

        // Pass 1: classify every cell. The previous hit is tried first because neighbouring cells usually match.
        for (size_t k = 0; k < cell_total && !ctx->failed; k++)
        {
            const Cell *cell = (const Cell *)((const char *)space->cells.items + k * space->cells.elem_bytes);
            int found = -1;
            if (SceneCell_Equal(cell, &palette[last_hit]))
            {
                found = last_hit;
            }
            for (int p = 0; found < 0 && p < palette_count; p++)
            {
                if (SceneCell_Equal(cell, &palette[p]))
                {
                    found = p;
                }
            }
            if (found < 0)
            {
                if (palette_count >= SCENE_MAX_PALETTE)
                {
                    SceneWrite_Fail(ctx, "A world has too many distinct cell types");
                    break;
                }
                palette[palette_count] = *cell;
                found = palette_count++;
            }
            indices[k] = (uint16_t)found;
            last_hit = found;
        }

        if (!ctx->failed)
        {
            SceneWrite_Printf(ctx, "\"cells\":{\"palette\":[");
            for (int p = 0; p < palette_count; p++)
            {
                SceneWrite_Printf(ctx, p > 0 ? "," : "");
                SceneCell_WriteEntry(ctx, &palette[p]);
            }
            SceneWrite_Printf(ctx, "],\"runs\":\"");

            // Pass 2: run-length encode as "index:count" pairs separated by commas.
            size_t run_start = 0;
            for (size_t k = 1; k <= cell_total; k++)
            {
                if (k == cell_total || indices[k] != indices[run_start])
                {
                    SceneWrite_Printf(ctx, run_start > 0 ? ",%u:%u" : "%u:%u", (unsigned)indices[run_start],
                                      (unsigned)(k - run_start));
                    run_start = k;
                }
            }
            SceneWrite_Printf(ctx, "\"}");
        }
    }

    if (palette)
    {
        Deallocate((void **)&palette, sizeof(Cell) * SCENE_MAX_PALETTE);
    }
    if (indices)
    {
        Deallocate((void **)&indices, sizeof(uint16_t) * cell_total);
    }
}

static bool SceneRuns_Decode(const char *runs, int palette_count, size_t total,
                             void (*visit)(void *context, long index, size_t first, size_t count), void *context);
// Write ,"volume":{"palette":[tile names],"runs":"idx:count,..."} for a 3D world's own volume cells: the layers above the
// floor (layer 0 is the grid's cells, saved with them), cell by cell with x fastest, then y, then z from layer 1. Index 0
// is an empty cell and index i a cell of tile palette[i - 1] (by name, so a changed tile set still finds its tiles).
// Nothing is written when no cell sits above the floor.
static void SceneWorldCodec_WriteVolume(SceneWriteCtx *ctx, World3d *world)
{
    World3d_SyncVolume(world); // The volume as the grid is now (an edit this frame may have grown it)
    const MatterGrid *volume = World3d_Volume(world);
    if (!volume || volume->dim_z < 2 || World3d_VolumeTop(world) <= 1.0f)
    {
        return;
    }
    // The palette: each material in order of first appearance (index 0 stays the empty cell).
    int index_of[MATTER_GRID_MAX_MATERIAL + 1] = {0};
    int material_of[MATTER_GRID_MAX_MATERIAL + 1] = {0};
    int palette_count = 1;
    for (int z = 1; z < volume->dim_z; z++)
    {
        for (int y = 0; y < volume->dim_y; y++)
        {
            for (int x = 0; x < volume->dim_x; x++)
            {
                const int material = MatterGrid_MaterialAt(volume, x, y, z);
                if (material != MATTER_NO_MATERIAL && index_of[material] == 0)
                {
                    index_of[material] = palette_count;
                    material_of[palette_count++] = material;
                }
            }
        }
    }
    SceneWrite_Printf(ctx, ",\n\"volume\":{\"palette\":[");
    for (int p = 1; p < palette_count; p++)
    {
        const char *name = TilePalette_NameForType(World3d_TileOfMaterial(material_of[p]));
        SceneWrite_Printf(ctx, p > 1 ? "," : "");
        SceneWrite_String(ctx, name ? name : "");
    }
    SceneWrite_Printf(ctx, "],\"runs\":\"");
    int run_index = -1;
    size_t run_length = 0;
    bool first_run = true;
    for (int z = 1; z < volume->dim_z; z++)
    {
        for (int y = 0; y < volume->dim_y; y++)
        {
            for (int x = 0; x < volume->dim_x; x++)
            {
                const int index = index_of[MatterGrid_MaterialAt(volume, x, y, z)];
                if (index != run_index && run_length > 0)
                {
                    SceneWrite_Printf(ctx, first_run ? "%d:%zu" : ",%d:%zu", run_index, run_length);
                    first_run = false;
                    run_length = 0;
                }
                run_index = index;
                run_length++;
            }
        }
    }
    SceneWrite_Printf(ctx, first_run ? "%d:%zu\"}" : ",%d:%zu\"}", run_index, run_length);
}

// What the spill writer's visits share: the write context, which fluid types are used and each one's palette index.
typedef struct SceneSpillWrite
{
    SceneWriteCtx *ctx;
    int index_of[256]; // A fluid type's palette index + 1 (0: not used)
    int count;         // Palette entries
    bool first;        // No cell written yet
} SceneSpillWrite;
// First visit: note the wet cell's fluid type in the palette.
static void SceneSpill_NoteType(void *context, int x, int y, int z, float fill, int fluid_type)
{
    (void)x, (void)y, (void)z, (void)fill;
    SceneSpillWrite *write = (SceneSpillWrite *)context;
    if (fluid_type >= 0 && fluid_type < 256 && write->index_of[fluid_type] == 0)
    {
        write->index_of[fluid_type] = ++write->count;
    }
}
// Second visit: write the wet cell as x, y, z, palette index, fill.
static void SceneSpill_WriteCell(void *context, int x, int y, int z, float fill, int fluid_type)
{
    SceneSpillWrite *write = (SceneSpillWrite *)context;
    SceneWrite_Printf(write->ctx, write->first ? "%d,%d,%d,%d," : ",%d,%d,%d,%d,", x, y, z,
                      write->index_of[fluid_type & 255] - 1);
    SceneWrite_Float(write->ctx, fill);
    write->first = false;
}
// Write ,"spills":{"fluids":[names],"cells":[x,y,z,f,fill,...]} for a 3D world's spilt liquid (world/fluid_spill.h):
// each wet volume cell as its cell, its fluid's index into "fluids" (saved by name, as a FLUID is) and its fill.
// Nothing is written without spills.
static void SceneWorldCodec_WriteSpills(SceneWriteCtx *ctx, const World3d *world)
{
    static SceneSpillWrite write; // Kept off the stack (the palette table)
    write = (SceneSpillWrite){.ctx = ctx, .first = true};
    FluidSpill_ForEachWet(world, SceneSpill_NoteType, &write);
    if (write.count == 0)
    {
        return;
    }
    SceneWrite_Printf(ctx, ",\n\"spills\":{\"fluids\":[");
    for (int p = 1; p <= write.count; p++)
    {
        for (int type = 0; type < 256; type++)
        {
            if (write.index_of[type] == p)
            {
                const FluidType *fluid = FluidCatalogue_Get(type);
                SceneWrite_Printf(ctx, p > 1 ? "," : "");
                SceneWrite_String(ctx, fluid ? fluid->name : "");
            }
        }
    }
    SceneWrite_Printf(ctx, "],\"cells\":[");
    FluidSpill_ForEachWet(world, SceneSpill_WriteCell, &write);
    SceneWrite_Printf(ctx, "]}");
}
// Apply a 3D world's "spills" object (SceneWorldCodec_WriteSpills) to its volume, made at the loaded size. A malformed
// object, an unknown fluid or a cell out of range is skipped with a warning; it never fails the load.
static void SceneWorld_ApplySpills(SceneLoadCtx *ctx, const cJSON *spills_json, World3d *world)
{
    const MatterGrid *volume = World3d_Volume(world);
    const cJSON *fluids = SceneJson_Item(spills_json, "fluids");
    const cJSON *cells = SceneJson_Item(spills_json, "cells");
    if (!spills_json || !volume)
    {
        return;
    }
    if (!cJSON_IsArray(fluids) || !cJSON_IsArray(cells) || cJSON_GetArraySize(cells) % 5 != 0)
    {
        SceneLoad_Warn(ctx, "A world's spills are malformed; they are left out");
        return;
    }
    // Each palette entry's fluid type (-1: unknown here, its cells are left out).
    int type_of[256];
    const int palette_count = cJSON_GetArraySize(fluids);
    for (int p = 0; p < palette_count && p < 256; p++)
    {
        const cJSON *name = cJSON_GetArrayItem(fluids, p);
        type_of[p] = -1;
        if (!cJSON_IsString(name) || !FluidCatalogue_IndexFromName(name->valuestring, &type_of[p]))
        {
            SceneLoad_Warn(ctx, "Unknown fluid '%s' in a world's spills; its liquid is left out",
                           cJSON_IsString(name) ? name->valuestring : "?");
            type_of[p] = -1;
        }
    }
    int skipped = 0;
    const cJSON *item = cells->child;
    while (item)
    {
        // Five numbers a cell: x, y, z, the palette index, the fill.
        double v[5];
        bool numbers = true;
        for (int k = 0; k < 5; k++, item = item->next)
        {
            numbers = numbers && cJSON_IsNumber(item) && isfinite(item->valuedouble);
            v[k] = numbers ? item->valuedouble : 0.0;
        }
        const int x = (int)v[0], y = (int)v[1], z = (int)v[2], p = (int)v[3];
        if (!numbers || x < 0 || y < 0 || z < 0 || x >= volume->dim_x || y >= volume->dim_y || z >= volume->dim_z ||
            p < 0 || p >= palette_count || p >= 256 || type_of[p] < 0 || !(v[4] > 0.0) || v[4] > 4.0)
        {
            skipped++;
            continue;
        }
        const Vector3d centre = {volume->origin.x + (float)x + 0.5f, volume->origin.y + (float)y + 0.5f,
                                 volume->origin.z + (float)z + 0.5f};
        FluidSpill_Add(world, centre, type_of[p], (float)v[4]);
    }
    if (skipped > 0)
    {
        SceneLoad_Warn(ctx, "%d spilt cell(s) of a world were out of range; they are left out", skipped);
    }
}
// Where the volume's runs go: the volume, and each palette index's material.
typedef struct SceneVolumeRunTarget
{
    MatterGrid *volume;
    const int *material_of;
} SceneVolumeRunTarget;
// A volume run: cells first .. first + count (counted from layer 1, x fastest) take palette entry `index`'s material.
static void SceneVolume_VisitRun(void *context, long index, size_t first, size_t count)
{
    const SceneVolumeRunTarget *target = (const SceneVolumeRunTarget *)context;
    if (index == 0)
    {
        return; // Empty cells: the volume starts empty above the floor
    }
    const size_t per_layer = (size_t)target->volume->dim_x * (size_t)target->volume->dim_y;
    for (size_t i = first; i < first + count; i++)
    {
        const int z = 1 + (int)(i / per_layer);
        const int y = (int)((i % per_layer) / (size_t)target->volume->dim_x);
        const int x = (int)(i % (size_t)target->volume->dim_x);
        MatterGrid_SetMaterial(target->volume, x, y, z, target->material_of[index]);
    }
}
// Parse (and, when `volume` is non-NULL, apply) a 3D world's "volume" object for a grid of `columns` x `rows` x
// `layers`. Absent means no cells above the floor. A tile name this build does not know reads as the default tile, with
// a warning when applied. False for a malformed section.
static bool SceneWorld_ParseVolume(SceneLoadCtx *ctx, const cJSON *volume_json, int columns, int rows, int layers,
                                   MatterGrid *volume)
{
    if (!volume_json)
    {
        return true;
    }
    const cJSON *palette_json = SceneJson_Item(volume_json, "palette");
    const char *runs = SceneJson_String(volume_json, "runs");
    const int palette_count = cJSON_IsArray(palette_json) ? cJSON_GetArraySize(palette_json) + 1 : 0;
    if (!runs || palette_count < 1 || palette_count > MATTER_GRID_MAX_MATERIAL + 1 || layers < 2)
    {
        return false;
    }
    int material_of[MATTER_GRID_MAX_MATERIAL + 1] = {0};
    for (int p = 1; p < palette_count; p++)
    {
        const cJSON *name = cJSON_GetArrayItem(palette_json, p - 1);
        if (!cJSON_IsString(name))
        {
            return false;
        }
        int tile_type = 0;
        if (!TilePalette_TypeFromName(name->valuestring, &tile_type) && volume)
        {
            SceneLoad_Warn(ctx, "Unknown tile '%s' in a world's volume; its cells use the default tile", name->valuestring);
        }
        material_of[p] = World3d_MaterialOfTile(tile_type);
    }
    const size_t total = (size_t)columns * (size_t)rows * (size_t)(layers - 1);
    SceneVolumeRunTarget target = {volume, material_of};
    return SceneRuns_Decode(runs, palette_count, total, volume ? SceneVolume_VisitRun : NULL, &target);
}

//----------------------------------------------------------------------------------
// World
//----------------------------------------------------------------------------------

// Write one world object: identity, parent, gravity, flags, mode, colours, frame, grid, container friction and restitution, cells,
// entities (one per line), then the sleep persistence sections.
void SceneWorldCodec_Write(SceneWriteCtx *ctx, World *world, bool is_root)
{
    const int world_sid = SceneSid_Of(ctx, world->grid_space.object.id);
    const Space2d *space = &world->grid_space.space;
    const char *names[16];

    // "engine": which engine simulates the world. A 3D world's own fields are written as for any world, and its
    // bodies after its entities ("bodies", scene_body3d_codec.c).
    SceneWrite_Printf(ctx, "{\"sid\":%d,\"kind\":\"%s\",\"engine\":\"%s\"", world_sid, is_root ? "root" : "world",
                      WorldKind_ToName(world->kind));
    if (!is_root)
    {
        // A root-level world's parent is the root world (sid 1); an unresolved parent also reads as the root.
        int parent_sid = SceneSid_Of(ctx, world->grid_space.object.parent_id);
        SceneWrite_Printf(ctx, ",\"parent\":%d", parent_sid != 0 ? parent_sid : 1);
    }
    SceneWrite_Printf(ctx, ",\"gravity\":");
    SceneWrite_Float(ctx, world->gravity);
    SceneWrite_Printf(ctx, ",\"height_gravity\":");
    SceneWrite_Float(ctx, world->height_gravity);
    // A 3D world's vertical placement, only when it is not the default (an older file has neither key).
    const World3d *world_3d = World_AsConst3d(world);
    if (world_3d)
    {
        if (world_3d->origin_z != WORLD3D_ORIGIN_Z_DEFAULT)
        {
            SceneWrite_Printf(ctx, ",\"z_origin\":");
            SceneWrite_Float(ctx, world_3d->origin_z);
        }
        if (world_3d->scale_z != WORLD3D_SCALE_Z_DEFAULT)
        {
            SceneWrite_Printf(ctx, ",\"z_scale\":");
            SceneWrite_Float(ctx, world_3d->scale_z);
        }
    }
    // A 3D world's x gravity, only when it is not zero (the "gravity" / "height_gravity" keys above are unchanged, so
    // an older build loads the file and simply has no x pull).
    if (world_3d && world_3d->gravity_x != WORLD3D_GRAVITY_X_DEFAULT)
    {
        SceneWrite_Printf(ctx, ",\"gravity_x\":");
        SceneWrite_Float(ctx, world_3d->gravity_x);
    }
    // The world's own components (AMBIENCE, SUN ...), keyed by its id like an entity's. Nothing when it has none.
    SceneComponentCodec_Write(ctx, world->grid_space.object.id);

    size_t flag_count = WorldFlags_ToNames(world->flags, names, sizeof names / sizeof names[0]);
    SceneWrite_Printf(ctx, ",\"flags\":");
    SceneWrite_NameArray(ctx, names, flag_count);

    const char *mode_name = WorldMode_ToName(world->mode);
    SceneWrite_Printf(ctx, ",\"mode\":");
    SceneWrite_String(ctx, mode_name ? mode_name : "paused");
    // The render style is written only when the world has its own (the default, inherit, is left out).
    if (world->style_id != WORLD_STYLE_INHERIT && PostFX_WorldStyleName(world->style_id))
    {
        SceneWrite_Printf(ctx, ",\"style\":");
        SceneWrite_String(ctx, PostFX_WorldStyleName(world->style_id));
    }
    // The entry rule, likewise only when not the default (open), so a scene that never sets one is unchanged.
    if (world->entry != WORLD_ENTRY_OPEN && WorldEntry_ToName(world->entry))
    {
        SceneWrite_Printf(ctx, ",\"entry\":");
        SceneWrite_String(ctx, WorldEntry_ToName(world->entry));
    }

    SceneWrite_Printf(ctx, ",\"fill\":");
    SceneWrite_Colour(ctx, world->grid_space.colour_fill);
    SceneWrite_Printf(ctx, ",\"line\":");
    SceneWrite_Colour(ctx, world->grid_space.colour_line);

    // Frame: placement and basis in the parent, plus the local extents (the root's differ from its grid origin).
    SceneWrite_Printf(ctx, ",\n\"frame\":{\"origin\":");
    SceneWrite_Vec2(ctx, space->frame.origin_in_parent);
    SceneWrite_Printf(ctx, ",\"u\":");
    SceneWrite_Vec2(ctx, space->frame.basis.u);
    SceneWrite_Printf(ctx, ",\"v\":");
    SceneWrite_Vec2(ctx, space->frame.basis.v);
    SceneWrite_Printf(ctx, ",\"local_min\":");
    SceneWrite_Vec2(ctx, space->frame.local_min);
    SceneWrite_Printf(ctx, ",\"local_max\":");
    SceneWrite_Vec2(ctx, space->frame.local_max);
    SceneWrite_Printf(ctx, "},\n\"grid\":{\"origin\":");
    SceneWrite_Vec2(ctx, space->grid_origin);
    SceneWrite_Printf(ctx, ",\"columns\":%d,\"rows\":%d", space->columns, space->rows);
    // A 3D world's z resolution (an older file has none: the default then).
    if (World_AsConst3d(world))
    {
        SceneWrite_Printf(ctx, ",\"layers\":%d", World_AsConst3d(world)->layers);
    }
    SceneWrite_Printf(ctx, "}");

    // Container body material (the rest of the container body is derived on load).
    SceneWrite_Printf(ctx, ",\n\"container\":{\"restitution\":");
    SceneWrite_Float(ctx, world->grid_space.object.restitution);
    SceneWrite_Printf(ctx, ",\"friction\":");
    SceneWrite_Float(ctx, world->grid_space.object.friction);
    SceneWrite_Printf(ctx, "},\n");

    SceneWorldCodec_WriteCells(ctx, space);
    if (World_As3d(world))
    {
        SceneWorldCodec_WriteVolume(ctx, World_As3d(world)); // The volume's own cells, above the floor
        SceneWorldCodec_WriteSpills(ctx, World_As3d(world)); // Its spilt liquid
    }

    // Entities, one per line so the file diffs and streams well.
    SceneWrite_Printf(ctx, ",\n\"entities\":[");
    bool first_entity = true;
    const LArray *world_entities = World_Entities2d(world); // A 3D world holds no 2D bodies, only bodies
    for (int i = 0; i < world_entities->count && !ctx->failed; i++)
    {
        const Body2d *entity = (const Body2d *)LArray_Get((LArray *)world_entities, i);
        if (!entity || !SceneBody2dCodec_IsSaved(entity))
        {
            continue;
        }
        const SceneSidEntry *entry = SceneSid_Find(ctx, entity->id);
        if (!entry || entry->entity != entity)
        {
            continue; // Skipped by the sid pass (bad id).
        }
        SceneWrite_Printf(ctx, first_entity ? "\n" : ",\n");
        SceneBody2dCodec_Write(ctx, entity, entry->sid, world_sid);
        first_entity = false;
    }
    SceneWrite_Printf(ctx, "\n]");
    SceneBody3dCodec_Write(ctx, World_As3d(world)); // A 3D world's bodies (nothing for a 2D world)

    SceneBody2dCodec_WriteSleepState(ctx, world, world_sid);
    SceneWrite_Printf(ctx, "}");
}

//----------------------------------------------------------------------------------
// Loading: cells
//----------------------------------------------------------------------------------

// Largest grid side accepted for a nested world (the growth cap) and for any world while parsing.
#define SCENE_MAX_NESTED_GRID_SIDE 512
#define SCENE_MAX_GRID_SIDE 4096

// Parse one palette entry into a Cell. Starts from the default cell and applies only the keys present, the exact
// inverse of SceneCell_WriteEntry. False when a present value has the wrong type; an unknown tile name warns and
// falls back to tile 0.
static bool SceneCell_ParseEntry(SceneLoadCtx *ctx, const cJSON *entry, Cell *out)
{
    *out = SceneCell_Default();
    if (!cJSON_IsObject(entry))
    {
        return false;
    }

    int unknown = 0;
    unsigned flags = CELL_FLAG_PRESENT;
    if (!SceneJson_Flags(entry, "flags", SceneFlag_Cell, CELL_FLAG_PRESENT, &flags, &unknown))
    {
        return false;
    }
    out->flags = (CellFlags)flags;

    const cJSON *effect = SceneJson_Item(entry, "effect");
    if (effect)
    {
        unsigned types = 0u;
        if (!cJSON_IsObject(effect) || !SceneJson_Flags(effect, "types", SceneFlag_CellEffect, 0u, &types, &unknown) ||
            !SceneJson_Float(effect, "magnitude", &out->effect.magnitude, 0.0f) ||
            !SceneJson_Float(effect, "duration", &out->effect.duration, 0.0f))
        {
            return false;
        }
        out->effect.type_flags = (CellEffectFlags)types;
    }

    if (!SceneJson_Float(entry, "value", &out->value, 0.0f) ||
        !SceneJson_Vec2(entry, "warp_u", &out->warp_basis.u, out->warp_basis.u) ||
        !SceneJson_Vec2(entry, "warp_v", &out->warp_basis.v, out->warp_basis.v))
    {
        return false;
    }

    const cJSON *tile = SceneJson_Item(entry, "tile");
    if (tile)
    {
        int tile_type = 0;
        if (!cJSON_IsString(tile))
        {
            return false;
        }
        if (!TilePalette_TypeFromName(tile->valuestring, &tile_type))
        {
            SceneLoad_Warn(ctx, "Unknown tile '%s'; the cell uses the default tile", tile->valuestring);
            tile_type = 0;
        }
        out->tile_type = tile_type;
    }
    if (unknown > 0)
    {
        SceneLoad_Warn(ctx, "A cell has %d unknown flag name(s)", unknown);
    }
    return true;
}

// Decode the "idx:count,idx:count" run string. Every index must be below `palette_count` and the counts must add up to
// exactly `total`. Each run is passed to `visit` (index, first position, count), when it is not NULL; otherwise the
// string is only validated. Shared by a world's cells and a 3D world's volume.
static bool SceneRuns_Decode(const char *runs, int palette_count, size_t total,
                             void (*visit)(void *context, long index, size_t first, size_t count), void *context)
{
    size_t cursor = 0;
    const char *p = runs;
    while (*p != '\0')
    {
        char *end = NULL;
        long index = strtol(p, &end, 10);
        if (end == p || *end != ':' || index < 0 || index >= palette_count)
        {
            return false;
        }
        p = end + 1;
        long count = strtol(p, &end, 10);
        if (end == p || count <= 0 || (size_t)count > total - cursor)
        {
            return false;
        }
        if (visit)
        {
            visit(context, index, cursor, (size_t)count);
        }
        cursor += (size_t)count;
        p = end;
        if (*p == ',')
        {
            p++;
        }
        else if (*p != '\0')
        {
            return false;
        }
    }
    return cursor == total;
}
// Where a cells run is written: the palette and the destination cells (stride = element size).
typedef struct SceneCellsRunTarget
{
    const Cell *palette;
    char *dest;
    size_t stride;
} SceneCellsRunTarget;
// A cells run: palette entry `index` copied into cells first .. first + count.
static void SceneCells_VisitRun(void *context, long index, size_t first, size_t count)
{
    const SceneCellsRunTarget *target = (const SceneCellsRunTarget *)context;
    for (size_t i = 0; i < count; i++)
    {
        memcpy(target->dest + (first + i) * target->stride, &target->palette[index], sizeof(Cell));
    }
}// Parse (and, when `space` is non-NULL, apply) a world's "cells" object. With a NULL space only the palette and run
// string are validated against `cell_total`.
static bool SceneWorld_ParseCells(SceneLoadCtx *ctx, const cJSON *cells, size_t cell_total, Space2d *space)
{
    const cJSON *palette_json = SceneJson_Item(cells, "palette");
    const char *runs = SceneJson_String(cells, "runs");
    int palette_count = cJSON_IsArray(palette_json) ? cJSON_GetArraySize(palette_json) : 0;
    if (!runs || palette_count < 1 || palette_count > SCENE_MAX_PALETTE)
    {
        return SceneLoad_Fail(ctx, "A world has a missing or invalid cells section");
    }

    Cell *palette = (Cell *)TryAllocateBytes(sizeof(Cell) * (size_t)palette_count);
    if (!palette)
    {
        return SceneLoad_Fail(ctx, "Out of memory while reading cells");
    }

    bool ok = true;
    for (int i = 0; ok && i < palette_count; i++)
    {
        ok = SceneCell_ParseEntry(ctx, cJSON_GetArrayItem(palette_json, i), &palette[i]);
    }
    if (ok)
    {
        SceneCellsRunTarget target = {palette, space ? (char *)space->cells.items : NULL,
                                      space ? space->cells.elem_bytes : sizeof(Cell)};
        ok = SceneRuns_Decode(runs, palette_count, cell_total, space ? SceneCells_VisitRun : NULL, &target);
    }
    Deallocate((void **)&palette, sizeof(Cell) * (size_t)palette_count);
    return ok ? true : SceneLoad_Fail(ctx, "A world's cells section is malformed");
}

//----------------------------------------------------------------------------------
// Loading: validation
//----------------------------------------------------------------------------------

// Read a world's frame and grid. False when a section is missing or a value is malformed. The grid size is returned
// raw: the caller applies the root / nested limits.
static bool SceneWorld_ReadGeometry(const cJSON *world_json, Frame2d *frame, Vector2d *grid_origin, int *columns,
                                    int *rows)
{
    const cJSON *frame_json = SceneJson_Item(world_json, "frame");
    const cJSON *grid_json = SceneJson_Item(world_json, "grid");
    if (!cJSON_IsObject(frame_json) || !cJSON_IsObject(grid_json))
    {
        return false;
    }
    return SceneJson_Vec2(frame_json, "origin", &frame->origin_in_parent, ZERO_VECTOR_2D) &&
           SceneJson_Vec2(frame_json, "u", &frame->basis.u, (Vector2d){1.0f, 0.0f}) &&
           SceneJson_Vec2(frame_json, "v", &frame->basis.v, (Vector2d){0.0f, 1.0f}) &&
           SceneJson_Vec2(frame_json, "local_min", &frame->local_min, ZERO_VECTOR_2D) &&
           SceneJson_Vec2(frame_json, "local_max", &frame->local_max, ZERO_VECTOR_2D) &&
           SceneJson_Vec2(grid_json, "origin", grid_origin, ZERO_VECTOR_2D) &&
           SceneJson_Item(grid_json, "columns") != NULL && SceneJson_Item(grid_json, "rows") != NULL &&
           SceneJson_Int(grid_json, "columns", columns, 0, 1, SCENE_MAX_GRID_SIDE) &&
           SceneJson_Int(grid_json, "rows", rows, 0, 1, SCENE_MAX_GRID_SIDE);
}

// Validate one world object without touching live state: identity, fields, frame, grid, cells and every entity.
// Registers each sid (world and entities) in ctx->kind_of_sid and rejects duplicates.
bool SceneWorldCodec_Validate(SceneLoadCtx *ctx, const cJSON *world_json, bool is_root)
{
    if (!cJSON_IsObject(world_json))
    {
        return SceneLoad_Fail(ctx, "A world entry is not an object");
    }

    int sid = 0;
    if (!SceneJson_Item(world_json, "sid") || !SceneJson_Int(world_json, "sid", &sid, 0, 1, SCENE_MAX_SID))
    {
        return SceneLoad_Fail(ctx, "A world has a missing or invalid id");
    }
    if (ctx->kind_of_sid[sid] != SCENE_SID_UNUSED)
    {
        return SceneLoad_Fail(ctx, "Saved id %d is used twice", sid);
    }
    ctx->kind_of_sid[sid] = SCENE_SID_WORLD;

    const char *kind = SceneJson_String(world_json, "kind");
    if (!kind || strcmp(kind, is_root ? "root" : "world") != 0)
    {
        return SceneLoad_Fail(ctx, "World %d has the wrong kind (%s expected)", sid, is_root ? "root" : "world");
    }

    // The engine that simulates the world (older files are stamped "2d" by the migration). The root is always 2D, and
    // a 3D world is root-level (nesting with 3D worlds is not supported yet).
    WorldKind engine = WORLD_KIND_2D;
    if (!WorldKind_FromName(SceneJson_String(world_json, "engine"), &engine))
    {
        return SceneLoad_Fail(ctx, "World %d has a missing or unknown engine", sid);
    }
    if (engine != WORLD_KIND_2D && is_root)
    {
        return SceneLoad_Fail(ctx, "The root world must be 2d, not %s", WorldKind_ToName(engine));
    }

    // Scalars and colours.
    float gravity = 0.0f;
    float height_gravity = BODY2D_HEIGHT_GRAVITY;
    unsigned flags = 0u;
    int unknown = 0, parent = 0;
    ColourRgba fill = {0}, line = {0};
    if (!SceneJson_Float(world_json, "gravity", &gravity, 0.0f) ||
        !SceneJson_Float(world_json, "height_gravity", &height_gravity, BODY2D_HEIGHT_GRAVITY) ||
        !SceneJson_Flags(world_json, "flags", SceneFlag_World, 0u, &flags, &unknown) ||
        !SceneJson_Colour(world_json, "fill", &fill, fill) || !SceneJson_Colour(world_json, "line", &line, line) ||
        !SceneJson_Int(world_json, "parent", &parent, 1, 0, SCENE_MAX_SID))
    {
        return SceneLoad_Fail(ctx, "World %d has an invalid field", sid);
    }
    // A 3D world's vertical placement: finite, with the z scale inside the range the setter would clamp to.
    float z_origin = WORLD3D_ORIGIN_Z_DEFAULT;
    float z_scale = WORLD3D_SCALE_Z_DEFAULT;
    if (!SceneJson_Float(world_json, "z_origin", &z_origin, WORLD3D_ORIGIN_Z_DEFAULT) || !isfinite(z_origin) ||
        !SceneJson_Float(world_json, "z_scale", &z_scale, WORLD3D_SCALE_Z_DEFAULT) || !isfinite(z_scale) ||
        z_scale < WORLD3D_SCALE_Z_MIN || z_scale > WORLD3D_SCALE_Z_MAX)
    {
        return SceneLoad_Fail(ctx, "World %d has an invalid field", sid);
    }
    // A 3D world's x gravity: finite and inside the range the setter clamps to (absent: none).
    float gravity_x = WORLD3D_GRAVITY_X_DEFAULT;
    if (!SceneJson_Float(world_json, "gravity_x", &gravity_x, WORLD3D_GRAVITY_X_DEFAULT) || !isfinite(gravity_x) ||
        fabsf(gravity_x) > WORLD3D_GRAVITY_X_MAX)
    {
        return SceneLoad_Fail(ctx, "World %d has an invalid field", sid);
    }
    if (engine == WORLD_KIND_3D && parent > 1)
    {
        return SceneLoad_Fail(ctx, "World %d is a 3d world inside another world, which is not supported yet", sid);
    }
    const cJSON *mode_item = SceneJson_Item(world_json, "mode");
    if (mode_item && !cJSON_IsString(mode_item))
    {
        return SceneLoad_Fail(ctx, "World %d has an invalid mode", sid);
    }

    // Frame and grid.
    Frame2d frame = {0};
    Vector2d grid_origin = {0};
    int columns = 0, rows = 0;
    if (!SceneWorld_ReadGeometry(world_json, &frame, &grid_origin, &columns, &rows))
    {
        return SceneLoad_Fail(ctx, "World %d has an invalid frame or grid", sid);
    }
    float determinant = (frame.basis.u.x * frame.basis.v.y) - (frame.basis.u.y * frame.basis.v.x);
    if (!(fabsf(determinant) >= 0.0001f))
    {
        return SceneLoad_Fail(ctx, "World %d has a degenerate basis", sid);
    }
    if (is_root)
    {
        // The root grid is sized by the universe resolution at start-up, so a different size cannot be restored.
        const Space2d *live = &G_Universe.root_world.base.grid_space.space;
        if (columns != live->columns || rows != live->rows)
        {
            return SceneLoad_Fail(ctx, "The saved root grid (%d x %d) does not match this build (%d x %d)", columns, rows,
                                  live->columns, live->rows);
        }
    }
    else if (columns > SCENE_MAX_NESTED_GRID_SIDE || rows > SCENE_MAX_NESTED_GRID_SIDE)
    {
        return SceneLoad_Fail(ctx, "World %d is larger than %d cells on a side", sid, SCENE_MAX_NESTED_GRID_SIDE);
    }
    // A 3D world's z resolution, beside its columns and rows (absent in older files: the default), and its volume's own
    // cells above the floor (absent: none).
    int layers = WORLD3D_LAYERS_DEFAULT;
    if (!SceneJson_Int(SceneJson_Item(world_json, "grid"), "layers", &layers, WORLD3D_LAYERS_DEFAULT, 1,
                       WORLD3D_LAYERS_MAX))
    {
        return SceneLoad_Fail(ctx, "World %d has an invalid frame or grid", sid);
    }
    if (!SceneWorld_ParseVolume(ctx, SceneJson_Item(world_json, "volume"), columns, rows, layers, NULL))
    {
        return SceneLoad_Fail(ctx, "World %d has an invalid volume section", sid);
    }

    float restitution = 0.0f, friction = 0.0f;
    const cJSON *container = SceneJson_Item(world_json, "container");
    if (container && (!SceneJson_Float(container, "restitution", &restitution, 0.0f) ||
                      !SceneJson_Float(container, "friction", &friction, 0.0f)))
    {
        return SceneLoad_Fail(ctx, "World %d has an invalid container section", sid);
    }

    if (!SceneWorld_ParseCells(ctx, SceneJson_Item(world_json, "cells"), (size_t)columns * (size_t)rows, NULL))
    {
        return false;
    }

    // The world's own components: parsed into a scratch set only to reject malformed JSON (nothing is attached here).
    // The set is large (it holds one of every component), so it is heap allocated for the check.
    SceneComponentSet *component_check = (SceneComponentSet *)AllocateBytes(sizeof *component_check);
    if (!component_check)
    {
        return SceneLoad_Fail(ctx, "Out of memory checking world %d", sid);
    }
    bool components_ok = SceneComponentCodec_Parse(ctx, SceneJson_Item(world_json, "components"), component_check);
    Deallocate((void **)&component_check, sizeof *component_check);
    if (!components_ok)
    {
        return false;
    }

    // Entities: parse each into a scratch record (heavy, so heap allocated once per world) and register its sid.
    const cJSON *entities = SceneJson_Item(world_json, "entities");
    if (!cJSON_IsArray(entities))
    {
        return SceneLoad_Fail(ctx, "World %d has no entities array", sid);
    }
    SceneEntityRecord *record = (SceneEntityRecord *)TryAllocateBytes(sizeof(SceneEntityRecord));
    if (!record)
    {
        return SceneLoad_Fail(ctx, "Out of memory while validating entities");
    }
    bool ok = true;
    const cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, entities)
    {
        if (++ctx->entity_total > SCENE_MAX_ENTITIES)
        {
            ok = SceneLoad_Fail(ctx, "The file holds more than %d entities", SCENE_MAX_ENTITIES);
            break;
        }
        if (!SceneBody2dCodec_Parse(ctx, entry, record))
        {
            ok = false;
            break;
        }
        if (ctx->kind_of_sid[record->sid] != SCENE_SID_UNUSED)
        {
            ok = SceneLoad_Fail(ctx, "Saved id %d is used twice", record->sid);
            break;
        }
        ctx->kind_of_sid[record->sid] = SCENE_SID_ENTITY;
    }
    Deallocate((void **)&record, sizeof(SceneEntityRecord));
    if (!ok)
    {
        return false;
    }

    // Sleep sections: present ones must be arrays (their entries are checked leniently when seeded).
    const cJSON *pairs = SceneJson_Item(world_json, "sleep_pairs");
    const cJSON *noted = SceneJson_Item(world_json, "noted_gone");
    if ((pairs && !cJSON_IsArray(pairs)) || (noted && !cJSON_IsArray(noted)))
    {
        return SceneLoad_Fail(ctx, "World %d has an invalid sleep section", sid);
    }
    // A 3D world's bodies (registering their sids).
    return SceneBody3dCodec_Validate(ctx, world_json, sid, engine == WORLD_KIND_3D);
}

//----------------------------------------------------------------------------------
// Loading: creation
//----------------------------------------------------------------------------------

// Apply the fields shared by the root and nested worlds: flags, mode and container friction and restitution.
static void SceneWorld_ApplyCommon(SceneLoadCtx *ctx, const cJSON *world_json, World *world)
{
    int unknown = 0;
    unsigned flags = (unsigned)world->flags;
    SceneJson_Flags(world_json, "flags", SceneFlag_World, flags, &flags, &unknown);
    world->flags = (WorldFlags)flags;
    if (unknown > 0)
    {
        SceneLoad_Warn(ctx, "A world has %d unknown flag name(s)", unknown);
    }

    const char *mode_name = SceneJson_String(world_json, "mode");
    WorldMode mode = PAUSED;
    if (mode_name && !WorldMode_FromName(mode_name, &mode))
    {
        SceneLoad_Warn(ctx, "Unknown world mode '%s'; the world is paused", mode_name);
        mode = PAUSED;
    }
    world->mode = mode;

    // Render style: absent means inherit; an unknown name warns and inherits.
    world->style_id = WORLD_STYLE_INHERIT;
    const char *style_name = SceneJson_String(world_json, "style");
    if (style_name && !PostFX_WorldStyleFromName(style_name, &world->style_id))
    {
        SceneLoad_Warn(ctx, "Unknown world style '%s'; the world inherits its style", style_name);
        world->style_id = WORLD_STYLE_INHERIT;
    }
    // Entry rule: absent means open (files saved before the rule existed); an unknown name warns and opens.
    world->entry = WORLD_ENTRY_OPEN;
    const char *entry_name = SceneJson_String(world_json, "entry");
    if (entry_name && !WorldEntry_FromName(entry_name, &world->entry))
    {
        SceneLoad_Warn(ctx, "Unknown world entry rule '%s'; the world is open", entry_name);
        world->entry = WORLD_ENTRY_OPEN;
    }

    const cJSON *container = SceneJson_Item(world_json, "container");
    float restitution = world->grid_space.object.restitution;
    float friction = world->grid_space.object.friction;
    SceneJson_Float(container, "restitution", &restitution, restitution);
    SceneJson_Float(container, "friction", &friction, friction);
    Body2d_ConfigureRestitution(&world->grid_space.object, restitution);
    Body2d_ConfigureFriction(&world->grid_space.object, friction);
}

// Parse a world's "components" and attach them to the world's id. Validation already checked the JSON, so a parse
// failure here only warns. An older file's root "darkness" (0 .. 1, before ambience was a component) becomes an AMBIENCE
// on the root world when the file has none.
static void SceneWorld_AttachComponents(SceneLoadCtx *ctx, const cJSON *world_json, World *world)
{
    SceneComponentSet set;
    if (!SceneComponentCodec_Parse(ctx, SceneJson_Item(world_json, "components"), &set))
    {
        return;
    }
    float legacy_darkness = 0.0f;
    if (!(set.present & (1u << ENTITY_COMPONENT_AMBIENCE)) && SceneJson_Float(world_json, "darkness", &legacy_darkness, 0.0f) &&
        legacy_darkness > 0.0f)
    {
        AmbienceComponentParams params = AmbienceComponent_DefaultParams();
        params.darkness = fminf(legacy_darkness, 1.0f);
        if (AmbienceComponent_Initialise(&set.items[ENTITY_COMPONENT_AMBIENCE].data.ambience, &params))
        {
            set.items[ENTITY_COMPONENT_AMBIENCE].type = ENTITY_COMPONENT_AMBIENCE;
            set.present |= 1u << ENTITY_COMPONENT_AMBIENCE;
        }
    }
    SceneComponentCodec_Attach(ctx, world->grid_space.object.id, &set);
}

// Apply the saved root world onto the freshly reset root: flags, mode, colours, grid extents, components and cells. The
// root's frame stays the identity universe frame created by Universe_Init.
void SceneWorldCodec_ApplyRoot(SceneLoadCtx *ctx, const cJSON *world_json, World *root)
{
    Frame2d frame = {0};
    Vector2d grid_origin = {0};
    int columns = 0, rows = 0;
    SceneWorld_ReadGeometry(world_json, &frame, &grid_origin, &columns, &rows);
    Universe_SetWorldExtents(root, grid_origin, frame.local_min, frame.local_max);

    root->gravity = 0.0f;
    SceneJson_Float(world_json, "gravity", &root->gravity, 0.0f);
    // Height gravity: absent in older files, which fell at the old fixed value.
    root->height_gravity = BODY2D_HEIGHT_GRAVITY;
    SceneJson_Float(world_json, "height_gravity", &root->height_gravity, BODY2D_HEIGHT_GRAVITY);

    SceneJson_Colour(world_json, "fill", &root->grid_space.colour_fill, root->grid_space.colour_fill);
    SceneJson_Colour(world_json, "line", &root->grid_space.colour_line, root->grid_space.colour_line);
    SceneWorld_ApplyCommon(ctx, world_json, root);
    // The root keeps its id across loads, so the previous scene's world components are removed before the file's
    // are attached (the WORLD tag stays).
    for (int type = 1; type <= ENTITY_COMPONENT_MAX; type++)
    {
        if (type != ENTITY_COMPONENT_WORLD)
        {
            EntityRegistry_RemoveComponent(root->grid_space.object.id, (EntityComponentType)type);
        }
    }
    SceneWorld_AttachComponents(ctx, world_json, root);

    const Space2d *space = &root->grid_space.space;
    SceneWorld_ParseCells(ctx, SceneJson_Item(world_json, "cells"), (size_t)space->columns * (size_t)space->rows,
                          &root->grid_space.space);
}

// Create a nested world from its saved frame, grid and cells (no entities yet). The parent link is left at the
// root: the loader patches it once every world exists, because a hosted parent may appear later in the file.
bool SceneWorldCodec_Create(SceneLoadCtx *ctx, const cJSON *world_json, World **out_world)
{
    Frame2d frame = {0};
    Vector2d grid_origin = {0};
    int columns = 0, rows = 0;
    float gravity = 0.0f;
    ColourRgba fill = {0}, line = {0};
    if (!SceneWorld_ReadGeometry(world_json, &frame, &grid_origin, &columns, &rows) ||
        !SceneJson_Float(world_json, "gravity", &gravity, 0.0f) || !SceneJson_Colour(world_json, "fill", &fill, fill) ||
        !SceneJson_Colour(world_json, "line", &line, line))
    {
        return SceneLoad_Fail(ctx, "A world's saved geometry could not be read");
    }

    // NewGridSpace2d allocates the cell buffer and the world body; then every saved frame value replaces its defaults.
    GridSpace2d space_grid = NewGridSpace2d(frame.origin_in_parent, (Vector2d){(float)columns, (float)rows},
                                            frame.basis, fill, line);
    space_grid.space.frame = frame;
    space_grid.space.grid_origin = grid_origin;
    // Same body set-up as Universe_CreateWorld.
    space_grid.object.id = INVALID_ENTITY_ID;
    space_grid.object.constraints = ENTITY_CONSTRAINT_NONE;
    space_grid.object.status_flags = ENTITY_STATUS_FLAG_ALIVE;
    space_grid.object.collision_role_mask = ENTITY_DEFAULT_COLLISION_ROLE_MASK;
    space_grid.object.roles = ENTITY_ROLE_WALL;

    if (!SceneWorld_ParseCells(ctx, SceneJson_Item(world_json, "cells"), (size_t)columns * (size_t)rows,
                               &space_grid.space))
    {
        ClearDArray(&space_grid.space.cells);
        ClearLArray(&space_grid.object.surface.surface_vectors);
        return false;
    }

    // The engine of the world, fixed at creation (an unknown or absent name reads as 2D): it decides the container.
    WorldKind engine = WORLD_KIND_2D;
    WorldKind_FromName(SceneJson_String(world_json, "engine"), &engine);
    World *world = NULL;
    if (Universe_CreateWorldRaw(&G_Universe, engine, &space_grid, gravity, INVALID_ENTITY_ID, &world) == INVALID_ENTITY_ID)
    {
        ClearDArray(&space_grid.space.cells);
        ClearLArray(&space_grid.object.surface.surface_vectors);
        return SceneLoad_Fail(ctx, "A world could not be created");
    }
    // Height gravity: absent in older files, which fell at the old fixed value (validated with the other fields).
    world->height_gravity = BODY2D_HEIGHT_GRAVITY;
    SceneJson_Float(world_json, "height_gravity", &world->height_gravity, BODY2D_HEIGHT_GRAVITY);
    SceneWorld_ApplyCommon(ctx, world_json, world);
    SceneWorld_AttachComponents(ctx, world_json, world); // The world's own components (AMBIENCE, SUN ...)
    // A 3D world's bodies are built with the entities (SceneBody3dCodec_Build). Its vertical placement is validated
    // with the other fields; only a 3D world has one.
    World3d *created_3d = World_As3d(world);
    if (created_3d)
    {
        float z_origin = WORLD3D_ORIGIN_Z_DEFAULT;
        float z_scale = WORLD3D_SCALE_Z_DEFAULT;
        SceneJson_Float(world_json, "z_origin", &z_origin, WORLD3D_ORIGIN_Z_DEFAULT);
        SceneJson_Float(world_json, "z_scale", &z_scale, WORLD3D_SCALE_Z_DEFAULT);
        World3d_SetOriginZ(created_3d, z_origin);
        World3d_SetScaleZ(created_3d, z_scale);
        // Its x gravity (validated above; an older file has none, so 0), applied like the placement.
        float gravity_x = WORLD3D_GRAVITY_X_DEFAULT;
        SceneJson_Float(world_json, "gravity_x", &gravity_x, WORLD3D_GRAVITY_X_DEFAULT);
        World3d_SetGravityX(created_3d, gravity_x);
        // Its z resolution (validated with the grid; an older file has none, so the default).
        int layers = WORLD3D_LAYERS_DEFAULT;
        SceneJson_Int(SceneJson_Item(world_json, "grid"), "layers", &layers, WORLD3D_LAYERS_DEFAULT, 1, WORLD3D_LAYERS_MAX);
        World3d_SetLayers(created_3d, layers);
        // Its volume, made at the loaded size, then its own cells above the floor (validated above).
        World3d_SyncVolume(created_3d);
        SceneWorld_ParseVolume(ctx, SceneJson_Item(world_json, "volume"), world->grid_space.space.columns,
                               world->grid_space.space.rows, created_3d->layers, World3d_Volume(created_3d));
        SceneWorld_ApplySpills(ctx, SceneJson_Item(world_json, "spills"), created_3d); // Its spilt liquid, in that volume
    }
    *out_world = world;
    return true;
}
