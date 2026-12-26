#version 330
//
// Lit solids (gfx2d_raylib.c, Gfx2d_BeginLitSolid): the walls and outline edges of an extruded solid, lit per pixel.
// Each vertex carries its window pixel, the projective w of the point (the camera's perspective divide), the point's
// world-local position and its surface's outward normal, so the fragment shader knows where on the wall each pixel is
// and which way it faces.

in vec3 vertexPosition; // x, y: window pixel; z: the projective w of the point (> 0)
in vec2 vertexTexCoord;
in vec4 vertexColor;
in vec3 vertexWorld;    // World-local x, y and height above the ground
in vec3 vertexNormal;   // Outward unit normal of the face (for an outline edge: of the faces either side)

uniform mat4 mvp;

out vec2 fragTexCoord;
out vec4 fragColor;
out vec3 fragWorld;
out vec3 fragNormal;

void main()
{
    fragTexCoord = vertexTexCoord;
    fragColor = vertexColor;
    fragWorld = vertexWorld;
    fragNormal = vertexNormal;
    // Scaling the whole clip position by w leaves the pixel where it is (the GPU divides by w again), but makes the GPU
    // interpolate the outputs perspective-correctly, so world positions and texture coordinates are exact across a
    // face seen in perspective. Depth is not tested, so z is 0.
    vec4 clip = mvp * vec4(vertexPosition.xy, 0.0, 1.0);
    gl_Position = vec4(clip.xy, 0.0, 1.0) * vertexPosition.z;
}
