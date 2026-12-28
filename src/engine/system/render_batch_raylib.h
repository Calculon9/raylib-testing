/**********************************************************************************************
*
RENDER BATCH (raylib, internal)
*
The parts the raylib backends' batched shaders share: the lit solids of the 2D view, and the lit surfaces and lines of
the 3D view each compile a shader pair, keep one interleaved vertex buffer with its vertex array, and the two lit ones
upload the same SceneLight. Internal to the *_raylib.c files, which are the only ones that see raylib.
*
**********************************************************************************************/
#ifndef RENDER_BATCH_RAYLIB_H
#define RENDER_BATCH_RAYLIB_H

#include <stdbool.h>
#include "raylib.h"
#include "rlgl.h"
#include "entities/light.h"      // SceneLight, SCENE_MAX_POINT_LIGHTS
#include "render_image_raylib.h" // RenderImage_ShaderLoaded / DiscardShader

// One vertex attribute of an interleaved buffer: the shader's location for it (negative when the shader has none, which
// leaves it unset), its component count, its type (RL_FLOAT or RL_UNSIGNED_BYTE) and its byte offset in the vertex.
typedef struct RenderBatchAttribute
{
    int location;
    int components;
    int type;
    int offset;
} RenderBatchAttribute;

// Compile the shader pair into `*out_shader`. True only when it really compiled and holds `required_name`, as a
// vertex attribute when `required_is_attribute` and as a uniform otherwise (the check that the file is the one expected,
// as a half-written file under hot reload may compile without it). A failed shader is discarded and `*out_shader` is left
// alone, so the caller keeps running on the one it has.
static inline bool RenderBatch_Compile(const char *vertex_path, const char *fragment_path, const char *required_name,
                                       bool required_is_attribute, Shader *out_shader)
{
    Shader fresh = LoadShader(vertex_path, fragment_path);
    const int required = !RenderImage_ShaderLoaded(fresh)  ? -1
                         : required_is_attribute          ? GetShaderLocationAttrib(fresh, required_name)
                                                          : GetShaderLocation(fresh, required_name);
    if (required < 0)
    {
        RenderImage_DiscardShader(fresh);
        return false;
    }
    *out_shader = fresh;
    return true;
}

// Release the running shader, vertex buffer and vertex array when `ready` (a reload replaces them: the attribute
// locations come from the shader, so the old array cannot be kept for a new shader). Does nothing when not ready.
static inline void RenderBatch_Unload(bool ready, Shader shader, unsigned int vertex_array, unsigned int vertex_buffer)
{
    if (ready)
    {
        rlUnloadVertexArray(vertex_array);
        rlUnloadVertexBuffer(vertex_buffer);
        UnloadShader(shader);
    }
}

// Make the vertex array and its dynamic vertex buffer (`buffer_bytes` large, vertices `stride` bytes apart) and set up
// each attribute in `attributes`. Colours (RL_UNSIGNED_BYTE) are read as 0..1 (normalised); the rest are plain floats.
static inline void RenderBatch_BuildVertexArray(unsigned int *out_vertex_array, unsigned int *out_vertex_buffer,
                                                int buffer_bytes, int stride, const RenderBatchAttribute *attributes,
                                                int attribute_count)
{
    *out_vertex_array = rlLoadVertexArray();
    rlEnableVertexArray(*out_vertex_array);
    *out_vertex_buffer = rlLoadVertexBuffer(NULL, buffer_bytes, true);
    for (int i = 0; i < attribute_count; i++)
    {
        if (attributes[i].location >= 0)
        {
            rlSetVertexAttribute((unsigned int)attributes[i].location, attributes[i].components, attributes[i].type,
                                 attributes[i].type == RL_UNSIGNED_BYTE, stride, attributes[i].offset);
            rlEnableVertexAttribute((unsigned int)attributes[i].location);
        }
    }
    rlDisableVertexArray();
}

// Where a lit shader keeps the lighting uniforms (locations from GetShaderLocation; the same names in the 2D and 3D shaders).
typedef struct RenderBatchLightUniforms
{
    int toward_sun, sun_strength, sun_ambient, bands, ambient, light_count, lights, light_colours, light_dirs, light_cones;
} RenderBatchLightUniforms;

// Set a lit shader's lighting uniforms from `light` (the shader must be enabled): the sun's direction, strength and
// ambient, the shade bands, the ambient colour and the point lights, packed as the shader's arrays (position, radius and
// height in one vec4, colour x intensity and falloff in another, a spot light's direction and cone in two more; at most\n// SCENE_MAX_POINT_LIGHTS).
static inline void RenderBatch_UploadSceneLight(const SceneLight *light, const RenderBatchLightUniforms *uniforms)
{
    float lights[SCENE_MAX_POINT_LIGHTS][4] = {0};
    float colours[SCENE_MAX_POINT_LIGHTS][4] = {0}; // rgb = colour x intensity, w = the light's falloff
    float directions[SCENE_MAX_POINT_LIGHTS][4] = {0}; // xyz = a spot light's cone direction
    float cones[SCENE_MAX_POINT_LIGHTS][4] = {0};      // x = cos(its half-angle), -2 for a point light (no cone); y = cos(its inner edge)
    int light_count = light->point_count < SCENE_MAX_POINT_LIGHTS ? light->point_count : SCENE_MAX_POINT_LIGHTS;
    for (int i = 0; i < light_count; i++)
    {
        const ScenePointLight *point = &light->points[i];
        lights[i][0] = point->position.x;
        lights[i][1] = point->position.y;
        lights[i][2] = point->radius;
        lights[i][3] = point->height;
        colours[i][0] = point->red;
        colours[i][1] = point->green;
        colours[i][2] = point->blue;
        colours[i][3] = point->falloff;
        directions[i][0] = point->direction.x;
        directions[i][1] = point->direction.y;
        directions[i][2] = point->direction.z;
        cones[i][0] = point->spot ? point->cone_outer_cos : -2.0f;
        cones[i][1] = point->cone_inner_cos;
    }
    float toward_sun[2] = {light->toward_sun.x, light->toward_sun.y};
    float ambient[3] = {light->ambient_red, light->ambient_green, light->ambient_blue};
    rlSetUniform(uniforms->toward_sun, toward_sun, RL_SHADER_UNIFORM_VEC2, 1);
    rlSetUniform(uniforms->sun_strength, &light->strength, RL_SHADER_UNIFORM_FLOAT, 1);
    rlSetUniform(uniforms->sun_ambient, &light->ambient, RL_SHADER_UNIFORM_FLOAT, 1);
    rlSetUniform(uniforms->bands, &light->shade_bands, RL_SHADER_UNIFORM_INT, 1);
    rlSetUniform(uniforms->ambient, ambient, RL_SHADER_UNIFORM_VEC3, 1);
    rlSetUniform(uniforms->light_count, &light_count, RL_SHADER_UNIFORM_INT, 1);
    rlSetUniform(uniforms->lights, lights, RL_SHADER_UNIFORM_VEC4, SCENE_MAX_POINT_LIGHTS);
    rlSetUniform(uniforms->light_colours, colours, RL_SHADER_UNIFORM_VEC4, SCENE_MAX_POINT_LIGHTS);
    rlSetUniform(uniforms->light_dirs, directions, RL_SHADER_UNIFORM_VEC4, SCENE_MAX_POINT_LIGHTS);
    rlSetUniform(uniforms->light_cones, cones, RL_SHADER_UNIFORM_VEC4, SCENE_MAX_POINT_LIGHTS);
}

#endif // RENDER_BATCH_RAYLIB_H
