#version 330
//
// Lines in 3D (line3d.vs): the line's own colour, unlit, as the 2D view draws outlines and grid lines.

in vec4 fragColor;

out vec4 finalColor;

void main()
{
    finalColor = fragColor;
}
