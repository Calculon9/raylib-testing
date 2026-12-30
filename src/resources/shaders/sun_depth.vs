#version 330
//
// The sun's shadow pass (gfx3d_raylib.c, Gfx3d_BeginSunShadow): every caster's triangles drawn from the sun into a depth
// map. uTransform carries a world-local position straight to the sun's clip space (no camera). The attribute names are
// the lit shader's, so the same vertex array feeds both.

in vec3 vertexPosition;
in vec2 vertexTexCoord;
in vec4 vertexColor;

uniform mat4 uTransform; // World-local to the sun's clip space
uniform mat4 uModel = mat4(1.0); // A retained mesh's own space to world-local; identity for the rest

out vec2 fragTexCoord;
out float fragAlpha;

void main()
{
    fragTexCoord = vertexTexCoord;
    fragAlpha = vertexColor.a;
    gl_Position = uTransform * (uModel * vec4(vertexPosition, 1.0));
}
