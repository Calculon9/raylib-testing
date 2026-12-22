/**********************************************************************************************
*
MATTER BODY MODULE (implementation)
*
**********************************************************************************************/
#include "world/matter_body.h"
#include <math.h>
#include "common/log.h"
#include "entities/entity_registry.h" // The matter and mesh components
#include "world/world3d.h"            // World3d_BodyOfId, World3d_ApplyAttachedComponents

// Tolerance when a length divided by a cell size is rounded up to whole cells (as matter_grid.c).
#define MATTER_CEIL_TOLERANCE 1e-3f

bool MatterBody_Rebuild(Body3d *body)
{
    if (!body || body->id == INVALID_ENTITY_ID)
    {
        return false;
    }
    const MatterComponent *matter = EntityRegistry_GetMatter(body->id);
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid || grid->solid_count <= 0)
    {
        return false;
    }
    // The body's own settings again, with the collider from the cells and the mass from the matter (a body of mass 0
    // stays static; the mass is derived, not edited).
    Body3dParams params = Body3d_ParamsOf(body);
    params.piece_count = MatterGrid_BuildPieces(grid, params.pieces, NULL);
    if (params.piece_count == 0)
    {
        return false;
    }
    if (params.mass > 0.0f)
    {
        const float volume = (float)grid->solid_count * grid->cell_size * grid->cell_size * grid->cell_size;
        params.mass = matter->substance.density * volume;
    }
    Body3d made;
    if (!Body3d_MakeInPlace(&params, &made))
    {
        return false;
    }
    // The pieces were measured again from the new centre of mass: the grid's origin (from the old one) moves with it.
    grid->origin = VectorDiff_3d(grid->origin, Body3d_CentreShift(&params, &made));
    made.id = body->id;
    World3d_ApplyAttachedComponents(&made); // Its components shape it again as they did (a locked portal stays held)
    *body = made;                           // Awake (Body3d_Make makes an awake body)
    return true;
}

bool MatterBody_Convert(EntityId id, float cell_size)
{
    Body3d *body = World3d_BodyOfId(id, NULL);
    if (!body || EntityRegistry_GetMatter(id) || !isfinite(cell_size) || cell_size < MATTER_MIN_CELL_SIZE ||
        cell_size > MATTER_MAX_CELL_SIZE)
    {
        return false;
    }
    // The lattice: from the minimum corner of the pieces' bounds, whole cells to cover them.
    Vector3d low, high;
    Body3d_LocalBounds(body, &low, &high);
    const int dim_x = (int)fmaxf(1.0f, ceilf((high.x - low.x) / cell_size - MATTER_CEIL_TOLERANCE));
    const int dim_y = (int)fmaxf(1.0f, ceilf((high.y - low.y) / cell_size - MATTER_CEIL_TOLERANCE));
    const int dim_z = (int)fmaxf(1.0f, ceilf((high.z - low.z) / cell_size - MATTER_CEIL_TOLERANCE));
    if ((long long)dim_x * dim_y * dim_z > MATTER_MAX_CELLS)
    {
        LOG_WARN("MATTER: %d x %d x %d cells at size %.3f is over the limit of %d; choose a larger cell size\n", dim_x,
                 dim_y, dim_z, cell_size, MATTER_MAX_CELLS);
        return false;
    }
    const MatterGridId grid_id = MatterGrid_Create(dim_x, dim_y, dim_z, cell_size, low);
    MatterGrid *grid = MatterGrid_Get(grid_id);
    if (!grid)
    {
        return false;
    }
    // A cell holds matter when its centre is inside any piece.
    for (int z = 0; z < dim_z; z++)
    {
        for (int y = 0; y < dim_y; y++)
        {
            for (int x = 0; x < dim_x; x++)
            {
                const Vector3d centre = {low.x + cell_size * ((float)x + 0.5f), low.y + cell_size * ((float)y + 0.5f),
                                         low.z + cell_size * ((float)z + 0.5f)};
                for (int p = 0; p < body->piece_count; p++)
                {
                    if (Body3d_PieceContains(&body->pieces[p], centre))
                    {
                        MatterGrid_Set(grid, x, y, z, true);
                        break;
                    }
                }
            }
        }
    }
    // The substance: the default, with the density that keeps the body's mass (a static body keeps the default).
    MatterComponent matter = {.grid = grid_id, .substance = Substance_Default()};
    if (grid->solid_count > 0 && body->mass > 0.0f)
    {
        matter.substance.density = body->mass / ((float)grid->solid_count * cell_size * cell_size * cell_size);
    }
    // The cells are the body's look, so a mesh goes (kept to put back if the conversion fails below).
    MeshComponent *mesh = EntityRegistry_GetMesh(id);
    const bool had_mesh = (mesh != NULL);
    const MeshComponent saved_mesh = had_mesh ? *mesh : (MeshComponent){0};
    if (had_mesh)
    {
        EntityRegistry_RemoveMesh(id);
    }
    if (grid->solid_count > 0 && Substance_IsValid(&matter.substance) && EntityRegistry_AttachMatter(id, &matter))
    {
        if (MatterBody_Rebuild(body))
        {
            if (had_mesh)
            {
                LOG_WARN("MATTER: the mesh of body %d was removed (a matter body is drawn from its cells)\n", id);
            }
            return true;
        }
        EntityRegistry_RemoveMatter(id);
    }
    // Refused: nothing changed.
    MatterGrid_Release(grid_id);
    if (had_mesh)
    {
        EntityRegistry_AttachMesh(id, &saved_mesh);
    }
    return false;
}

bool MatterBody_BakeToPieces(EntityId id)
{
    const MatterComponent *matter = World3d_BodyOfId(id, NULL) ? EntityRegistry_GetMatter(id) : NULL;
    if (!matter)
    {
        return false;
    }
    // The derived pieces already are the body's pieces and stay. The grid had one owner, so it is freed now.
    const MatterGridId grid = matter->grid;
    EntityRegistry_RemoveMatter(id);
    MatterGrid_Release(grid);
    return true;
}

bool MatterBody_SetCellSize(EntityId id, float cell_size)
{
    Body3d *body = World3d_BodyOfId(id, NULL);
    MatterComponent *matter = body ? EntityRegistry_GetMatter(id) : NULL;
    const MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid)
    {
        return false;
    }
    if (cell_size == grid->cell_size)
    {
        return true; // Already that size
    }
    const MatterGridId resampled = MatterGrid_Resample(grid, cell_size);
    if (resampled == MATTER_NO_GRID)
    {
        return false;
    }
    // The new grid replaces the old in the component and the body is rebuilt; a refused rebuild puts the old one back.
    const MatterGridId previous = matter->grid;
    matter->grid = resampled;
    if (!MatterBody_Rebuild(body))
    {
        matter->grid = previous;
        MatterGrid_Release(resampled);
        return false;
    }
    MatterGrid_Release(previous);
    return true;
}
