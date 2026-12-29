#include <math.h>
#include "world/fluid_spill.h"
#include "entities/fluid_catalogue.h" // FluidCatalogue_Get (a fluid's viscosity sets how fast it spreads)
#include "math/helpers.h"  // ClampInt
#include "memory/cmemory.h"
#include "physics/matter_grid.h" // The volume's cells, and its chunk layout (MatterChunk_Place)
#include "world/world3d.h"

#define SPILL_MOVE_MIN 1.0e-5f   // A smaller move than this is no move (so a levelled puddle goes to sleep)
#define SPILL_VISCOSITY_DRAG 10.0f // Spread share 1 / (1 + drag * viscosity): water 0.99, oil 0.5
#define SPILL_SIDES 4

// One chunk's liquid: a fill and a fluid type per cell, in the matter grid's cell order within a chunk.
typedef struct FluidSpillChunk
{
    float fill[MATTER_CHUNK_CELLS];          // 0 .. 1 of the cell (more for a moment when fed faster than it drains)
    unsigned char type[MATTER_CHUNK_CELLS];  // The fluid's catalogue index, while the fill is above 0
    int wet;                                 // Cells with a fill above 0 (0: the chunk is freed)
    bool awake;                              // Something moved in it at the last tick, or liquid came into it
} FluidSpillChunk;

struct FluidSpillStore
{
    int dim_x, dim_y, dim_z;          // The volume's cells it was made for
    int chunks_x, chunks_y, chunks_z;
    Vector3d origin;                  // The volume's origin it was made for
    FluidSpillChunk **chunks;         // chunks_x * chunks_y * chunks_z, NULL where there is no liquid
    unsigned int volume_revision;     // The volume's revision at the last tick (a change wakes every chunk)
    float accumulator;                // Time owed to ticks
    unsigned int tick;                // Ticks run (turns the order the sides are visited in)
};

// The side neighbours, in the order a tick starts from (turned each tick so no side is favoured).
static const int s_sides[SPILL_SIDES][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};

// The chunk index of cell (x, y, z) (in range).
static int ChunkIndex(const FluidSpillStore *s, int x, int y, int z)
{
    return ((z >> MATTER_CHUNK_SHIFT) * s->chunks_y + (y >> MATTER_CHUNK_SHIFT)) * s->chunks_x + (x >> MATTER_CHUNK_SHIFT);
}

// Whether cell (x, y, z) holds liquid back: beyond the volume, solid, or outside the world's footprint.
static bool IsWall(const World3d *world, const MatterGrid *volume, int x, int y, int z)
{
    return x < 0 || y < 0 || z < 0 || x >= volume->dim_x || y >= volume->dim_y || z >= volume->dim_z ||
           MatterGrid_IsSolid(volume, x, y, z) || World3d_IsFootprintWall(&world->base.grid_space.space, x, y);
}

// The chunk of cell (x, y, z), made (empty) when `create` is set. NULL when it has no liquid and `create` is not set,
// or without memory.
static FluidSpillChunk *ChunkOf(FluidSpillStore *s, int x, int y, int z, bool create)
{
    FluidSpillChunk **slot = &s->chunks[ChunkIndex(s, x, y, z)];
    if (!*slot && create)
    {
        *slot = (FluidSpillChunk *)TryAllocateBytes(sizeof(FluidSpillChunk));
        if (*slot)
        {
            MemorySet(*slot, 0, sizeof(FluidSpillChunk));
        }
    }
    return *slot;
}

// Free the store and its chunks.
static void Store_Free(FluidSpillStore *s)
{
    const int count = s->chunks_x * s->chunks_y * s->chunks_z;
    for (int i = 0; i < count; i++)
    {
        if (s->chunks[i])
        {
            Deallocate((void **)&s->chunks[i], sizeof(FluidSpillChunk));
        }
    }
    Deallocate((void **)&s->chunks, (size_t)count * sizeof(FluidSpillChunk *));
    Deallocate((void **)&s, sizeof(FluidSpillStore));
}

