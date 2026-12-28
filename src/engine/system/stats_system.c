/**********************************************************************************************
*
STATS SYSTEM MODULE (implementation)
*
**********************************************************************************************/
#include "system/stats_system.h"

#include <math.h>
#include <string.h>

#include "physics/body3d.h"   // Body3d: a 3D body's velocity, mass and shape
#include "physics/body2d.h"
#include "world/world3d.h"    // World3d_Bodies / World3d_GetBody
#include "system/ui_system.h"
#include "world/universe.h"
#include "world/world.h"
#include "world/world2d.h"
#include "entities/entity_registry.h" // EntityRegistry_GetMatter (a matter body's cells)
#include "physics/matter_grid.h"      // MatterGrid_Get, MatterGrid_CellCount

// Fold an entity's size into the totals: its vertex count (and the largest on any one entity), its collider pieces and,
// for a matter body, its cells (those holding matter, the box they sit in, and the exposed faces).
static void Stats_AccumulateSize(EntityId id, int vertices, int pieces, StatsResult *out)
{
    out->vertices += vertices;
    out->collider_pieces += pieces;
    if (vertices > out->max_vertices) out->max_vertices = vertices;
    const MatterComponent *matter = EntityRegistry_GetMatter(id);
    const MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (grid)
    {
        out->matter_bodies++;
        out->matter_cells += grid->solid_count;
        out->matter_box_cells += MatterGrid_CellCount(grid);
        out->matter_faces += grid->face_count;
    }
}
// Fold one entity into the running totals. `speed_sum` and `angular_sum` are divided into the
// averages once the whole scope has been visited.
static void Stats_Accumulate(const Body2d *entity, StatsResult *out, float *speed_sum, float *angular_sum)
{
    float speed = sqrtf(entity->velocity.x*entity->velocity.x + entity->velocity.y*entity->velocity.y);

    out->total++;
    out->bodies_2d++;
    Stats_AccumulateSize(entity->id, (int)entity->surface.surface_vectors.count, entity->collider.piece_count, out);
    const bool asleep = (entity->status_flags & ENTITY_STATUS_FLAG_SLEEPING) != 0;
    if (asleep) out->sleeping++;
    *speed_sum += speed;
    *angular_sum += fabsf(entity->angular_velocity);
    if (speed > out->max_speed) out->max_speed = speed;

    // Static bodies (zero inverse mass, or flagged STATIC) and fixed ones (PINNED, e.g. a rotor) count as
    // static and are left out of the kinetic energy.
    if (entity->inverse_mass == 0.0f || (entity->constraints & (ENTITY_CONSTRAINT_PINNED | ENTITY_CONSTRAINT_STATIC)))
    {
        out->static_count++;
        return;
    }
    if (!asleep) out->awake++;
    out->kinetic_energy += 0.5f*entity->mass*speed*speed;
    if (entity->inverse_inertia != 0.0f)
    {
        out->kinetic_energy += 0.5f*entity->inertia*entity->angular_velocity*entity->angular_velocity;
    }
}

// The corners of a 3D body's collision shape: a box has 8, a hull prism twice its footprint's corners, a convex solid its
// own points; a sphere has none.
static int Stats_BodyVertexCount(const Body3d *body)
{
    int vertices = 0;
    for (int i = 0; i < body->piece_count; i++)
    {
        const Body3dPiece *piece = &body->pieces[i];
        switch (piece->shape)
        {
        case BODY3D_SHAPE_BOX:
            vertices += 8;
            break;
        case BODY3D_SHAPE_HULL:
            vertices += 2 * piece->hull_count;
            break;
        case BODY3D_SHAPE_CONVEX:
        {
            const Body3dConvex *convex = Body3dConvex_Get(piece->convex);
            vertices += convex ? convex->point_count : 0;
            break;
        }
        default:
            break; // A sphere has no corners
        }
    }
    return vertices;
}

