#version 330
//
// The sun's shadow pass: writes depth only (the depth buffer is the map). A (nearly) clear texel casts nothing, the same
// cut-off as lit_solid.fs, so a cut-out sprite's shadow has its shape.

in vec2 fragTexCoord;
in float fragAlpha;

uniform sampler2D texture0;

out vec4 finalColor; // Unused when the map has no colour attachment; kept so the program links on every driver

void main()
{
    if (texture(texture0, fragTexCoord).a * fragAlpha < 0.1)
    {
        discard;
    }
    finalColor = vec4(0.0);
}
