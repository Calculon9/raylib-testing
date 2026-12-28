/**********************************************************************************************
*
PLAYER TARGET MODULE (implementation)
*
**********************************************************************************************/
#include "system/player_target.h"
#include <math.h>
#include "entities/entity_flags.h"
#include "entities/entity_registry.h" // EntityRegistry_GetExtrusion (a 2D body's height)
#include "physics/body2d.h"
#include "system/ui/panel_shared.h"   // PanelShared_PrimaryOfKind
#include "world/universe.h"           // G_Universe, Universe_GetBody2d
#include "world/world3d.h"            // World3d_GetBody, Body3d
#define PLAYER_MIN_EYE_HEIGHT 0.5f  // A 2D body with no height (flat) still sees from this far above its base
EntityId PlayerTarget_Selected(void)
{
    TargetRef ref;
    if (!PanelShared_PrimaryOfKind(TARGET_KIND_ENTITY, &ref))
    {
        return INVALID_ENTITY_ID;
    }
    PlayerTarget target;
    return PlayerTarget_Find(ref.as.entity, &target) ? ref.as.entity : INVALID_ENTITY_ID;
}
bool PlayerTarget_Find(EntityId id, PlayerTarget *out)
{
    *out = (PlayerTarget){0};
    if (id == INVALID_ENTITY_ID)
    {
        return false;
    }
    World3d *world3d = NULL;
    Body3d *body3d = World3d_GetBody(id, &world3d);
    if (body3d && world3d)
    {
        // The eye rises from the body's centre by a share of its top (its own z is kept upright).
        Vector3d low, high;
        Body3d_LocalBounds(body3d, &low, &high);
        out->world = &world3d->base;
        out->world3d = world3d;
        out->body3d = body3d;
        out->base = body3d->position;
        out->top = high.z;
        out->reach = Body3d_BoundingRadius(body3d);
        return true;
    }
    EntityId world_id = INVALID_ENTITY_ID;
    Body2d *body2d = Universe_GetBody2d(&G_Universe, id, &world_id);
    World *world = body2d ? Universe_GetWorldById(&G_Universe, world_id) : NULL;
    if (!body2d || !world)
    {
        return false;
    }
    // The eye rises from the body's base by a share of its extruded height, at least a minimum so a flat body still sees.
    const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(id);
    out->world = world;
    out->body2d = body2d;
    out->base = (Vector3d){body2d->anchor_position.x, body2d->anchor_position.y, body2d->z};
    out->top = extrusion ? extrusion->height : 0.0f;
    out->min_eye = PLAYER_MIN_EYE_HEIGHT;
    out->reach = body2d->radius;
    return true;
}
Vector3d PlayerTarget_Head(const PlayerTarget *target, float eye_share)
{
    return (Vector3d){target->base.x, target->base.y, target->base.z + fmaxf(target->top * eye_share, target->min_eye)};
}
bool PlayerTarget_CanMove(const PlayerTarget *target)
{
    if (target->body3d)
    {
        return target->body3d->inv_mass > 0.0f;
    }
    return target->body2d && target->body2d->inverse_mass > 0.0f &&
           !(target->body2d->constraints & (ENTITY_CONSTRAINT_PINNED | ENTITY_CONSTRAINT_STATIC));
}
void PlayerTarget_Drive(const PlayerTarget *target, Vector3d wish_velocity, Vector3d forward_local, float blend)
{
    const bool moving = (wish_velocity.x != 0.0f) || (wish_velocity.y != 0.0f);
    const bool facing = (forward_local.x * forward_local.x) + (forward_local.y * forward_local.y) > 0.25f;
    if (target->body3d)
    {
        Body3d *body = target->body3d;
        if (moving)
        {
            Body3d_Wake(body);
        }
        body->linear_velocity.x += (wish_velocity.x - body->linear_velocity.x) * blend;
        body->linear_velocity.y += (wish_velocity.y - body->linear_velocity.y) * blend;
        // Upright, facing the heading with its own +x forward (the engine's convention; a mesh turns itself to match).
        if (facing)
        {
            const float yaw = atan2f(forward_local.y, forward_local.x);
            body->orientation = Quaternion_FromAxisAngle((Vector3d){0.0f, 0.0f, 1.0f}, yaw);
        }
        body->angular_velocity = ZERO_VECTOR_3D;
        return;
    }
    Body2d *entity = target->body2d;
    if (!entity)
    {
        return;
    }
    if (moving)
    {
        Body2d_Wake(entity);
    }
    entity->velocity.x += (wish_velocity.x - entity->velocity.x) * blend;
    entity->velocity.y += (wish_velocity.y - entity->velocity.y) * blend;
    // Facing the heading with its local +x forward, as a 3D body does and a launcher fires; the basis is rebuilt from the angle.
    if (facing)
    {
        entity->rotation = atan2f(forward_local.y, forward_local.x);
        Body2d_SyncRotation(entity);
    }
    entity->angular_velocity = 0.0f;
}