// An empty store for `volume`'s cells. NULL without memory.
static FluidSpillStore *Store_Make(const MatterGrid *volume)
{
    FluidSpillStore *s = (FluidSpillStore *)TryAllocateBytes(sizeof(FluidSpillStore));
    if (!s)
    {
        return NULL;
    }
    MemorySet(s, 0, sizeof *s);
    s->dim_x = volume->dim_x;
    s->dim_y = volume->dim_y;
    s->dim_z = volume->dim_z;
    s->chunks_x = volume->chunks_x;
    s->chunks_y = volume->chunks_y;
    s->chunks_z = volume->chunks_z;
    s->origin = volume->origin;
    s->volume_revision = volume->revision;
    const size_t bytes = (size_t)(s->chunks_x * s->chunks_y * s->chunks_z) * sizeof(FluidSpillChunk *);
    s->chunks = (FluidSpillChunk **)TryAllocateBytes(bytes);
    if (!s->chunks)
    {
        Deallocate((void **)&s, sizeof(FluidSpillStore));
        return NULL;
    }
    MemorySet(s->chunks, 0, bytes);
    return s;
}

// Add `amount` of fluid `type` to cell (x, y, z) (in range), waking its chunk. A dry cell takes the type; a wet one keeps
// its own. Returns false without memory.
static bool AddToCell(FluidSpillStore *s, int x, int y, int z, int type, float amount)
{
    FluidSpillChunk *chunk = ChunkOf(s, x, y, z, true);
    if (!chunk)
    {
        return false;
    }
    const int place = MatterChunk_Place(x, y, z);
    if (chunk->fill[place] <= 0.0f)
    {
        chunk->type[place] = (unsigned char)type;
        chunk->wet++;
    }
    chunk->fill[place] += amount;
    chunk->awake = true;
    return true;
}

// The store of `world`, following its volume: made when `create` is set, and made again (its liquid kept where it is in
// the world) when the volume has been made again at another size or place. NULL without a volume or memory.
static FluidSpillStore *Store_For(World3d *world, bool create)
{
    const MatterGrid *volume = World3d_Volume(world);
    FluidSpillStore *old = world->spills;
    if (!volume)
    {
        return NULL;
    }
    const bool same = old && old->dim_x == volume->dim_x && old->dim_y == volume->dim_y && old->dim_z == volume->dim_z &&
                      old->origin.x == volume->origin.x && old->origin.y == volume->origin.y &&
                      old->origin.z == volume->origin.z;
    if (same || (!old && !create))
    {
        return old;
    }
    FluidSpillStore *made = Store_Make(volume);
    if (!made)
    {
        return NULL; // Without memory: no spills until a later call can make the store
    }
    if (old)
    {
        // Each wet cell into the new store's cell at the same place (cells are a unit, so the shift is whole cells).
        const int dx = (int)lroundf(old->origin.x - volume->origin.x), dy = (int)lroundf(old->origin.y - volume->origin.y),
                  dz = (int)lroundf(old->origin.z - volume->origin.z);
        for (int z = 0; z < old->dim_z; z++)
        {
            for (int y = 0; y < old->dim_y; y++)
            {
                for (int x = 0; x < old->dim_x; x++)
                {
                    const FluidSpillChunk *chunk = old->chunks[ChunkIndex(old, x, y, z)];
                    const int place = MatterChunk_Place(x, y, z);
                    const int nx = x + dx, ny = y + dy, nz = z + dz;
                    if (chunk && chunk->fill[place] > 0.0f && nx >= 0 && ny >= 0 && nz >= 0 && nx < made->dim_x &&
                        ny < made->dim_y && nz < made->dim_z)
                    {
                        AddToCell(made, nx, ny, nz, chunk->type[place], chunk->fill[place]);
                    }
                }
            }
        }
        Store_Free(old);
    }
    world->spills = made;
    return made;
}

