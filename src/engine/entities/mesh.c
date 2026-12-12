/**********************************************************************************************
*
MESH COMPONENT MODULE (implementation)
*
**********************************************************************************************/
#include "entities/mesh.h"

#include <math.h>   // isfinite
#include <stdio.h>  // snprintf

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

MeshComponentParams MeshComponent_DefaultParams(void)
{
    return (MeshComponentParams){.path = "",
                                 .scale = {1.0f, 1.0f, 1.0f},
                                 .offset = {0.0f, 0.0f, 0.0f},
                                 .tint = {255, 255, 255, 255},
                                 .y_up = true};
}

bool MeshComponent_Initialise(MeshComponent *component, const MeshComponentParams *params)
{
    if (!component || !params || !MeshScaleIsValid(params->scale) || !MeshVectorIsFinite(params->offset))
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
    *component = (MeshComponent){.mesh_id = mesh_id,
                                 .scale = params->scale,
                                 .offset = params->offset,
                                 .tint = params->tint,
                                 .y_up = params->y_up};
    return true;
}

bool MeshComponent_IsValid(const MeshComponent *component)
{
    return component && MeshScaleIsValid(component->scale) && MeshVectorIsFinite(component->offset);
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
                                  .y_up = component->y_up};
    const char *path = MeshRegistry_GetPath(component->mesh_id);
    snprintf(params.path, sizeof params.path, "%s", path ? path : "");
    return params;
}

Vector3d MeshComponent_FileToBody(const MeshComponent *component, Vector3d file_vector)
{
    // A y-up file's forward is -z; turning it a quarter turn about x stands its y along the body's z.
    return component->y_up ? (Vector3d){file_vector.x, -file_vector.z, file_vector.y} : file_vector;
}
