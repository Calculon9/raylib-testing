/**********************************************************************************************
*
WORLD 3D VOLUME (implementation)
*
A 3D world's cells as a volume (world/world3d.h, THE WORLD AROUND THE BODIES): a matter grid of one cell per world-local
unit, columns x rows x layers, whose cell (0, 0, 0) sits at the 2D grid's corner on the floor. It is static and never
broken, so it is made with its own limit (MatterGrid_CreateWithLimit) and none of the whole-grid passes run on it; its
collision boxes, drawing quads and ray walk are the matter grid's own, built per chunk.
*
LAYER 0 IS THE 2D GRID. The floor layer mirrors the 2D grid's cells: a present cell whose flags hold CELL_FLAG_SOLID is
a volume cell of material tile type + 1 (World3d_MaterialOfTile), every other cell is empty. So the 2D cell tools, the
CELL view and saving keep working on a 3D world as they do on a 2D one, with one source of truth for that layer. The
layers above are the volume's own. Absent cells are never volume cells: they are outside the world, a wall of unlimited
height along the footprint (World3d_IsFootprintWall).
*
FOLLOWING THE GRID. World3d_SyncVolume brings the volume up to date: when the grid's size or corner or the world's layers
change, the volume is made again at the new size with the cells above layer 0 carried over by lattice position; when
the grid's cells change (Space2d.revision), layer 0 is mirrored again. It is cheap when nothing changed (a size and
revision compare), so it runs once a frame for every 3D world and at the start of every World3d_Update.
*
**********************************************************************************************/
#include "world/world3d_internal.h"

// The most cells a world volume may hold: the largest grid (MAX_WORLD_GRID_DIMENSION a side) WORLD3D_LAYERS_MAX tall. Its
// memory is its chunk records (32 x 32 x 32 at most) and the chunks that hold matter, not the box.
#define WORLD3D_VOLUME_MAX_CELLS \
    ((long long)MAX_WORLD_GRID_DIMENSION * (long long)MAX_WORLD_GRID_DIMENSION * (long long)WORLD3D_LAYERS_MAX)

int World3d_MaterialOfTile(int tile_type)
{
    return ClampInt(tile_type + 1, 1, MATTER_GRID_MAX_MATERIAL);
}

int World3d_TileOfMaterial(int material)
{
    return (material >= 1) ? material - 1 : 0;
}

bool World3d_IsFootprintWall(const Space2d *space, int col, int row)
{
    if (col < 0 || row < 0 || col >= space->columns || row >= space->rows)
    {
        return true;
    }
    return !Cell_IsPresent(space, (row * space->columns) + col);
}

// The volume material of 2D cell (col, row): its tile's material when it is present and solid, else empty.
static int Layer0Material(const Space2d *space, int col, int row)
{
    const int index = (row * space->columns) + col;
    if (!Cell_IsPresent(space, index))
    {
        return MATTER_NO_MATERIAL;
    }
    const Cell *cell = (const Cell *)((const char *)space->cells.items + ((size_t)index * space->cells.elem_bytes));
    return (cell->flags & CELL_FLAG_SOLID) ? World3d_MaterialOfTile(cell->tile_type) : MATTER_NO_MATERIAL;
}

// Mirror the 2D grid's cells into layer 0 of `grid` (sized to the grid). False when a chunk cannot get its memory.
static bool MirrorLayer0(MatterGrid *grid, const Space2d *space)
{
    bool ok = true;
    for (int row = 0; row < space->rows && row < grid->dim_y; row++)
    {
        for (int col = 0; col < space->columns && col < grid->dim_x; col++)
        {
            ok = MatterGrid_SetMaterial(grid, col, row, 0, Layer0Material(space, col, row)) && ok;
        }
    }
    return ok;
}

// Copy the cells above layer 0 of `from` into `to`, each to the same lattice position: `shift` is from's cell (0, 0)
// in to's cells (the corner moved by whole cells when the grid grew on its low side). Cells that fall outside `to` are
// lost (the grid was trimmed or the layers lowered). Empty chunks are skipped.
static void CarryUpperLayers(MatterGrid *to, const MatterGrid *from, int shift_x, int shift_y)
{
    for (int c = 0; c < MatterGrid_ChunkCount(from); c++)
    {
        if (from->chunks[c].count == 0)
        {
            continue;
        }
        int first[3];
        MatterGrid_ChunkFirstCell(from, c, first);
        for (int z = (first[2] > 1 ? first[2] : 1); z < first[2] + MATTER_CHUNK_EDGE && z < from->dim_z && z < to->dim_z; z++)
        {
            for (int y = first[1]; y < first[1] + MATTER_CHUNK_EDGE && y < from->dim_y; y++)
            {
                for (int x = first[0]; x < first[0] + MATTER_CHUNK_EDGE && x < from->dim_x; x++)
                {
                    const int material = MatterGrid_MaterialAt(from, x, y, z);
                    const int tx = x + shift_x, ty = y + shift_y;
                    if (material != MATTER_NO_MATERIAL && tx >= 0 && ty >= 0 && tx < to->dim_x && ty < to->dim_y)
                    {
                        MatterGrid_SetMaterial(to, tx, ty, z, material);
                    }
                }
            }
        }
    }
}

