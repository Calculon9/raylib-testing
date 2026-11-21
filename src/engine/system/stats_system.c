/**********************************************************************************************
*
STATS SYSTEM MODULE (implementation)
*
**********************************************************************************************/
#include "system/stats_system.h"

#include <math.h>
#include <string.h>

#include "physics/newtonoid.h"
#include "system/ui_system.h"
#include "world/universe.h"
#include "world/world.h"

// Fold one entity into the running totals. `speed_sum` and `angular_sum` are divided into the
// averages once the whole scope has been visited.
static void Stats_Accumulate(const Newtonoid2d *entity, StatsResult *out, float *speed_sum, float *angular_sum)
{
    float speed = sqrtf(entity->velocity.x*entity->velocity.x + entity->velocity.y*entity->velocity.y);

    out->total++;
    out->vertices += entity->surface.surface_vectors.count;
    if (entity->status_flags & ENTITY_STATUS_FLAG_SLEEPING) out->sleeping++;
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
    out->kinetic_energy += 0.5f*entity->mass*speed*speed;
    if (entity->inverse_inertia != 0.0f)
    {
        out->kinetic_energy += 0.5f*entity->inertia*entity->angular_velocity*entity->angular_velocity;
    }
}

// Fill `out` with the statistics of `scope` (zeroed first). One pass over the entities.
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
            const Newtonoid2d *entity = Universe_GetEntityByID(&G_Universe, ref.as.entity, NULL);
            if (entity) Stats_Accumulate(entity, out, &speed_sum, &angular_sum);
        }
    }
    else
    {
        // The context world's own objects only (nested worlds are separate World2d instances).
        const World2d *world = UIState_GetContextWorld();
        const Newtonoid2d *entity = NULL;
        LArray_ForEach((LArray *)&world->objects, Newtonoid2d *, entity)
        {
            Stats_Accumulate(entity, out, &speed_sum, &angular_sum);
        }
    }

    out->dynamic_count = out->total - out->static_count;
    if (out->total > 0)
    {
        out->avg_linear_speed = speed_sum/(float)out->total;
        out->avg_angular_speed = angular_sum/(float)out->total;
    }
}
