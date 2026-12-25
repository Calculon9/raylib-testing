/**********************************************************************************************
*
MATTER ENTITY MODULE (implementation)
*
**********************************************************************************************/
#include "world/matter_entity.h"

#include <math.h>

#include "common/log.h"
#include "editor/geometry_editor.h"   // GeometryEditor_ReshapeEntityAt (outline, pieces and space map in one step)
#include "entities/entity_registry.h" // The matter component
#include "entities/matter.h"
#include "math/geometry.h"            // ConvexHull_2d, Polygon_AreaCentroid, IsPointInPolygon, MAX_SHAPE_VERTICES
#include "memory/cmemory.h"           // TryAllocateBytes / Deallocate (the trace's scratch)
#include "physics/collider2d.h"
#include "physics/newtonoid.h"
#include "world/universe.h"           // G_Universe: an entity by id and its world
#include "world/world.h"              // AddObjectToWorld, World2d.matter2d
#include "world/matter_break.h"       // MatterBreak_Apply: the break's rules, shared with 3D matter bodies
#include "world/matter_debris.h"      // MatterWorld3d: the world's particles and debris entities
#include "system/command_system.h"    // EnqueueDeleteEntity (an entity broken to nothing)
#include "common/common.h"            // PI

// Directions the hull of ragged matter is taken in (its corners are the matter's extreme corners along each).
#define MATTER_ENTITY_HULL_DIRECTIONS 16
// Share of its kick a 2D debris piece is thrown up at (its upward speed, from its kick across the plane).
#define MATTER_ENTITY_DEBRIS_RISE 0.6f
// Tolerance when a length divided by a cell size is rounded up to whole cells (as matter_grid.c).
#define MATTER_CEIL_TOLERANCE 1e-3f

Newtonoid2d *MatterEntity_Get(EntityId id, struct World2d **out_world)
{
    EntityId world_id = INVALID_ENTITY_ID;
    Newtonoid2d *entity = (id != INVALID_ENTITY_ID) ? Universe_GetEntityByID(&G_Universe, id, &world_id) : NULL;
    World2d *world = entity ? Universe_GetWorldById(&G_Universe, world_id) : NULL;
    if (!world || !EntityRegistry_GetMatter(id))
    {
        return NULL;
    }
    if (out_world)
    {
        *out_world = world;
    }
    return entity;
}

// ---- Shapes from the cells ------------------------------------------------------------------------------------------

// Whether cell (x, y) of a one-deep grid holds matter (false outside it).
static bool Solid(const MatterGrid *grid, int x, int y)
{
    return MatterGrid_IsSolid(grid, x, y, 0);
}

// The lattice corner (x, y) of the grid (corner (0, 0) is cell (0, 0)'s minimum), in the entity's own axes.
static Vector2d Corner(const MatterGrid *grid, int x, int y)
{
    return (Vector2d){grid->origin.x + ((float)x * grid->cell_size), grid->origin.y + ((float)y * grid->cell_size)};
}


// The convex hull of the matter's extreme corners in MATTER_ENTITY_HULL_DIRECTIONS directions (counter-clockwise, at
// most that many corners) into `out`. Only each row's first and last matter cell can hold an extreme corner, so only
// their four corners are tried. Returns the corner count (0 for an empty grid).
static int HullOfCells(const MatterGrid *grid, Vector2d out[MATTER_ENTITY_HULL_DIRECTIONS])
{
    Vector2d support[MATTER_ENTITY_HULL_DIRECTIONS];
    float best[MATTER_ENTITY_HULL_DIRECTIONS];
    Vector2d direction[MATTER_ENTITY_HULL_DIRECTIONS];
    for (int k = 0; k < MATTER_ENTITY_HULL_DIRECTIONS; k++)
    {
        const float angle = (2.0f * PI * (float)k) / (float)MATTER_ENTITY_HULL_DIRECTIONS;
        direction[k] = (Vector2d){cosf(angle), sinf(angle)};
        best[k] = -INFINITY;
    }
    bool any = false;
    for (int y = 0; y < grid->dim_y; y++)
    {
        // The row's first and last matter cell: scanned in from each end, stopping at the first found.
        int first = 0;
        while (first < grid->dim_x && !Solid(grid, first, y))
        {
            first++;
        }
        if (first == grid->dim_x)
        {
            continue;
        }
        int last = grid->dim_x - 1;
        while (!Solid(grid, last, y))
        {
            last--;
        }
        any = true;
        const Vector2d corners[4] = {Corner(grid, first, y), Corner(grid, first, y + 1), Corner(grid, last + 1, y),
                                     Corner(grid, last + 1, y + 1)};
        for (int c = 0; c < 4; c++)
        {
            for (int k = 0; k < MATTER_ENTITY_HULL_DIRECTIONS; k++)
            {
                const float reach = (corners[c].x * direction[k].x) + (corners[c].y * direction[k].y);
                if (reach > best[k])
                {
                    best[k] = reach;
                    support[k] = corners[c];
                }
            }
        }
    }
    return any ? ConvexHull_2d(support, MATTER_ENTITY_HULL_DIRECTIONS, out) : 0;
}