void FluidSpill_Add(World3d *world, Vector3d point, int fluid_type, float volume)
{
    FluidSpillStore *s = (world && volume > 0.0f && fluid_type >= 0) ? Store_For(world, true) : NULL;
    const MatterGrid *grid = s ? World3d_Volume(world) : NULL;
    if (!grid)
    {
        return;
    }
    // The cell holding the point, clamped into the volume (one cell is one unit).
    const int x = ClampInt((int)floorf(point.x - grid->origin.x), 0, grid->dim_x - 1);
    const int y = ClampInt((int)floorf(point.y - grid->origin.y), 0, grid->dim_y - 1);
    const int z = ClampInt((int)floorf(point.z - grid->origin.z), 0, grid->dim_z - 1);
    if (!IsWall(world, grid, x, y, z))
    {
        AddToCell(s, x, y, z, fluid_type, volume);
    }
}

// Move `amount` from cell `from` (its chunk and place) to cell (x, y, z), waking both chunks.
static void Move(FluidSpillStore *s, FluidSpillChunk *from, int from_place, int x, int y, int z, float amount)
{
    if (!AddToCell(s, x, y, z, from->type[from_place], amount))
    {
        return;
    }
    from->fill[from_place] -= amount;
    if (from->fill[from_place] <= 0.0f)
    {
        from->fill[from_place] = 0.0f;
        from->wet--;
    }
    from->awake = true;
}

// One tick of the chunk at (cx, cy, cz): its cells' liquid falls, overflows and spreads (see the module comment).
static void StepChunk(World3d *world, FluidSpillStore *s, const MatterGrid *volume, FluidSpillChunk *chunk, int cx,
                      int cy, int cz)
{
    const int x0 = cx << MATTER_CHUNK_SHIFT, y0 = cy << MATTER_CHUNK_SHIFT, z0 = cz << MATTER_CHUNK_SHIFT;
    const int x1 = (x0 + MATTER_CHUNK_EDGE < s->dim_x) ? x0 + MATTER_CHUNK_EDGE : s->dim_x;
    const int y1 = (y0 + MATTER_CHUNK_EDGE < s->dim_y) ? y0 + MATTER_CHUNK_EDGE : s->dim_y;
    const int z1 = (z0 + MATTER_CHUNK_EDGE < s->dim_z) ? z0 + MATTER_CHUNK_EDGE : s->dim_z;
    for (int z = z0; z < z1 && chunk->wet > 0; z++)
    {
        for (int y = y0; y < y1; y++)
        {
            for (int x = x0; x < x1; x++)
            {
                const int place = MatterChunk_Place(x, y, z);
                if (chunk->fill[place] <= 0.0f)
                {
                    continue;
                }
                // Fall: into the cell below, as far as it has room.
                if (!IsWall(world, volume, x, y, z - 1))
                {
                    const float below = FluidSpill_Fill(world, x, y, z - 1, NULL);
                    const float amount = fminf(chunk->fill[place], 1.0f - below);
                    if (amount > SPILL_MOVE_MIN)
                    {
                        Move(s, chunk, place, x, y, z - 1, amount);
                    }
                }
                // Overflow: a cell over full pushes the rest up.
                if (chunk->fill[place] > 1.0f && !IsWall(world, volume, x, y, z + 1))
                {
                    Move(s, chunk, place, x, y, z + 1, chunk->fill[place] - 1.0f);
                }
                // Spread: a share of the difference to each lower side neighbour (a fifth each at most, so the cell
                // never gives away more than it keeps).
                const float fill = chunk->fill[place];
                if (fill <= FLUID_SPILL_FILM)
                {
                    continue;
                }
                const FluidType *type = FluidCatalogue_Get(chunk->type[place]);
                const float share = 0.2f / (1.0f + SPILL_VISCOSITY_DRAG * (type ? type->viscosity : 0.0f));
                for (int k = 0; k < SPILL_SIDES; k++)
                {
                    const int side = (int)((k + s->tick) % SPILL_SIDES);
                    const int nx = x + s_sides[side][0], ny = y + s_sides[side][1];
                    if (IsWall(world, volume, nx, ny, z))
                    {
                        continue;
                    }
                    const float amount = (fill - FluidSpill_Fill(world, nx, ny, z, NULL)) * share;
                    if (amount > SPILL_MOVE_MIN)
                    {
                        Move(s, chunk, place, nx, ny, z, amount);
                    }
                }
            }
        }
    }
}

