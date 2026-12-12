/**********************************************************************************************
*
MESH FIELDS MODULE (implementation)
*
**********************************************************************************************/
#include "system/ui/mesh_fields.h"

#include <math.h>   // fminf, fmaxf
#include <stdio.h>  // snprintf
#include <string.h> // strcmp

#include "colour/colour.h"             // Colour_ParseText / Colour_FormatText
#include "entities/entity_registry.h"  // EntityRegistry_GetMesh
#include "system/ui/body3d_fields.h"   // Body3dFields_SelectedBody, Body3dFields_Resize

// The fields of the card, as binding keys.
typedef enum MeshField
{
    MESH_FIELD_PATH = 0, // The OBJ file ("" = none: the body draws its shape)
    MESH_FIELD_SCALE,    // Per body axis
    MESH_FIELD_OFFSET,   // Body-local
    MESH_FIELD_TINT      // As text ("#RRGGBB" or a name, Colour_ParseText)
} MeshField;

// Text of the string fields (the query hands out a pointer into these).
static char s_path_text[MESH_REGISTRY_PATH_MAX];
static char s_tint_text[16];

// The selected body's mesh component, or NULL when the primary is not a body or has none.
static MeshComponent *SelectedMesh(void)
{
    const Body3d *body = Body3dFields_SelectedBody();
    return (body && body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetMesh(body->id) : NULL;
}

// Read one field of the selected body's mesh; BIND_NONE without one (the card is hidden then).
static BindingValue MeshFields_Query(int key)
{
    const MeshComponent *mesh = SelectedMesh();
    if (!mesh)
    {
        return (BindingValue){.type = BIND_NONE};
    }
    switch ((MeshField)key)
    {
    case MESH_FIELD_PATH:
    {
        const char *path = MeshRegistry_GetPath(mesh->mesh_id);
        snprintf(s_path_text, sizeof s_path_text, "%s", path ? path : "");
        return (BindingValue){.type = BIND_STRING, .as.s = s_path_text};
    }
    case MESH_FIELD_SCALE:
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = mesh->scale};
    case MESH_FIELD_OFFSET:
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = mesh->offset};
    case MESH_FIELD_TINT:
        Colour_FormatText(mesh->tint, s_tint_text, sizeof s_tint_text);
        return (BindingValue){.type = BIND_STRING, .as.s = s_tint_text};
    default:
        return (BindingValue){.type = BIND_NONE};
    }
}

// Apply an edit to the selected body's mesh: the component is made again from its params with the field changed
// (MeshComponent_Initialise validates it and loads a new path), so a refused value leaves it as it was and the field
// reverts. False for a wrong type, a refused value or no mesh.
static bool MeshFields_Write(int key, BindingValue value)
{
    MeshComponent *mesh = SelectedMesh();
    if (!mesh)
    {
        return false;
    }
    MeshComponentParams params = MeshComponent_ParamsOf(mesh);
    switch ((MeshField)key)
    {
    case MESH_FIELD_PATH:
        if (value.type != BIND_STRING || !value.as.s || strlen(value.as.s) >= sizeof params.path)
        {
            return false;
        }
        snprintf(params.path, sizeof params.path, "%s", value.as.s);
        break;
    case MESH_FIELD_SCALE:
    case MESH_FIELD_OFFSET:
        if (value.type != BIND_VECTOR3D)
        {
            return false;
        }
        *(key == MESH_FIELD_SCALE ? &params.scale : &params.offset) = value.as.v3;
        break;
    case MESH_FIELD_TINT:
        if (value.type != BIND_STRING || !Colour_ParseText(value.as.s, &params.tint))
        {
            return false;
        }
        break;
    default:
        return false;
    }
    MeshComponent rebuilt;
    if (!MeshComponent_Initialise(&rebuilt, &params))
    {
        return false;
    }
    *mesh = rebuilt;
    return true;
}

UIBinding MeshFields_ResolveBinding(const char *binding_string)
{
    static const struct
    {
        const char *name;
        MeshField key;
        BindingValueType type;
    } bindings[] = {
        {"sm.mesh.path", MESH_FIELD_PATH, BIND_STRING},
        {"sm.mesh.scale", MESH_FIELD_SCALE, BIND_VECTOR3D},
        {"sm.mesh.offset", MESH_FIELD_OFFSET, BIND_VECTOR3D},
        {"sm.mesh.tint", MESH_FIELD_TINT, BIND_STRING},
    };
    for (size_t i = 0; binding_string && i < sizeof bindings / sizeof bindings[0]; i++)
    {
        if (!strcmp(binding_string, bindings[i].name))
        {
            return (UIBinding){
                .kind = UI_BIND_SRC_QUERY,
                .query = MeshFields_Query,
                .query_key = (int)bindings[i].key,
                .value_type = bindings[i].type,
                .write = MeshFields_Write,
                .write_key = (int)bindings[i].key,
            };
        }
    }
    return (UIBinding){.kind = UI_BIND_SRC_NONE};
}

int MeshFields_QueryYUp(int key)
{
    (void)key;
    const MeshComponent *mesh = SelectedMesh();
    return (mesh && mesh->y_up) ? 1 : 0;
}

bool MeshFields_ToggleYUp(void)
{
    MeshComponent *mesh = SelectedMesh();
    if (!mesh)
    {
        return false;
    }
    mesh->y_up = !mesh->y_up; // Only the drawing reads it, so no rebuild is needed
    return true;
}

bool MeshFields_FitBody(void)
{
    Body3d *body = Body3dFields_SelectedBody();
    MeshComponent *mesh = SelectedMesh();
    RenderMesh loaded;
    if (!body || !mesh || !MeshRegistry_Get(mesh->mesh_id, &loaded))
    {
        return false;
    }
    // The mesh's box in the body's axes: each corner of its file-axes box turned, scaled and offset as it is drawn.
    Vector3d low = {INFINITY, INFINITY, INFINITY};
    Vector3d high = {-INFINITY, -INFINITY, -INFINITY};
    for (int corner = 0; corner < 8; corner++)
    {
        Vector3d file_point = {(corner & 1) ? loaded.bounds_max.x : loaded.bounds_min.x,
                               (corner & 2) ? loaded.bounds_max.y : loaded.bounds_min.y,
                               (corner & 4) ? loaded.bounds_max.z : loaded.bounds_min.z};
        Vector3d p = MeshComponent_FileToBody(mesh, file_point);
        p = (Vector3d){(p.x * mesh->scale.x) + mesh->offset.x, (p.y * mesh->scale.y) + mesh->offset.y,
                       (p.z * mesh->scale.z) + mesh->offset.z};
        low = (Vector3d){fminf(low.x, p.x), fminf(low.y, p.y), fminf(low.z, p.z)};
        high = (Vector3d){fmaxf(high.x, p.x), fmaxf(high.y, p.y), fmaxf(high.z, p.z)};
    }
    Vector3d size = VectorDiff_3d(high, low);
    if (body->shape == BODY3D_SHAPE_SPHERE)
    {
        float largest = fmaxf(size.x, fmaxf(size.y, size.z));
        size = (Vector3d){largest, largest, largest};
    }
    if (!Body3dFields_Resize(body, size))
    {
        return false;
    }
    // Centre the mesh's box on the body's centre (the shape is centred on it), by moving the offset.
    Vector3d centre = VectorScale_3d(VectorSum_3d(low, high), 0.5f);
    mesh->offset = VectorDiff_3d(mesh->offset, centre);
    return true;
}