// The outer boundary of the matter (one connected group of cells) as a counter-clockwise polygon with its straight
// runs merged, into `out` (at most `capacity` corners). Each matter cell's side facing an empty cell is a boundary edge,
// directed with the matter on its left; the walk starts on the bottom edge of the lowest, then leftmost, cell (always
// on the outer boundary) and, where two edges leave a corner (cells touching only diagonally), takes the right turn
// first, so it goes round the outside. Returns the corner count, or 0 when it needs more than `capacity`, the walk
// breaks off or memory runs out.
static int TraceOutline(const MatterGrid *grid, Vector2d *out, int capacity)
{
    static const int kStepX[4] = {1, 0, -1, 0}; // Edge directions: 0 +x, 1 +y, 2 -x, 3 -y
    static const int kStepY[4] = {0, 1, 0, -1};
    const int width = grid->dim_x + 1, height = grid->dim_y + 1;
    const size_t bytes = (size_t)width * (size_t)height;
    unsigned char *exits = (unsigned char *)TryAllocateBytes(bytes); // Per lattice corner: bit d = an edge leaves along d
    if (!exits)
    {
        return 0;
    }
    for (size_t i = 0; i < bytes; i++)
    {
        exits[i] = 0;
    }
    int start = -1;
    for (int y = 0; y < grid->dim_y; y++)
    {
        for (int x = 0; x < grid->dim_x; x++)
        {
            if (!Solid(grid, x, y))
            {
                continue;
            }
            if (!Solid(grid, x, y - 1))
            {
                exits[(y * width) + x] |= 1u << 0; // Bottom: (x, y) -> (x + 1, y)
                start = (start < 0) ? (y * width) + x : start;
            }
            if (!Solid(grid, x + 1, y))
            {
                exits[(y * width) + x + 1] |= 1u << 1; // Right: (x + 1, y) -> (x + 1, y + 1)
            }
            if (!Solid(grid, x, y + 1))
            {
                exits[((y + 1) * width) + x + 1] |= 1u << 2; // Top: (x + 1, y + 1) -> (x, y + 1)
            }
            if (!Solid(grid, x - 1, y))
            {
                exits[((y + 1) * width) + x] |= 1u << 3; // Left: (x, y + 1) -> (x, y)
            }
        }
    }
    int count = 0;
    bool closed = false;
    if (start >= 0 && capacity > 0)
    {
        int vx = start % width, vy = start / width, dir = 0;
        exits[start] &= (unsigned char)~(1u << 0);
        out[count++] = Corner(grid, vx, vy); // The start is a corner (its walk arrives going down, leaves going +x)
        const long long limit = (4LL * MatterGrid_CellCount(grid)) + 4LL;
        for (long long step = 0; step < limit; step++)
        {
            vx += kStepX[dir];
            vy += kStepY[dir];
            const int corner = (vy * width) + vx;
            if (corner == start)
            {
                closed = true;
                break;
            }
            const int order[3] = {(dir + 3) & 3, dir, (dir + 1) & 3}; // Right, straight on, left
            int next = -1;
            for (int k = 0; k < 3 && next < 0; k++)
            {
                next = (exits[corner] & (1u << order[k])) ? order[k] : -1;
            }
            if (next < 0)
            {
                break; // No way on: not a closed boundary
            }
            exits[corner] &= (unsigned char)~(1u << next);
            if (next != dir)
            {
                if (count >= capacity)
                {
                    break; // Too many corners for an outline
                }
                out[count++] = Corner(grid, vx, vy);
            }
            dir = next;
        }
    }
    Deallocate((void **)&exits, bytes);
    return (closed && count >= 3) ? count : 0;
}

bool MatterEntity_HullCollider(const MatterGrid *grid, Collider2d *out)
{
    // The extreme corners' hull, its corners moved about their area centroid (the piece's offset).
    Vector2d hull[MATTER_ENTITY_HULL_DIRECTIONS];
    const int hull_count = HullOfCells(grid, hull);
    *out = (Collider2d){0};
    if (hull_count < 3)
    {
        return false;
    }
    const Vector2d centroid = Polygon_AreaCentroid(hull, hull_count);
    for (int i = 0; i < hull_count; i++)
    {
        hull[i] = VectorDiff_2d(hull[i], centroid);
    }
    const Piece2d polygon = {.shape = PIECE2D_POLYGON, .offset = centroid, .first = 0, .count = hull_count};
    return Collider2d_SetPieces(out, &polygon, 1, hull, hull_count);
}

// The pieces a baked entity keeps: BOX pieces when at most MAX_COLLIDER_PIECES boxes make the matter
// (MatterGrid_FitBoxes on the cells as they are), each a rectangle about its centre, else the hull. Set on `out`.
// False when neither can be made.
static bool SetBakedPieces(const MatterGrid *grid, Collider2d *out)
{
    MatterBox boxes[MAX_COLLIDER_PIECES];
    Piece2d pieces[MAX_COLLIDER_PIECES];
    const int piece_count = MatterGrid_FitBoxes(grid, boxes, MAX_COLLIDER_PIECES);
    // Each box (corners in the grid's frame, one cell deep in z) becomes a rectangle about its centre.
    for (int i = 0; i < piece_count; i++)
    {
        const float half_x = (boxes[i].high.x - boxes[i].low.x) * 0.5f;
        const float half_y = (boxes[i].high.y - boxes[i].low.y) * 0.5f;
        pieces[i] = (Piece2d){
            .shape = PIECE2D_BOX,
            .half_extents = {half_x, half_y},
            .offset = {boxes[i].low.x + half_x, boxes[i].low.y + half_y},
        };
    }
    *out = (Collider2d){0};
    if (piece_count > 0 && Collider2d_SetPieces(out, pieces, piece_count, NULL, 0))
    {
        return true;
    }
    return MatterEntity_HullCollider(grid, out);
}


// The number of 4-connected groups of matter (cells sharing a side), or -1 when memory runs out.
static int IslandCount(const MatterGrid *grid)
{
    const int cell_count = MatterGrid_CellCount(grid);
    int *labels = (int *)TryAllocateBytes((size_t)cell_count * sizeof(int));
    if (!labels)
    {
        return -1;
    }
    const int count = MatterGrid_LabelIslands(grid, labels); // One cell deep: 6-connected is 4-connected
    Deallocate((void **)&labels, (size_t)cell_count * sizeof(int));
    return count;
}

