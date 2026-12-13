#include "system/entities/mesh_animation_system.h"
#include <math.h> // fabsf
#include "entities/entity_registry.h"
#include "world/world.h"
#include "world/world3d.h" // A 3D world's bodies

void MeshAnimationSystem_UpdateWorld3d(World2d *world, float delta_time)
{
    if (!world || !world->world3d || delta_time <= 0.0f)
    {
        return;
    }
    // Each body's mesh (when it has one) by its id, as the launcher system walks a world's bodies.
    for (int i = 0; i < World3d_BodyCount(world->world3d); i++)
    {
        MeshComponent_Advance(EntityRegistry_GetMesh(World3d_Bodies(world->world3d)[i].id), delta_time);
    }
}

// Whether two placements are the same to within a hair (so a held pose does not count as a move).
static bool SamePlacement(const Body3dPiecePlacement *a, const Body3dPiecePlacement *b)
{
    const float near = 1e-6f;
    return fabsf(a->offset.x - b->offset.x) < near && fabsf(a->offset.y - b->offset.y) < near &&
           fabsf(a->offset.z - b->offset.z) < near && fabsf(a->orientation.x - b->orientation.x) < near &&
           fabsf(a->orientation.y - b->orientation.y) < near && fabsf(a->orientation.z - b->orientation.z) < near &&
           fabsf(a->orientation.w - b->orientation.w) < near;
}

// Place the pieces of `body` that follow segments of its mesh at the mesh's current pose (the others at rest), or
// clear its placement when none follows a segment of a loaded mesh.
static void PlaceBodyPieces(Body3d *body)
{
    const MeshComponent *mesh = EntityRegistry_GetMesh(body->id);
    RenderMesh loaded;
    bool follows = false;
    if (mesh && MeshRegistry_Get(mesh->mesh_id, &loaded))
    {
        for (int p = 0; p < body->piece_count; p++)
        {
            follows = follows || (body->pieces[p].follows_segment && body->pieces[p].segment < loaded.segment_count);
        }
    }
    if (!follows)
    {
        body->placed = false;
        return;
    }

    // The segments' pose in the current clip (the rest pose without one), as the mesh is drawn.
    MeshSegmentPose poses[MESH_MAX_SEGMENTS];
    RenderMesh_Pose(&loaded, mesh->clip, mesh->time, poses);
    bool moved = !body->placed;
    for (int p = 0; p < body->piece_count; p++)
    {
        const Body3dPiece *piece = &body->pieces[p];
        Body3dPiecePlacement placement = {piece->offset, piece->orientation};
        if (piece->follows_segment && piece->segment < loaded.segment_count)
        {
            MeshComponent_PlacePiece(mesh, &poses[piece->segment], piece->offset, piece->orientation, &placement.offset,
                                     &placement.orientation);
        }
        moved = moved || !SamePlacement(&placement, &body->placements[p]);
        body->placements[p] = placement;
    }
    body->placed = true;
    // A sleeping body whose pieces moved is woken, so it is solved against what its pieces now touch (bodies around a
    // static one are woken by the solver's own rules: pressed into, or left with nothing under them).
    if (moved && body->asleep)
    {
        Body3d_Wake(body);
    }
}

void MeshAnimationSystem_PlaceWorld3d(World2d *world)
{
    if (!world || !world->world3d)
    {
        return;
    }
    for (int i = 0; i < World3d_BodyCount(world->world3d); i++)
    {
        PlaceBodyPieces(&World3d_Bodies(world->world3d)[i]);
    }
}