void FluidSpill_Update(World3d *world, float dt)
{
    FluidSpillStore *s = world ? Store_For(world, false) : NULL;
    const MatterGrid *volume = s ? World3d_Volume(world) : NULL;
    if (!volume || !(dt > 0.0f))
    {
        return;
    }
    // A change of the volume's cells may open or close a way: every chunk takes the next tick.
    const int count = s->chunks_x * s->chunks_y * s->chunks_z;
    if (s->volume_revision != volume->revision)
    {
        s->volume_revision = volume->revision;
        for (int i = 0; i < count; i++)
        {
            if (s->chunks[i])
            {
                s->chunks[i]->awake = true;
            }
        }
    }
    s->accumulator = fminf(s->accumulator + dt, 4.0f * FLUID_SPILL_TICK); // A slow frame drops ticks rather than piling up
    while (s->accumulator >= FLUID_SPILL_TICK)
    {
        s->accumulator -= FLUID_SPILL_TICK;
        s->tick++;
        // Chunks low to high (z is the slowest index), each going to sleep unless one of its cells moves.
        for (int i = 0; i < count; i++)
        {
            FluidSpillChunk *chunk = s->chunks[i];
            if (!chunk || !chunk->awake)
            {
                continue;
            }
            chunk->awake = false;
            StepChunk(world, s, volume, chunk, i % s->chunks_x, (i / s->chunks_x) % s->chunks_y,
                      i / (s->chunks_x * s->chunks_y));
        }
        for (int i = 0; i < count; i++)
        {
            if (s->chunks[i] && s->chunks[i]->wet <= 0)
            {
                Deallocate((void **)&s->chunks[i], sizeof(FluidSpillChunk)); // Dry: freed
            }
        }
    }
}

float FluidSpill_Fill(const World3d *world, int x, int y, int z, int *out_fluid_type)
{
    const FluidSpillStore *s = world ? world->spills : NULL;
    if (!s || x < 0 || y < 0 || z < 0 || x >= s->dim_x || y >= s->dim_y || z >= s->dim_z)
    {
        return 0.0f;
    }
    const FluidSpillChunk *chunk = s->chunks[ChunkIndex(s, x, y, z)];
    const int place = MatterChunk_Place(x, y, z);
    if (!chunk || chunk->fill[place] <= 0.0f)
    {
        return 0.0f;
    }
    if (out_fluid_type)
    {
        *out_fluid_type = chunk->type[place];
    }
    return chunk->fill[place];
}

void FluidSpill_ForEachWet(const World3d *world, void (*visit)(void *context, int x, int y, int z, float fill, int fluid_type),
                           void *context)
{
    const FluidSpillStore *s = world ? world->spills : NULL;
    if (!s || !visit)
    {
        return;
    }
    for (int i = 0; i < s->chunks_x * s->chunks_y * s->chunks_z; i++)
    {
        const FluidSpillChunk *chunk = s->chunks[i];
        if (!chunk)
        {
            continue;
        }
        const int x0 = (i % s->chunks_x) << MATTER_CHUNK_SHIFT, y0 = ((i / s->chunks_x) % s->chunks_y) << MATTER_CHUNK_SHIFT,
                  z0 = (i / (s->chunks_x * s->chunks_y)) << MATTER_CHUNK_SHIFT;
        for (int place = 0; place < MATTER_CHUNK_CELLS; place++)
        {
            if (chunk->fill[place] > 0.0f)
            {
                // The place back into a cell (x fastest, then y, then z within the chunk).
                visit(context, x0 + (place & MATTER_CHUNK_MASK), y0 + ((place >> MATTER_CHUNK_SHIFT) & MATTER_CHUNK_MASK),
                      z0 + (place >> (2 * MATTER_CHUNK_SHIFT)), chunk->fill[place], chunk->type[place]);
            }
        }
    }
}