// Give the entity the turning resistance of its cells: the inertia about the z axis through the cells' centre of mass
// (where the anchor sits), stored per unit mass in the collider (which the 2D solver reads as mass * unit_inertia), then
// the inverses refreshed. The collider's own unit inertia assumes one density, so it is replaced.
static void ApplyCellInertia(Newtonoid2d *entity, const MatterMass *cells)
{
    if (cells->mass > 0.0f && entity->collider.piece_count > 0)
    {
        entity->collider.unit_inertia = cells->inertia.basis_w.z / cells->mass;
    }
    Newtonoid_RefreshMassProperties(entity);
}

// Remake `entity` from its cells (see MatterEntity_Rebuild): its collider is the hull for a matter entity (it collides by
// its cells), or, when `bake`, the pieces it keeps as an ordinary entity (SetBakedPieces). `one_group` says the cells
// are known to be one face-connected group (after a break: the survivors were split and the largest kept; a debris
// entity is one group), so the island count (a labelling of the whole grid) before tracing the outline is skipped.
// False (the entity unchanged) without matter or when it cannot be reshaped.
static bool RebuildFromCells(struct World2d *world, Newtonoid2d *entity, bool bake, bool one_group)
{
    const MatterComponent *matter = entity ? EntityRegistry_GetMatter(entity->id) : NULL;
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!world || !grid || grid->solid_count <= 0 || grid->dim_z != 1)
    {
        return false;
    }
    // The anchor goes to the cells' centre (a 2D entity turns about its anchor); the grid's origin moves back by the
    // same amount, so the cells stay where they are in the world. Put back if the rebuild is refused.
    const Vector3d previous_origin = grid->origin;
    // The cells' mass properties (each cell a cube of its own material's density): the anchor goes to their centre of
    // mass, so a heavier part pulls the turning point towards it, as in 3D.
    MatterMass cells;
    if (!Matter_MassProperties(grid, &matter->palette, &cells))
    {
        return false;
    }
    const Vector2d centre = {cells.centre.x, cells.centre.y};
    grid->origin.x -= centre.x;
    grid->origin.y -= centre.y;
    const Vector2d anchor = VectorSum_2d(entity->anchor_position,
                                         VectorSum_2d(VectorScale_2d(entity->local_axis_x, centre.x),
                                                      VectorScale_2d(entity->local_axis_y, centre.y)));
    // The look: the traced boundary of a single group of cells, else (several groups, or too many corners) the hull.
    Vector2d outline[MAX_SHAPE_VERTICES];
    int outline_count = (one_group || IslandCount(grid) == 1) ? TraceOutline(grid, outline, MAX_SHAPE_VERTICES) : 0;
    if (outline_count < 3)
    {
        outline_count = HullOfCells(grid, outline);
    }
    // The collider and the mass (the cells' densities times their volume; mass 0 stays static). The mass is set before
    // the reshape; the inertia from the cells replaces the collider's uniform one after it.
    Collider2d collider;
    const float previous_mass = entity->mass;
    if (outline_count < 3 || !(bake ? SetBakedPieces(grid, &collider) : MatterEntity_HullCollider(grid, &collider)))
    {
        grid->origin = previous_origin;
        return false;
    }
    if (entity->mass > 0.0f)
    {
        entity->mass = cells.mass;
    }
    if (!GeometryEditor_ReshapeEntityAt(world, entity, anchor, &collider, outline, (size_t)outline_count))
    {
        grid->origin = previous_origin;
        entity->mass = previous_mass;
        return false;
    }
    ApplyCellInertia(entity, &cells);
    entity->momentum = (Vector2d){entity->mass * entity->velocity.x, entity->mass * entity->velocity.y};
    return true;
}

bool MatterEntity_Rebuild(struct World2d *world, Newtonoid2d *entity)
{
    return RebuildFromCells(world, entity, false, false);
}

bool MatterEntity_RefreshMass(Newtonoid2d *entity)
{
    const MatterComponent *matter = entity ? EntityRegistry_GetMatter(entity->id) : NULL;
    const MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    MatterMass cells;
    if (!grid || !Matter_MassProperties(grid, &matter->palette, &cells))
    {
        return false;
    }
    if (entity->mass > 0.0f)
    {
        entity->mass = cells.mass;
    }
    ApplyCellInertia(entity, &cells);
    return true;
}

// ---- Conversion and cell size ----------------------------------------------------------------------------------------

