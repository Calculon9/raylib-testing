/**********************************************************************************************
*
MATTER COMPONENT MODULE (implementation)
*
**********************************************************************************************/
#include "entities/matter.h"
#include "entities/entity_registry.h" // EntityRegistry_GetMatter

#include <math.h> // isfinite

MatterLook MatterLook_Default(void)
{
    return (MatterLook){.texture_id = INVALID_TEXTURE_ID, .colour = {0, 0, 0, 0}, .variety = 0.0f};
}

bool MatterLook_IsValid(const MatterLook *look)
{
    return look && isfinite(look->variety) && look->variety >= 0.0f && look->variety <= MATTER_MAX_VARIETY;
}

MatterPalette MatterPalette_Single(Substance substance)
{
    MatterPalette palette = {.count = 1};
    for (int i = 0; i < MATTER_MAX_MATERIALS; i++)
    {
        palette.entries[i] = substance; // Unused entries hold a valid substance and look too
        palette.looks[i] = MatterLook_Default();
    }
    return palette;
}

const Substance *MatterPalette_Substance(const MatterPalette *palette, int material)
{
    return (material >= 1 && material <= palette->count) ? &palette->entries[material - 1] : &palette->entries[0];
}

const MatterLook *MatterPalette_Look(const MatterPalette *palette, int material)
{
    return (material >= 1 && material <= palette->count) ? &palette->looks[material - 1] : &palette->looks[0];
}

bool MatterPalette_IsValid(const MatterPalette *palette)
{
    if (!palette || palette->count < 1 || palette->count > MATTER_MAX_MATERIALS)
    {
        return false;
    }
    for (int i = 0; i < palette->count; i++)
    {
        if (!Substance_IsValid(&palette->entries[i]) || !MatterLook_IsValid(&palette->looks[i]))
        {
            return false;
        }
    }
    return true;
}

// Running sums for the mass properties, in double precision. The inertia is accumulated about the grid's origin and
// moved to the centre of mass at the end (parallel axis theorem).
typedef struct MassSums
{
    double mass, volume;
    double first[3];     // Sum of mass * centre
    double inertia[3][3]; // Sum of (own inertia + mass * (|c|^2 E - c c^T)), about the origin
} MassSums;

// Add a solid box of `mass` and `volume` centred at `c` with edges `size` (x, y, z) to the sums. A box's own inertia
// about its centre is mass / 12 * (b^2 + c^2) about x, and likewise about y and z.
static void AddBox(MassSums *sums, double mass, double volume, const double c[3], const double size[3])
{
    const double own[3] = {mass / 12.0 * ((size[1] * size[1]) + (size[2] * size[2])),
                           mass / 12.0 * ((size[0] * size[0]) + (size[2] * size[2])),
                           mass / 12.0 * ((size[0] * size[0]) + (size[1] * size[1]))};
    const double square = (c[0] * c[0]) + (c[1] * c[1]) + (c[2] * c[2]);
    sums->mass += mass;
    sums->volume += volume;
    for (int i = 0; i < 3; i++)
    {
        sums->first[i] += mass * c[i];
        for (int j = 0; j < 3; j++)
        {
            sums->inertia[i][j] += mass * (((i == j) ? square : 0.0) - (c[i] * c[j])) + ((i == j) ? own[i] : 0.0);
        }
    }
}

