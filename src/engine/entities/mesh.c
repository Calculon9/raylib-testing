/**********************************************************************************************
*
MESH COMPONENT MODULE (implementation)
*
**********************************************************************************************/
#include "entities/mesh.h"

#include <math.h>   // isfinite, fmodf
#include <stdio.h>  // snprintf

#include "common/log.h" // LOG_WARN

// Whether every component of v is finite.
static bool MeshVectorIsFinite(Vector3d v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

// Whether scale `scale` is usable: finite and above 0 on every axis.
static bool MeshScaleIsValid(Vector3d scale)
{
    return MeshVectorIsFinite(scale) && scale.x > 0.0f && scale.y > 0.0f && scale.z > 0.0f;
}

// The length of the component's clip in seconds, or 0 without one (or without its mesh).
static float ClipLength(const MeshComponent *component, bool *out_loop)
{
    RenderMesh mesh;
    if (component->clip < 0 || !MeshRegistry_Get(component->mesh_id, &mesh) || component->clip >= mesh.clip_count)
    {
        return 0.0f;
    }
    if (out_loop)
    {
        *out_loop = mesh.clips[component->clip].loop;
    }
    return mesh.clips[component->clip].length;
}

// Bring the time into the clip: round a looping one (0 .. length), else clamped to 0 .. length. Returns whether a
// clip that does not loop was clamped at an end.
static bool WrapClipTime(MeshComponent *component)
{
    bool loop = false;
    const float length = ClipLength(component, &loop);
    if (!(length > 0.0f))
    {
        component->time = 0.0f;
        return false;
    }
    if (loop)
    {
        component->time = fmodf(component->time, length);
        if (component->time < 0.0f)
        {
            component->time += length;
        }
        return false;
    }
    if (component->time <= 0.0f || component->time >= length)
    {
        component->time = (component->time <= 0.0f) ? 0.0f : length;
        return true;
    }
    return false;
}

MeshComponentParams MeshComponent_DefaultParams(void)
{
    return (MeshComponentParams){.path = "",
                                 .scale = {1.0f, 1.0f, 1.0f},
                                 .offset = {0.0f, 0.0f, 0.0f},
                                 .tint = {255, 255, 255, 255},
                                 .y_up = true,
                                 .clip = "",
                                 .time = 0.0f,
                                 .speed = 1.0f,
                                 .playing = false};
}

bool MeshComponent_Initialise(MeshComponent *component, const MeshComponentParams *params)
{
    if (!component || !params || !MeshScaleIsValid(params->scale) || !MeshVectorIsFinite(params->offset) ||
        !isfinite(params->time) || !isfinite(params->speed))
    {
        return false;
    }
    MeshId mesh_id = INVALID_MESH_ID;
    if (params->path[0] != '\0')
    {
        mesh_id = MeshRegistry_LoadOrGet(params->path);
        if (mesh_id == INVALID_MESH_ID)
        {
            return false; // The registry has logged why
        }
    }
    // The clip by name in the mesh's clips.
    int clip = -1;
    RenderMesh mesh;
    if (params->clip[0] != '\0')
    {
        clip = MeshRegistry_Get(mesh_id, &mesh) ? RenderMesh_FindClip(&mesh, params->clip) : -1;
        if (clip < 0)
        {
            LOG_WARN("Mesh '%s' has no clip '%s'; it is drawn at rest", params->path, params->clip);
        }
    }
    *component = (MeshComponent){.mesh_id = mesh_id,
                                 .scale = params->scale,
                                 .offset = params->offset,
                                 .tint = params->tint,
                                 .clip = clip,
                                 .time = params->time,
                                 .speed = params->speed,
                                 .y_up = params->y_up,
                                 .playing = params->playing && clip >= 0};
    WrapClipTime(component);
    return true;
}

bool MeshComponent_IsValid(const MeshComponent *component)
{
    return component && MeshScaleIsValid(component->scale) && MeshVectorIsFinite(component->offset) &&
           isfinite(component->time) && isfinite(component->speed);
}

bool MeshComponent_HasMesh(const MeshComponent *component)
{
    return component && component->mesh_id != INVALID_MESH_ID;
}

MeshComponentParams MeshComponent_ParamsOf(const MeshComponent *component)
{
    MeshComponentParams params = {.scale = component->scale,
                                  .offset = component->offset,
                                  .tint = component->tint,
                                  .y_up = component->y_up,
                                  .time = component->time,
                                  .speed = component->speed,
                                  .playing = component->playing};
    const char *path = MeshRegistry_GetPath(component->mesh_id);
    snprintf(params.path, sizeof params.path, "%s", path ? path : "");
    RenderMesh mesh;
    const bool has_clip = component->clip >= 0 && MeshRegistry_Get(component->mesh_id, &mesh) &&
                          component->clip < mesh.clip_count;
    snprintf(params.clip, sizeof params.clip, "%s", has_clip ? mesh.clips[component->clip].name : "");
    return params;
}

Vector3d MeshComponent_FileToBody(const MeshComponent *component, Vector3d file_vector)
{
    // A y-up file's forward is -z; turning it a quarter turn about x stands its y along the body's z.
    return component->y_up ? (Vector3d){file_vector.x, -file_vector.z, file_vector.y} : file_vector;
}

void MeshComponent_PlacePiece(const MeshComponent *component, const MeshSegmentPose *pose, Vector3d rest_offset,
                              Quaternion3d rest_orientation, Vector3d *out_offset, Quaternion3d *out_orientation)
{
    // The file-to-body turn as a rotation: a quarter turn about x for a y-up file (the swap in FileToBody), else none.
    const Quaternion3d file_to_body = component->y_up ? Quaternion_FromAxisAngle((Vector3d){1.0f, 0.0f, 0.0f}, PI * 0.5f)
                                                      : IDENTITY_QUATERNION;
    const Vector3d scale = component->scale;
    // The mesh point under the piece's centre, in the file's axes at rest: undo the offset, the scale and the turn.
    const Vector3d unscaled = {(rest_offset.x - component->offset.x) / scale.x, (rest_offset.y - component->offset.y) / scale.y,
                               (rest_offset.z - component->offset.z) / scale.z};
    const Vector3d file_point = Quaternion_RotateVector(Quaternion_Conjugate(file_to_body), unscaled);
    // Posed by the segment, then back into the body as the mesh is drawn (turned, scaled, offset).
    const Vector3d posed = VectorSum_3d(Quaternion_RotateVector(pose->rotation, file_point), pose->translation);
    const Vector3d turned = MeshComponent_FileToBody(component, posed);
    *out_offset = (Vector3d){(turned.x * scale.x) + component->offset.x, (turned.y * scale.y) + component->offset.y,
                             (turned.z * scale.z) + component->offset.z};
    // The segment's turn in the body's axes (conjugated by the file-to-body turn), after the piece's own.
    const Quaternion3d body_turn =
        Quaternion_Multiply(Quaternion_Multiply(file_to_body, pose->rotation), Quaternion_Conjugate(file_to_body));
    *out_orientation = Quaternion_Normalize(Quaternion_Multiply(body_turn, rest_orientation));
}

void MeshComponent_Advance(MeshComponent *component, float dt)
{
    if (!component || !component->playing || component->clip < 0)
    {
        return;
    }
    component->time += dt * component->speed;
    if (WrapClipTime(component))
    {
        component->playing = false; // A clip that does not loop holds its last pose
    }
}

void MeshComponent_Play(MeshComponent *component)
{
    if (!component || component->clip < 0)
    {
        return;
    }
    bool loop = false;
    const float length = ClipLength(component, &loop);
    // At the end it is heading for, a clip that does not loop starts over from the other end.
    if (!loop && component->speed >= 0.0f && component->time >= length)
    {
        component->time = 0.0f;
    }
    else if (!loop && component->speed < 0.0f && component->time <= 0.0f)
    {
        component->time = length;
    }
    component->playing = true;
}