bool MatterEntity_Convert(EntityId id, float cell_size)
{
    EntityId world_id = INVALID_ENTITY_ID;
    Newtonoid2d *entity = (id != INVALID_ENTITY_ID) ? Universe_GetEntityByID(&G_Universe, id, &world_id) : NULL;
    World2d *world = entity ? Universe_GetWorldById(&G_Universe, world_id) : NULL;
    if (!world || EntityRegistry_GetMatter(id) || entity->collider.piece_count <= 0 || !isfinite(cell_size) ||
        cell_size < MATTER_MIN_CELL_SIZE || cell_size > MATTER_MAX_CELL_SIZE)
    {
        return false;
    }
    // The lattice: from the minimum corner of the collider's bounds, whole cells to cover them, one cell deep.
    const Vector2d low = entity->collider.bounds_min, high = entity->collider.bounds_max;
    const int dim_x = (int)fmaxf(1.0f, ceilf(((high.x - low.x) / cell_size) - MATTER_CEIL_TOLERANCE));
    const int dim_y = (int)fmaxf(1.0f, ceilf(((high.y - low.y) / cell_size) - MATTER_CEIL_TOLERANCE));
    if ((long long)dim_x * dim_y > MATTER_MAX_CELLS)
    {
        LOG_WARN("MATTER: %d x %d cells at size %.3f is over the limit of %d; choose a larger cell size\n", dim_x, dim_y,
                 cell_size, MATTER_MAX_CELLS);
        return false;
    }
    const MatterGridId grid_id = MatterGrid_Create(dim_x, dim_y, 1, cell_size, (Vector3d){low.x, low.y, 0.0f});
    MatterGrid *grid = MatterGrid_Get(grid_id);
    if (!grid)
    {
        return false;
    }
    // Each piece's outline once (the entity's own axes), then a cell holds matter when its centre is inside any.
    static Vector2d polygons[MAX_COLLIDER_PIECES][COLLIDER2D_MAX_PIECE_POINTS];
    int counts[MAX_COLLIDER_PIECES];
    for (int p = 0; p < entity->collider.piece_count; p++)
    {
        counts[p] = Collider2d_PiecePolygon(&entity->collider, p, polygons[p], COLLIDER2D_MAX_PIECE_POINTS);
    }
    for (int y = 0; y < dim_y; y++)
    {
        for (int x = 0; x < dim_x; x++)
        {
            const Vector2d centre = {low.x + (cell_size * ((float)x + 0.5f)), low.y + (cell_size * ((float)y + 0.5f))};
            for (int p = 0; p < entity->collider.piece_count; p++)
            {
                if (counts[p] >= 3 && IsPointInPolygon(centre, polygons[p], ZERO_VECTOR_2D, counts[p]))
                {
                    MatterGrid_Set(grid, x, y, 0, true);
                    break;
                }
            }
        }
    }
    // Shrink the lattice to the cells that hold matter now (as MatterBody_Convert), so the first break does not pay for
    // trimming the whole grid.
    MatterGrid_Trim(grid);
    // The substance (material 1): the default, with the density that keeps the entity's mass (a static entity keeps
    // the default).
    Substance substance = Substance_Default();
    if (grid->solid_count > 0 && entity->mass > 0.0f)
    {
        substance.density = entity->mass / ((float)grid->solid_count * cell_size * cell_size * cell_size);
    }
    MatterComponent matter = {.grid = grid_id, .palette = MatterPalette_Single(substance)};
    if (grid->solid_count > 0 && MatterPalette_IsValid(&matter.palette) && EntityRegistry_AttachMatter(id, &matter))
    {
        if (MatterEntity_Rebuild(world, entity))
        {
            return true;
        }
        EntityRegistry_RemoveMatter(id);
    }
    MatterGrid_Release(grid_id); // Refused: nothing changed
    return false;
}

bool MatterEntity_BakeToPieces(EntityId id)
{
    World2d *world = NULL;
    Newtonoid2d *entity = MatterEntity_Get(id, &world);
    const MatterComponent *matter = entity ? EntityRegistry_GetMatter(id) : NULL;
    if (!matter)
    {
        return false;
    }
    // A matter entity's collider is only its hull: it is first given the pieces it keeps (boxes when they fit), with
    // the cells' mass. Then the matter goes (the outline stays the entity's own); the grid had one owner.
    if (!RebuildFromCells(world, entity, true, false))
    {
        return false;
    }
    matter = EntityRegistry_GetMatter(id); // Fetched again: reshaping may have moved the component store
    const MatterGridId grid = matter->grid;
    EntityRegistry_RemoveMatter(id);
    MatterGrid_Release(grid);
    return true;
}