bool Matter_MassProperties(const MatterGrid *grid, const MatterPalette *palette, MatterMass *out)
{
    if (!grid || !palette || !out || grid->solid_count <= 0)
    {
        return false;
    }
    const double s = grid->cell_size;
    const double cell_volume = s * s * s;
    const double origin[3] = {grid->origin.x, grid->origin.y, grid->origin.z};
    MassSums sums = {0};
    for (int c = 0; c < MatterGrid_ChunkCount(grid); c++)
    {
        const MatterChunk *chunk = &grid->chunks[c];
        if (chunk->count == 0)
        {
            continue;
        }
        // The chunk's cells inside the grid: lo .. hi - 1 on each axis.
        const int cx = c % grid->chunks_x, cy = (c / grid->chunks_x) % grid->chunks_y,
                  cz = c / (grid->chunks_x * grid->chunks_y);
        const int chunk_index[3] = {cx, cy, cz};
        const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
        int lo[3], hi[3];
        for (int a = 0; a < 3; a++)
        {
            lo[a] = chunk_index[a] << MATTER_CHUNK_SHIFT;
            hi[a] = (lo[a] + MATTER_CHUNK_EDGE < dims[a]) ? lo[a] + MATTER_CHUNK_EDGE : dims[a];
        }
        if (!chunk->cells)
        {
            // UNIFORM: one box of its material.
            const double density = MatterPalette_Substance(palette, chunk->material)->density;
            double centre[3], size[3];
            for (int a = 0; a < 3; a++)
            {
                size[a] = (double)(hi[a] - lo[a]) * s;
                centre[a] = origin[a] + ((double)lo[a] * s) + (0.5 * size[a]);
            }
            const double volume = (double)chunk->count * cell_volume;
            AddBox(&sums, density * volume, volume, centre, size);
            continue;
        }
        // MIXED: each matter cell is a small cube of its own material.
        const double size[3] = {s, s, s};
        for (int z = lo[2]; z < hi[2]; z++)
        {
            for (int y = lo[1]; y < hi[1]; y++)
            {
                for (int x = lo[0]; x < hi[0]; x++)
                {
                    const int material = MatterGrid_MaterialAt(grid, x, y, z);
                    if (material == MATTER_NO_MATERIAL)
                    {
                        continue;
                    }
                    const double centre[3] = {origin[0] + (((double)x + 0.5) * s), origin[1] + (((double)y + 0.5) * s),
                                              origin[2] + (((double)z + 0.5) * s)};
                    const double density = MatterPalette_Substance(palette, material)->density;
                    AddBox(&sums, density * cell_volume, cell_volume, centre, size);
                }
            }
        }
    }
    if (!(sums.mass > 0.0))
    {
        return false;
    }
    // The centre of mass, and the inertia moved there: I_centre = I_origin - M (|c|^2 E - c c^T).
    const double centre[3] = {sums.first[0] / sums.mass, sums.first[1] / sums.mass, sums.first[2] / sums.mass};
    const double square = (centre[0] * centre[0]) + (centre[1] * centre[1]) + (centre[2] * centre[2]);
    double inertia[3][3];
    for (int i = 0; i < 3; i++)
    {
        for (int j = 0; j < 3; j++)
        {
            inertia[i][j] = sums.inertia[i][j] - (sums.mass * (((i == j) ? square : 0.0) - (centre[i] * centre[j])));
        }
    }
    out->mass = (float)sums.mass;
    out->volume = (float)sums.volume;
    out->centre = (Vector3d){(float)centre[0], (float)centre[1], (float)centre[2]};
    // Basis3d holds columns; the tensor is symmetric, so column j is row j.
    out->inertia = (Basis3d){{(float)inertia[0][0], (float)inertia[1][0], (float)inertia[2][0]},
                             {(float)inertia[0][1], (float)inertia[1][1], (float)inertia[2][1]},
                             {(float)inertia[0][2], (float)inertia[1][2], (float)inertia[2][2]}};
    return true;
}

bool MatterComponent_IsValid(const MatterComponent *component)
{
    return component && MatterGrid_Get(component->grid) != NULL && MatterPalette_IsValid(&component->palette);
}
bool Matter_IsMatter(EntityId id)
{
    return id != INVALID_ENTITY_ID && EntityRegistry_GetMatter(id) != NULL;
}
MatterGrid *Matter_GridOf(EntityId id)
{
    const MatterComponent *matter = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(id) : NULL;
    return matter ? MatterGrid_Get(matter->grid) : NULL;
}
MatterComponent MatterComponent_ForGrid(MatterGridId id, const MatterGrid *grid, float mass, const Substance *base)
{
    // The substance (material 1): base or the default, with the density that keeps the mass.
    Substance substance = base ? *base : Substance_Default();
    if (grid->solid_count > 0 && mass > 0.0f)
    {
        substance.density = mass / ((float)grid->solid_count * grid->cell_size * grid->cell_size * grid->cell_size);
    }
    return (MatterComponent){.grid = id, .palette = MatterPalette_Single(substance)};
}
