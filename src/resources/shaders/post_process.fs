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
uniform vec3 uPalette[16]; // Palette colours (RGB 0..1); only the first uPaletteSize are used
uniform float uPaletteSize; // Colours in the palette; < 2 means no palette (uLevels quantises instead)
uniform float uPaletteMode; // 0 = nearest colour, 1 = ramp (brightness along the palette)
// CRT effect strengths, each 0 = off (set from C: POSTFX_CRT_* in post_process.h):
//   x curve (barrel bulge, with rounded corners), y scanline darkening, z grille, w vignette.
uniform vec4 uCrt;

const float CRT_CORNER = 0.05; // Rounded screen corner radius (fraction of the screen), used with the curve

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

// The palette colour closest to `colour` (squared distance weighted towards green, as the eye is most sensitive to it).
// The loop bound must be a constant in GLSL ES 100, so it runs to 16 and stops at the palette size.
vec3 nearestPaletteColour(vec3 colour)
{
    vec3 best = uPalette[0];
    float best_distance = 1.0e9;
    for (int i = 0; i < 16; i++)
    {
        if (float(i) >= uPaletteSize)
        {
            break;
        }
        vec3 difference = (colour - uPalette[i]) * vec3(0.30, 0.59, 0.11);
        float squared = dot(difference, difference); // (not "distance": that is a built-in function)
        if (squared < best_distance)
        {
            best_distance = squared;
            best = uPalette[i];
        }
    }
    return best;
}

// Map brightness `t` (0..1) along the palette in list order, blending between neighbouring colours.
vec3 rampPaletteColour(float t)
{
    float position = clamp(t, 0.0, 1.0) * (uPaletteSize - 1.0);
    float lower = floor(min(position, uPaletteSize - 1.001)); // The last segment's lower colour at most
    float blend = position - lower;
    vec3 from = uPalette[0];
    vec3 to = uPalette[0];
    for (int i = 0; i < 16; i++)
    {
        // A loop index is the only index GLSL ES 100 allows into a uniform array, so the two colours are picked here.
        if (float(i) == lower)
        {
            from = uPalette[i];
        }
        if (float(i) == lower + 1.0)
        {
            to = uPalette[i];
        }
    }
    return mix(from, to, blend);
}

void main()
{
    // A CRT screen bulges: sample through a barrel distortion (the centre stays put, the edges are pulled in), and
    // black out what falls outside the rounded screen.
    vec2 uv = FRAG_TEXCOORD;
    float screen_mask = 1.0;
    if (uCrt.x > 0.0)
    {
        vec2 offset = uv - 0.5;
        uv = 0.5 + offset * (1.0 + uCrt.x * dot(offset, offset));
        vec2 corner = max(abs(uv - 0.5) - (0.5 - CRT_CORNER), 0.0);
        if (length(corner) > CRT_CORNER)
        {
            screen_mask = 0.0;
        }
    }

    // The texture is already at retro resolution (one texel = one retro pixel, enlarged with point
    // filtering by the caller), so no pixelation is needed here. The texel index drives the dither.
    vec4 colour = texture2D(texture0, uv);
    vec2 block = floor(uv * uTexSize);

    if (uPaletteSize >= 2.0)
    {
        // Palette styles: the Bayer threshold, scaled to about one step between palette colours, offsets the colour
        // before it is mapped, so areas between two palette colours turn into a dither pattern of both.
        float threshold = (bayer4(block) - 0.5) * uDither / (uPaletteSize - 1.0);
        if (uPaletteMode > 0.5)
        {
            float brightness = dot(colour.rgb, vec3(0.299, 0.587, 0.114));
            colour.rgb = rampPaletteColour(brightness + threshold);
        }
        else
        {
            colour.rgb = nearestPaletteColour(colour.rgb + vec3(threshold));
        }
    }
    else if (uLevels > 1.0)
    {
        // Ordered dithering: offset by a Bayer threshold before rounding to the nearest level, which
        // trades banding for the cross-hatch pattern of 8/16-bit hardware.
        float steps = uLevels - 1.0;
        float threshold = bayer4(block) - 0.5;
        colour.rgb = floor(colour.rgb * steps + 0.5 + threshold * uDither) / steps;
        colour.rgb = clamp(colour.rgb, 0.0, 1.0);
    }

    // The other CRT effects, each on its own. Scanlines and the grille follow WINDOW pixels (gl_FragCoord), not retro
    // pixels, as on a real tube.
    if (uCrt.y > 0.0 && mod(gl_FragCoord.y, 3.0) < 1.0)
    {
        colour.rgb *= 1.0 - uCrt.y;
    }
    if (uCrt.z > 0.0)
    {
        float column = mod(gl_FragCoord.x, 3.0);
        float g = uCrt.z;
        colour.rgb *= (column < 1.0)   ? vec3(1.0 + g, 1.0 - g, 1.0 - g)
                      : (column < 2.0) ? vec3(1.0 - g, 1.0 + g, 1.0 - g)
                                       : vec3(1.0 - g, 1.0 - g, 1.0 + g);
    }
    if (uCrt.w > 0.0)
    {
        vec2 from_centre = FRAG_TEXCOORD - 0.5;
        colour.rgb *= clamp(1.0 - dot(from_centre, from_centre) * uCrt.w, 0.0, 1.0);
    }
    // Outside the curved screen the colour goes to black but keeps its alpha, so a transparent part of a layer stays
    // transparent (a world drawn in its own layer does not paint over the others).
    colour.rgb = clamp(colour.rgb * screen_mask, 0.0, 1.0);

    OUT_COLOUR = colour;
}