// A new one-deep grid of the same matter in cells of `new_size`, centred over the old grid's extent (the overshoot of
// whole new cells split evenly on both sides) and trimmed: a new cell holds matter when the old matter covers at least
// half its area. MATTER_NO_GRID for a size outside the range, too many cells, no matter left or no memory.
static MatterGridId Resample2d(const MatterGrid *grid, float new_size)
{
    if (!isfinite(new_size) || new_size < MATTER_MIN_CELL_SIZE || new_size > MATTER_MAX_CELL_SIZE)
    {
        return MATTER_NO_GRID;
    }
    const float old_size = grid->cell_size;
    const float width = (float)grid->dim_x * old_size, height = (float)grid->dim_y * old_size;
    const int dim_x = (int)fmaxf(1.0f, ceilf((width / new_size) - MATTER_CEIL_TOLERANCE));
    const int dim_y = (int)fmaxf(1.0f, ceilf((height / new_size) - MATTER_CEIL_TOLERANCE));
    if ((long long)dim_x * dim_y > MATTER_MAX_CELLS)
    {
        return MATTER_NO_GRID;
    }
    const Vector3d origin = {grid->origin.x - ((((float)dim_x * new_size) - width) * 0.5f),
                             grid->origin.y - ((((float)dim_y * new_size) - height) * 0.5f), 0.0f};
    const MatterGridId id = MatterGrid_Create(dim_x, dim_y, 1, new_size, origin);
    MatterGrid *made = MatterGrid_Get(id);
    if (!made)
    {
        return MATTER_NO_GRID;
    }
    for (int y = 0; y < dim_y; y++)
    {
        for (int x = 0; x < dim_x; x++)
        {
            // The new cell in the old grid's cell units, then the area of old matter inside it (sum of overlaps).
            const float x0 = (origin.x + ((float)x * new_size) - grid->origin.x) / old_size;
            const float y0 = (origin.y + ((float)y * new_size) - grid->origin.y) / old_size;
            const float span = new_size / old_size;
            // Fast paths from the chunks under it (as MatterGrid_Resample): all EMPTY, no matter; all UNIFORM in one
            // material, the covered area is the product of the overlaps summed along x and along y (no cell is read).
            const int ox0 = (int)floorf(x0) < 0 ? 0 : (int)floorf(x0);
            const int oy0 = (int)floorf(y0) < 0 ? 0 : (int)floorf(y0);
            const int ox1 = (int)ceilf(x0 + span) > grid->dim_x ? grid->dim_x - 1 : (int)ceilf(x0 + span) - 1;
            const int oy1 = (int)ceilf(y0 + span) > grid->dim_y ? grid->dim_y - 1 : (int)ceilf(y0 + span) - 1;
            int material_all = -1; // -1: no chunk seen yet; -2: the chunks differ (or any is MIXED)
            for (int cy = oy0 >> MATTER_CHUNK_SHIFT; material_all != -2 && cy <= oy1 >> MATTER_CHUNK_SHIFT; cy++)
            {
                for (int cx = ox0 >> MATTER_CHUNK_SHIFT; material_all != -2 && cx <= ox1 >> MATTER_CHUNK_SHIFT; cx++)
                {
                    const MatterChunk *chunk = &grid->chunks[(cy * grid->chunks_x) + cx];
                    const int material = chunk->bits ? -2 : chunk->material; // EMPTY chunks have material 0
                    material_all = (material_all == -1 || material_all == material) ? material : -2;
                }
            }
            if (material_all == MATTER_NO_MATERIAL)
            {
                continue; // Only EMPTY chunks: no matter here
            }
            if (material_all > 0)
            {
                float along_x = 0.0f, along_y = 0.0f;
                for (int ox = ox0; ox <= ox1; ox++)
                {
                    along_x += fminf(x0 + span, (float)ox + 1.0f) - fmaxf(x0, (float)ox);
                }
                for (int oy = oy0; oy <= oy1; oy++)
                {
                    along_y += fminf(y0 + span, (float)oy + 1.0f) - fmaxf(y0, (float)oy);
                }
                if (along_x * along_y >= 0.5f * span * span)
                {
                    MatterGrid_SetMaterial(made, x, y, 0, material_all);
                }
                continue;
            }
            float covered = 0.0f;
            float by_material[MATTER_MAX_MATERIALS + 1] = {0.0f}; // Area per material (majority rule, as in 3D)
            for (int oy = (int)floorf(y0); oy < (int)ceilf(y0 + span); oy++)
            {
                const float overlap_y = fminf(y0 + span, (float)oy + 1.0f) - fmaxf(y0, (float)oy);
                for (int ox = (int)floorf(x0); overlap_y > 0.0f && ox < (int)ceilf(x0 + span); ox++)
                {
                    if (Solid(grid, ox, oy))
                    {
                        const float part = overlap_y * (fminf(x0 + span, (float)ox + 1.0f) - fmaxf(x0, (float)ox));
                        covered += part;
                        by_material[MatterGrid_MaterialAt(grid, ox, oy, 0)] += part;
                    }
                }
            }
            if (covered >= 0.5f * span * span)
            {
                MatterGrid_SetMaterial(made, x, y, 0, MatterGrid_MajorityMaterial(by_material));
            }
        }
    }
    if (!MatterGrid_Trim(made))
    {
        MatterGrid_Release(id); // No matter left
        return MATTER_NO_GRID;
    }
    return id;
}

// ---- Breaking ------------------------------------------------------------------------------------------------------

struct MatterWorld3d *MatterEntity_Debris(struct World2d *world, bool create)
{
    if (!world)
    {
        return NULL;
    }
    if (!world->matter2d && create)
    {
        world->matter2d = (MatterWorld3d *)TryAllocateBytes(sizeof(MatterWorld3d));
        if (world->matter2d)
        {
            *world->matter2d = (MatterWorld3d){0};
        }
    }
    return world->matter2d;
}

// A point of the entity's frame (its own unturned axes, from the anchor; z ignored) in the world.
static Vector2d FrameToWorld(const Newtonoid2d *entity, Vector3d local)
{
    return VectorSum_2d(entity->anchor_position, VectorSum_2d(VectorScale_2d(entity->local_axis_x, local.x),
                                                              VectorScale_2d(entity->local_axis_y, local.y)));
}

// The velocity of the entity's matter at world point `point`: its own plus its spin's (w x r in the plane).
static Vector2d PointVelocity(const Newtonoid2d *entity, Vector2d point)
{
    const Vector2d r = VectorDiff_2d(point, entity->anchor_position);
    return (Vector2d){entity->velocity.x - (entity->angular_velocity * r.y),
                      entity->velocity.y + (entity->angular_velocity * r.x)};
}

// The direction debris at `point` flies in: away from the break's `centre`, bent towards `outward` (the sum of the two
// unit directions, made unit); `outward` alone at the centre (as a 3D body's debris).
static Vector2d AwayFrom2d(Vector2d point, Vector2d centre, Vector2d outward)
{
    const Vector2d offset = VectorDiff_2d(point, centre);
    const float distance = VectorMagnitude_2d(offset);
    if (distance < 1e-5f)
    {
        return outward;
    }
    const Vector2d sum = VectorSum_2d(VectorScale_2d(offset, 1.0f / distance), outward);
    const float length = VectorMagnitude_2d(sum);
    return (length > 1e-5f) ? VectorScale_2d(sum, 1.0f / length) : outward;
}

// The break's sink for a 2D entity (world/matter_break.h): what the pieces of `parent` (a copy, as it stood before the
// break) become in `world`.
typedef struct EntityBreak
{
    World2d *world;
    Newtonoid2d parent;
    MatterPalette palette; // The parent's materials, carried on by the new entities (cells keep their materials)
    uint32_t break_count; // Carried on by the new entities
    bool has_extrusion;   // The look the parent's pieces keep (copies of its components)
    ExtrusionComponent extrusion;
    bool has_material;
    MaterialComponent material;
    Vector2d centre, outward;
    MatterWorld3d *debris;
} EntityBreak;