void World3d_SyncVolume(World3d *world)
{
    if (!world)
    {
        return;
    }
    Space2d *space = &world->base.grid_space.space;
    if (space->columns <= 0 || space->rows <= 0 || !space->cells.items)
    {
        return;
    }
    const int layers = World3d_ClampLayers(world->layers);
    const Vector3d corner = {space->grid_origin.x, space->grid_origin.y, 0.0f};
    MatterGrid *grid = MatterGrid_Get(world->volume);
    const bool sized = grid && grid->dim_x == space->columns && grid->dim_y == space->rows && grid->dim_z == layers &&
                       grid->origin.x == corner.x && grid->origin.y == corner.y;
    if (sized)
    {
        if (world->volume_cells_revision != space->revision)
        {
            world->volume_cells_revision = space->revision;
            MirrorLayer0(grid, space);
        }
        return;
    }
    // Made again at the new size, keeping the layers above the floor where they were.
    const MatterGridId made = MatterGrid_CreateWithLimit(space->columns, space->rows, layers, 1.0f, corner,
                                                         WORLD3D_VOLUME_MAX_CELLS);
    MatterGrid *fresh = MatterGrid_Get(made);
    if (!fresh)
    {
        LOG_WARN("WORLD3D: no memory for the world's volume (%d x %d x %d); its blocks are missing\n", space->columns,
                 space->rows, layers);
        return;
    }
    if (grid)
    {
        CarryUpperLayers(fresh, grid, (int)lroundf(grid->origin.x - corner.x), (int)lroundf(grid->origin.y - corner.y));
        MatterGrid_Release(world->volume);
    }
    MirrorLayer0(fresh, space);
    world->volume = made;
    world->volume_cells_revision = space->revision;
}

MatterGrid *World3d_Volume(const World3d *world)
{
    return world ? MatterGrid_Get(world->volume) : NULL;
}

float World3d_VolumeTop(const World3d *world)
{
    const MatterGrid *grid = World3d_Volume(world);
    if (!grid)
    {
        return 0.0f;
    }
    // The highest layer holding matter, found from the top down: a chunk layer at a time, then cell by cell inside it.
    for (int cz = grid->chunks_z - 1; cz >= 0; cz--)
    {
        int top = -1;
        for (int cy = 0; cy < grid->chunks_y; cy++)
        {
            for (int cx = 0; cx < grid->chunks_x; cx++)
            {
                const MatterChunk *chunk = &grid->chunks[((cz * grid->chunks_y) + cy) * grid->chunks_x + cx];
                if (chunk->count == 0)
                {
                    continue;
                }
                int first[3];
                MatterGrid_ChunkFirstCell(grid, ((cz * grid->chunks_y) + cy) * grid->chunks_x + cx, first);
                const int z_end = (first[2] + MATTER_CHUNK_EDGE < grid->dim_z) ? first[2] + MATTER_CHUNK_EDGE : grid->dim_z;
                for (int z = z_end - 1; z > top; z--)
                {
                    bool any = !chunk->cells; // A UNIFORM chunk holds matter in every layer
                    for (int y = first[1]; !any && y < first[1] + MATTER_CHUNK_EDGE && y < grid->dim_y; y++)
                    {
                        for (int x = first[0]; !any && x < first[0] + MATTER_CHUNK_EDGE && x < grid->dim_x; x++)
                        {
                            any = MatterGrid_CellAt(grid, x, y, z);
                        }
                    }
                    if (any)
                    {
                        top = z;
                        break;
                    }
                }
            }
        }
        if (top >= 0)
        {
            return (float)(top + 1) * grid->cell_size;
        }
    }
    return 0.0f;
}

void World3d_ReleaseVolume(World3d *world)
{
    if (world && world->volume != MATTER_NO_GRID)
    {
        MatterGrid_Release(world->volume);
        world->volume = MATTER_NO_GRID;
    }
}
