#version 330
//
// Lit solids in 3D (gfx3d_raylib.c, the 3D view): every surface of a world drawn as real 3D geometry with a depth
// buffer. Each vertex is a world-local position (z up) and its surface's outward normal; uTransform carries it to clip
// space (the camera's projection and the frame's pixel transform), so the GPU does the perspective and the depth
// test. The fragment shader is the 2D view's lit_solid.fs, which lights per pixel from fragWorld and fragNormal.

in vec3 vertexPosition; // World-local x, y and height
in vec2 vertexTexCoord;
in vec4 vertexColor;
in vec3 vertexNormal;   // Outward unit normal of the face

uniform mat4 uTransform; // World-local to clip space
uniform mat4 uModel = mat4(1.0); // A retained mesh's own space to world-local (rotation and translation); identity for the rest
uniform float uDepthPull; // Clip depth (of 2) the surface is drawn nearer by: 0, or a hair for shadow marks on the ground

out vec2 fragTexCoord;
out vec4 fragColor;
out vec3 fragWorld;
out vec3 fragNormal;

void main()
{
    fragTexCoord = vertexTexCoord;
    fragColor = vertexColor;
    vec4 world = uModel * vec4(vertexPosition, 1.0); // A rigid placement, so the normal turns with its rotation part alone
    fragWorld = world.xyz;
    fragNormal = mat3(uModel) * vertexNormal;
    gl_Position = uTransform * world;
    // The pull is in depth after the divide by w, so it is scaled by w here (the GPU divides it back out).
    gl_Position.z -= uDepthPull * gl_Position.w;
}