// A 3D body's rotational kinetic energy, 0.5 * w . (I w). The body stores the inverse inertia in its own axes, so the
// spin is turned into them (by the transposed rotation), the inertia is the inverse of that, and the product is taken
// there. 0 for a body without inertia.
static float Stats_BodySpinEnergy(const Body3d *body)
{
    Basis3d inertia;
    if (!Basis3d_Invert(body->inv_inertia_local, &inertia))
    {
        return 0.0f;
    }
    const Vector3d spin = Basis3d_MultiplyVector(Basis3d_Transpose(Quaternion_ToBasis(body->orientation)),
                                                 body->angular_velocity);
    const Vector3d momentum = Basis3d_MultiplyVector(inertia, spin);
    return 0.5f * ((spin.x * momentum.x) + (spin.y * momentum.y) + (spin.z * momentum.z));
}

// Fold one 3D body into the running totals, counted as Stats_Accumulate counts a 2D body (a held body, with no
// inverse mass, is static). Its speed is the 3D one, and its vertices are its shape's corners.
static void Stats_AccumulateBody(const Body3d *body, StatsResult *out, float *speed_sum, float *angular_sum)
{
    const Vector3d v = body->linear_velocity;
    const float speed = sqrtf((v.x * v.x) + (v.y * v.y) + (v.z * v.z));
    const Vector3d w = body->angular_velocity;

    out->total++;
    out->bodies_3d++;
    Stats_AccumulateSize(body->id, Stats_BodyVertexCount(body), body->piece_count, out);
    if (body->asleep) out->sleeping++;
    *speed_sum += speed;
    *angular_sum += sqrtf((w.x * w.x) + (w.y * w.y) + (w.z * w.z));
    if (speed > out->max_speed) out->max_speed = speed;

    if (body->inv_mass == 0.0f)
    {
        out->static_count++;
        return;
    }
    if (!body->asleep) out->awake++;
    out->kinetic_energy += (0.5f * body->mass * speed * speed) + Stats_BodySpinEnergy(body);
}

// Fill `out` with the statistics of `scope` (zeroed first). One pass over the entities and the 3D bodies.
void Stats_Compute(StatsScope scope, StatsResult *out)
{
    float speed_sum = 0.0f;
    float angular_sum = 0.0f;
    memset(out, 0, sizeof(*out));

    if (scope == STATS_SCOPE_SELECTION)
    {
        // Resolve each selected entity ref through the universe; stale refs and non-entities are skipped.
        int count = SelectionSet_Count();
        for (int i = 0; i < count; i++)
        {
            TargetRef ref;
            if (!SelectionSet_Get(i, &ref) || ref.kind != TARGET_KIND_ENTITY) continue;
            const Body2d *entity = Universe_GetBody2d(&G_Universe, ref.as.entity, NULL);
            if (entity)
            {
                Stats_Accumulate(entity, out, &speed_sum, &angular_sum);
            }
            else
            {
                // Not a 2D body: a 3D body, when the id names one.
                const Body3d *body = World3d_GetBody(ref.as.entity, NULL);
                if (body) Stats_AccumulateBody(body, out, &speed_sum, &angular_sum);
            }
        }
    }
    else
    {
        // The context world's own objects only (nested worlds are separate worlds): a 2D world's entities, or a 3D
        // world's bodies.
        const World *context_world = UIState_GetContextWorld();
        const World2d *world = World_AsConst2d(context_world);
        const World3d *world_3d = World_AsConst3d(context_world);
        const Body2d *entity = NULL;
        if (world)
        {
            LArray_ForEach((LArray *)&world->bodies, Body2d *, entity)
            {
                Stats_Accumulate(entity, out, &speed_sum, &angular_sum);
            }
        }
        if (world_3d)
        {
            const Body3d *bodies = World3d_Bodies(world_3d);
            for (int i = 0; i < World3d_BodyCount(world_3d); i++)
            {
                Stats_AccumulateBody(&bodies[i], out, &speed_sum, &angular_sum);
            }
        }
    }

    out->dynamic_count = out->total - out->static_count;
    if (out->total > 0)
    {
        out->avg_linear_speed = speed_sum/(float)out->total;
        out->avg_angular_speed = angular_sum/(float)out->total;
    }
}