// Sink: a group of cells (in the parent's frame) becomes a new matter entity with the parent's pose, look and flags
// (STATIC and PINNED cleared, so a piece cut from an anchored wall falls), moving as the parent does at its centre plus
// `kick` away from the break. A stand-in outline is replaced by the rebuild from the cells.
static EntityId EntityBreak_Spawn(void *context, MatterGridId cells, float kick)
{
    const EntityBreak *b = (const EntityBreak *)context;
    MatterGrid *grid = MatterGrid_Get(cells);
    if (!grid)
    {
        return INVALID_ENTITY_ID;
    }
    const Newtonoid2d *parent = &b->parent;
    const Vector3d centroid = MatterBreak_GridCentroid(grid); // In the parent's axes, from its anchor
    const Vector2d at = FrameToWorld(parent, centroid);
    // The piece goes in at its own place, so a break's pieces spread over the world cells they are in rather than all
    // landing in the parent's. A world cell that is a wall or already holds as many entities as it can refuses it
    // quietly (its cells go as particles): a refusal is expected here, not a fault worth a warning.
    const Space2d *space = &b->world->grid_space.space;
    const int world_cell = GetIndexFromCoords((Space2d *)space, at);
    if (world_cell < 0 || !Cell_IsPresent(space, world_cell) ||
        CellOccupancy_Count(&b->world->cell_occupancy, world_cell) >= MAX_CELL_OCCUPANCY)
    {
        return INVALID_ENTITY_ID;
    }
    // Its cells stay where they are: the grid's origin (in the parent's axes, from the parent's anchor) moves back by the
    // offset from that anchor to the piece's own (the piece takes the parent's turn, so the axes are the same).
    grid->origin.x -= centroid.x;
    grid->origin.y -= centroid.y;
    const Vector2d velocity =
        VectorSum_2d(PointVelocity(parent, at), VectorScale_2d(AwayFrom2d(at, b->centre, b->outward), kick));
    // A small square stand-in outline (the rebuild below gives the real one, measured from the parent's anchor).
    Surface2d surface = {0};
    surface.surface_vectors = MakeLArray(4, sizeof(Vector2d));
    const float h = grid->cell_size * 0.5f;
    const Vector2d square[4] = {{-h, -h}, {h, -h}, {h, h}, {-h, h}};
    for (int i = 0; i < 4 && surface.surface_vectors.items; i++)
    {
        LArray_Push(&surface.surface_vectors, (void *)&square[i]);
    }
    Newtonoid2d made = CreateNewtonoid2d((parent->mass > 0.0f) ? parent->mass : 1.0f, at, velocity, ZERO_VECTOR_2D, surface);
    if (made.surface.surface_vectors.count < 3)
    {
        return INVALID_ENTITY_ID;
    }
    made.rotation = parent->rotation;
    SyncNewtonoidRotation(&made);
    made.angular_velocity = parent->angular_velocity;
    made.z = parent->z;
    // Thrown up as well as out (as the particles are), so a piece cut from inside the matter rises out of its crater
    // rather than staying held by the rim (entities at different heights pass over each other), and falls back under the
    // world's height gravity.
    made.vz = parent->vz + (kick * MATTER_ENTITY_DEBRIS_RISE);
    made.gravity_scale = parent->gravity_scale;
    Newtonoid_ConfigureRestitution(&made, parent->restitution);
    Newtonoid_ConfigureFriction(&made, parent->friction);
    made.line_colour = parent->line_colour;
    made.fill_colour = parent->fill_colour;
    made.line_width = parent->line_width;
    made.emissive = parent->emissive;
    made.roles = parent->roles;
    made.collision_role_mask = parent->collision_role_mask;
    made.capabilities = parent->capabilities;
    made.constraints = parent->constraints & ~(ENTITY_CONSTRAINT_STATIC | ENTITY_CONSTRAINT_PINNED);
    made.status_flags |= parent->status_flags & (ENTITY_STATUS_FLAG_VISIBLE | ENTITY_STATUS_FLAG_SELECTABLE);
    const EntityId id = AddObjectToWorld(b->world, &made, parent->parent_id);
    if (id == INVALID_ENTITY_ID)
    {
        ClearLArray(&made.surface.surface_vectors); // Refused (a wall or out of bounds): the cells become particles
        return INVALID_ENTITY_ID;
    }
    // Its cells (the grid is the component's from here), its look, then everything derived from the cells.
    const MatterComponent component = {.grid = cells, .palette = b->palette, .break_count = b->break_count};
    Newtonoid2d *entity = EntityRegistry_AttachMatter(id, &component) ? Universe_GetEntityByID(&G_Universe, id, NULL) : NULL;
    if (!entity || !RebuildFromCells(b->world, entity, false, true)) // A debris entity's cells are one group
    {
        EntityRegistry_RemoveMatter(id); // The grid goes back to the break, which frees it
        EnqueueDeleteEntity(id);
        return INVALID_ENTITY_ID;
    }
    if (b->has_extrusion)
    {
        EntityRegistry_AttachExtrusion(id, &b->extrusion); // A refusal leaves the piece flat
    }
    if (b->has_material)
    {
        EntityRegistry_AttachMaterial(id, &b->material);
    }
    return id;
}

