// Retro render-style fragment shader (body only).
//
// post_process.c prepends the platform header (GLSL 330 desktop / GLSL ES 100 web), which declares
// the fragTexCoord input and defines the two placeholders used below:
//   FRAG_TEXCOORD - the interpolated texture coordinate
//   OUT_COLOUR    - the fragment colour output
// This keeps one shader body shared between both GLSL dialects.

uniform sampler2D texture0;
uniform vec2 uTexSize;   // Render texture size in pixels
uniform float uLevels;   // Levels per colour channel; <= 1 disables quantising
uniform float uDither;   // Ordered dither strength (0 = off, ~1 = one full level of noise)

// 2x2 Bayer matrix [[0,2],[3,1]] / 4, evaluated arithmetically because GLSL ES 100 has no
// array initialisers.
float bayer2(vec2 p)
{
    p = mod(p, 2.0);
    return (p.x * 2.0 + p.y * 3.0 - p.x * p.y * 4.0) / 4.0;
}

// 4x4 Bayer threshold built from the 2x2 one: fine pattern weighted by the coarse position.
// Result is in [0, 1).
float bayer4(vec2 p)
{
    return (4.0 * bayer2(p) + bayer2(floor(p / 2.0))) / 4.0;
}

void main()
{
    // The texture is already at retro resolution (one texel = one retro pixel, enlarged with point
    // filtering by the caller), so no pixelation is needed here. The texel index drives the dither.
    vec4 colour = texture2D(texture0, FRAG_TEXCOORD);
    vec2 block = floor(FRAG_TEXCOORD * uTexSize);

    if (uLevels > 1.0)
    {
        // Ordered dithering: offset by a Bayer threshold before rounding to the nearest level, which
        // trades banding for the cross-hatch pattern of 8/16-bit hardware.
        float steps = uLevels - 1.0;
        float threshold = bayer4(block) - 0.5;
        colour.rgb = floor(colour.rgb * steps + 0.5 + threshold * uDither) / steps;
        colour.rgb = clamp(colour.rgb, 0.0, 1.0);
    }

    OUT_COLOUR = colour;
}