FluidSpillSubmersion FluidSpill_Submerged(const World3d *world, Vector3d low, Vector3d high)
{
    FluidSpillSubmersion out = {.volume = 0.0f, .centre = VectorScale_3d(VectorSum_3d(low, high), 0.5f), .fluid_type = -1};
    const FluidSpillStore *s = world ? world->spills : NULL;
    if (!s)
    {
        return out;
    }
    // The box in the store's cells (one cell is one unit), clamped to the store.
    const Vector3d a = VectorDiff_3d(low, s->origin), b = VectorDiff_3d(high, s->origin);
    const int x0 = ClampInt((int)floorf(a.x), 0, s->dim_x - 1), x1 = ClampInt((int)floorf(b.x), 0, s->dim_x - 1);
    const int y0 = ClampInt((int)floorf(a.y), 0, s->dim_y - 1), y1 = ClampInt((int)floorf(b.y), 0, s->dim_y - 1);
    const int z0 = ClampInt((int)floorf(a.z), 0, s->dim_z - 1), z1 = ClampInt((int)floorf(b.z), 0, s->dim_z - 1);
    Vector3d moment = ZERO_VECTOR_3D;
    float most = 0.0f;
    for (int z = z0; z <= z1; z++)
    {
        for (int y = y0; y <= y1; y++)
        {
            for (int x = x0; x <= x1; x++)
            {
                int type = -1;
                const float fill = fminf(FluidSpill_Fill(world, x, y, z, &type), 1.0f);
                // The overlap of the box with the cell's liquid: [x, x + 1] x [y, y + 1] x [z, z + fill].
                const float ox = fminf(b.x, (float)x + 1.0f) - fmaxf(a.x, (float)x);
                const float oy = fminf(b.y, (float)y + 1.0f) - fmaxf(a.y, (float)y);
                const float bottom = fmaxf(a.z, (float)z), top = fminf(b.z, (float)z + fill);
                if (fill <= 0.0f || ox <= 0.0f || oy <= 0.0f || top <= bottom)
                {
                    continue;
                }
                const float part = ox * oy * (top - bottom);
                const Vector3d centre = {fmaxf(a.x, (float)x) + 0.5f * ox, fmaxf(a.y, (float)y) + 0.5f * oy,
                                         0.5f * (bottom + top)};
                moment = VectorSum_3d(moment, VectorScale_3d(centre, part));
                out.volume += part;
                if (part > most)
                {
                    most = part;
                    out.fluid_type = type;
                }
            }
        }
    }
    if (out.volume > 0.0f)
    {
        out.centre = VectorSum_3d(VectorScale_3d(moment, 1.0f / out.volume), s->origin);
    }
    return out;
}
// Add one wet cell's fill to the total `context` points to (FluidSpill_Total's visit).
static void AddFill(void *context, int x, int y, int z, float fill, int fluid_type)
{
    (void)x, (void)y, (void)z, (void)fluid_type;
    *(float *)context += fill;
}

float FluidSpill_Total(const World3d *world)
{
    float total = 0.0f;
    FluidSpill_ForEachWet(world, AddFill, &total);
    return total; // Cells are a cubic metre, so the fills sum to m^3
}

void FluidSpill_Release(World3d *world)
{
    if (world && world->spills)
    {
        Store_Free(world->spills);
        world->spills = NULL;
    }
}