// Sink: one cell flies off as a particle of the world's debris: at the cell, moving as the parent there, pushed away
// from the break and scattered (up as well as across) by a deterministic hash, all scaled by `kick`.
static void EntityBreak_Particle(void *context, const MatterGrid *grid, int x, int y, int z, float kick)
{
    const EntityBreak *b = (const EntityBreak *)context;
    const int index = MatterGrid_Index(grid, x, y, z);
    const Vector2d at = FrameToWorld(&b->parent, MatterBreak_CellCentre(grid, x, y, z));
    const Vector2d base = PointVelocity(&b->parent, at);
    const Vector2d push = VectorScale_2d(AwayFrom2d(at, b->centre, b->outward), kick * (0.5f + MatterBreak_CellHash(index, 4)));
    MatterParticle particle = {0};
    particle.position = (Vector3d){at.x, at.y, b->parent.z + (grid->cell_size * 0.5f)};
    particle.velocity = (Vector3d){base.x + push.x + ((MatterBreak_CellHash(index, 1) - 0.5f) * kick),
                                   base.y + push.y + ((MatterBreak_CellHash(index, 2) - 0.5f) * kick),
                                   b->parent.vz + (MatterBreak_CellHash(index, 3) * kick)};
    particle.life = MATTER_PARTICLE_LIFE;
    particle.half_size = grid->cell_size * 0.5f;
    // The particle is the colour of its cell's look (the parent's fill colour when the look has none).
    const MatterLook *look = MatterPalette_Look(&b->palette, MatterGrid_MaterialAt(grid, x, y, z));
    particle.colour = (look->colour.a > 0) ? look->colour : b->parent.fill_colour;
    MatterDebris_PushParticle(b->debris, &particle);
}
// Sink: keep the break's removed matter for the next frame (MatterEntity_FinishPending) instead of cutting it up now. The
// EntityBreak is kept whole (it holds copies, not pointers, apart from the world and its store, which are fetched again).
// Its copy of the parent is only read for plain values (pose, velocities, flags, colours): the arrays it points to (its
// outline) may be gone by then and are never touched.
static bool EntityBreak_Defer(void *context, MatterGridId taken, const MatterFragmentJob *job)
{
    const EntityBreak *b = (const EntityBreak *)context;
    return MatterDebris_DeferFragments(b->debris, taken, job, b, sizeof *b);
}

void MatterEntity_FinishPending(struct World2d *world)
{
    MatterWorld3d *debris = world ? MatterEntity_Debris(world, false) : NULL;
    MatterPendingFragments pending;
    while (debris && MatterDebris_TakeReadyFragments(debris, &pending))
    {
        // The break's sink again, from its saved EntityBreak, without deferring.
        static EntityBreak context; // Large (a whole entity): kept off the stack (the matter code runs on one thread)
        MemoryCopy(&context, pending.context, sizeof context);
        context.world = world;
        context.debris = debris;
        const MatterBreakSink sink = {.context = &context, .spawn = EntityBreak_Spawn, .particle = EntityBreak_Particle};
        EntityId debris_ids[MATTER_MAX_DEBRIS_PER_BREAK];
        int debris_count = 0;
        MatterBreak_Fragment(pending.taken, &pending.job, &sink, debris_ids, &debris_count);
        pending.taken = MATTER_NO_GRID; // Released by the fragmenting
        MatterDebris_FreePending(&pending);
        for (int i = 0; i < debris_count; i++)
        {
            MatterDebris_PushBody(debris, debris_ids[i]);
        }
    }
}

// After a break that left the entity `id` of `world` cells: shrink its grid to them and rebuild it from them (the break
// kept the survivors as one group).
static void SettleAfterBreak(struct World2d *world, EntityId id)
{
    const MatterComponent *matter = EntityRegistry_GetMatter(id);
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    Newtonoid2d *entity = grid ? MatterEntity_Get(id, NULL) : NULL;
    if (!entity || grid->solid_count <= 0)
    {
        return; // Gone since (deleted, or broken to nothing and waiting for its deletion)
    }
    MatterGrid_Trim(grid);
    if (!RebuildFromCells(world, entity, false, true))
    {
        LOG_WARN("MATTER: entity %d could not be rebuilt after a break\n", id);
    }
}

void MatterEntity_RebuildPending(struct World2d *world)
{
    MatterWorld3d *store = MatterEntity_Debris(world, false);
    if (!store)
    {
        return;
    }
    for (int i = 0; i < store->pending_rebuild_count; i++)
    {
        SettleAfterBreak(world, store->pending_rebuilds[i]);
    }
    store->pending_rebuild_count = 0;
}

