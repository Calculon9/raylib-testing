#version 330
//
// Matter cells in the 2D view (world_renderer.c, DrawMatterLook2d): a matter entity's cell look, drawn over its top. The
// texture coordinates count cells (a quad from cell 37 three cells wide runs 37 .. 40), so the texture repeats once per
// cell and the whole part of the coordinates names this pixel's cell. Its hash (0 .. 1) brightens or darkens the cell
// by up to half of uCellVariety, as the 3D view's lit_solid.fs does, fading out where a cell is near a pixel on screen so
// far surfaces do not shimmer. Used with raylib's default vertex shader.
in vec2 fragTexCoord;
in vec4 fragColor;
uniform sampler2D texture0;
uniform vec4 colDiffuse;
uniform float uCellVariety; // 0 .. 1
out vec4 finalColor;
void main()
{
    vec4 texel = texture(texture0, fragTexCoord);
    finalColor = texel * fragColor * colDiffuse;
    vec2 cell = floor(fragTexCoord);
    float hash = fract(sin(dot(cell, vec2(12.9898, 78.233))) * 43758.5453);
    vec2 per_pixel = fwidth(fragTexCoord); // Cells crossed per screen pixel
    float fade = clamp(2.0 - (4.0 * max(per_pixel.x, per_pixel.y)), 0.0, 1.0);
    finalColor.rgb *= 1.0 + (uCellVariety * (hash - 0.5) * fade);
}