int MatterEntity_RemoveInRadius(struct World2d *world, EntityId id, Vector2d centre, float radius, Vector2d outward,
                                float kick, float severity)
{
    World2d *owner = NULL;
    Newtonoid2d *entity = MatterEntity_Get(id, &owner);
    MatterComponent *matter = entity ? EntityRegistry_GetMatter(id) : NULL;
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    MatterWorld3d *debris = (grid && owner == world) ? MatterEntity_Debris(world, true) : NULL;
    if (!debris || grid->dim_z != 1 || !(radius > 0.0f) || !isfinite(radius) || !isfinite(centre.x) || !isfinite(centre.y))
    {
        return 0;
    }
    // The parent as it is before the break (its pose is the frame of the grid until the rebuild), the look its pieces
    // keep, and the seed: the break count (unless the struck substance has no variation) and the cell count, as a 3D
    // body's. The centre in the entity's frame, at the cells' height (so the break measures across the plane only).
    EntityBreak context = {.world = world, .parent = *entity, .palette = matter->palette,
                           .break_count = matter->break_count + 1u, .centre = centre, .outward = outward, .debris = debris};
    const Vector2d offset = VectorDiff_2d(centre, entity->anchor_position);
    const Vector3d local = {VectorDot_2d(offset, entity->local_axis_x), VectorDot_2d(offset, entity->local_axis_y),
                            grid->origin.z + (grid->cell_size * 0.5f)};
    const uint32_t break_count = matter->break_count;
    const Substance *struck = MatterBreak_StruckSubstance(grid, &context.palette, local);
    const unsigned int seed = ((struck->variation > 0.0f ? break_count : 0u) * 0x9E3779B9u) ^ (unsigned int)grid->solid_count;
    const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(id);
    const MaterialComponent *material = EntityRegistry_GetMaterial(id);
    context.has_extrusion = extrusion != NULL;
    context.has_material = material != NULL;
    if (extrusion)
    {
        context.extrusion = *extrusion;
    }
    if (material)
    {
        context.material = *material;
    }
    // The removed matter's debris and particles are made next frame (EntityBreak_Defer, MatterEntity_FinishPending).
    const MatterBreakSink sink = {.context = &context, .spawn = EntityBreak_Spawn, .particle = EntityBreak_Particle,
                                  .defer = EntityBreak_Defer};
    EntityId debris_ids[MATTER_MAX_DEBRIS_PER_BREAK]; // Entered in the world's ring once the parent is settled
    int debris_count = 0;
    const int removed = MatterBreak_Apply(grid, &context.palette, local, radius, severity, seed, kick,
                                          MATTER_MAX_DEBRIS_PER_BREAK, &sink, debris_ids, &debris_count);
    if (removed == 0)
    {
        return 0;
    }
    // The parent (fetched again: the world's entities grew): gone when nothing is left, else shrunk to the cells it
    // kept and rebuilt from them, with one more break counted (the next is laid out from a new seed).
    if (grid->solid_count <= 0)
    {
        EnqueueDeleteEntity(id);
    }
    else
    {
        // Rebuilt now, or at the end of the matter system's hit loop when it defers rebuilds (once for all its hits).
        if (!MatterDebris_DeferRebuild(debris, id))
        {
            SettleAfterBreak(world, id);
        }
        MatterComponent *kept = EntityRegistry_GetMatter(id);
        if (kept)
        {
            kept->break_count = break_count + 1u;
        }
    }
    for (int i = 0; i < debris_count; i++)
    {
        MatterDebris_PushBody(debris, debris_ids[i]);
    }
    return removed;
}

bool MatterEntity_SetCellSize(EntityId id, float cell_size)
{
    World2d *world = NULL;
    Newtonoid2d *entity = MatterEntity_Get(id, &world);
    MatterComponent *matter = entity ? EntityRegistry_GetMatter(id) : NULL;
    const MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid)
    {
        return false;
    }
    if (cell_size == grid->cell_size)
    {
        return true; // Already that size
    }
    const MatterGridId resampled = Resample2d(grid, cell_size);
    if (resampled == MATTER_NO_GRID)
    {
        return false;
    }
    // The new grid replaces the old in the component and the entity is rebuilt; a refused rebuild puts the old back.
    const MatterGridId previous = matter->grid;
    matter->grid = resampled;
    if (!MatterEntity_Rebuild(world, entity))
    {
        matter->grid = previous;
        MatterGrid_Release(resampled);
        return false;
    }
    MatterGrid_Release(previous);
    return true;
}

void MatterEntity_SurfaceAt(const Newtonoid2d *entity, Vector2d point, float *out_grip, float *out_bounce)
{
    *out_grip = 1.0f;
    *out_bounce = 1.0f;
    const MatterComponent *matter =
        (entity && entity->id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(entity->id) : NULL;
    const MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid || grid->dim_z != 1)
    {
        return;
    }
    // The point in the entity's own axes, at the cells' height.
    const Vector2d offset = VectorDiff_2d(point, entity->anchor_position);
    const Vector3d local = {VectorDot_2d(offset, entity->local_axis_x), VectorDot_2d(offset, entity->local_axis_y),
                            grid->origin.z + (grid->cell_size * 0.5f)};
    const Substance *touched = MatterBreak_StruckSubstance(grid, &matter->palette, local);
    *out_grip = touched->grip;
    *out_bounce = touched->bounce;
}
bool MatterEntity_HoldsPoint(const Newtonoid2d *entity, Vector2d point)
{
    const MatterComponent *matter =
        (entity && entity->id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(entity->id) : NULL;
    const MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid || grid->dim_z != 1)
    {
        return true; // Not 2D matter: the outline alone decides
    }
    // The point in the entity's own axes, then the cell it falls in (MatterGrid_IsSolid is false outside the grid).
    const Vector2d offset = VectorDiff_2d(point, entity->anchor_position);
    const float x = (VectorDot_2d(offset, entity->local_axis_x) - grid->origin.x) / grid->cell_size;
    const float y = (VectorDot_2d(offset, entity->local_axis_y) - grid->origin.y) / grid->cell_size;
    return MatterGrid_IsSolid(grid, (int)floorf(x), (int)floorf(y), 0);
}

int MatterEntity_PaintAt(EntityId id, Vector2d point, float radius_cells, int material, bool surface_only)
{
    World2d *world = NULL;
    Newtonoid2d *entity = MatterEntity_Get(id, &world);
    const MatterComponent *matter = entity ? EntityRegistry_GetMatter(id) : NULL;
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid || material < 1 || material > matter->palette.count || !isfinite(point.x) || !isfinite(point.y))
    {
        return 0;
    }
    // The point in the entity's own axes, at the cells' height (the brush measures across the plane only).
    const Vector2d offset = VectorDiff_2d(point, entity->anchor_position);
    const Vector3d local = {VectorDot_2d(offset, entity->local_axis_x), VectorDot_2d(offset, entity->local_axis_y),
                            grid->origin.z + (grid->cell_size * 0.5f)};
    const int changed = MatterGrid_PaintSphere(grid, local, radius_cells * grid->cell_size, material, surface_only);
    if (changed > 0 && !MatterEntity_Rebuild(world, entity))
    {
        LOG_WARN("MATTER: entity %d could not be rebuilt after painting\n", id);
    }
    return changed;
}
