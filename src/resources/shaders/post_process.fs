// Retro render-style fragment shader (body only).
//
// post_process.c prepends the platform header (GLSL 330 desktop / GLSL ES 100 web), which declares
// the fragTexCoord input and defines the two placeholders used below:
//   FRAG_TEXCOORD - the interpolated texture coordinate
//   OUT_COLOUR    - the fragment colour output
// This keeps one shader body shared between both GLSL dialects.
//
// One render style's look (PostFxParams), applied in this order: pixels (snapping, aspect, soft sampling, chromatic
// aberration), the 2D view's light map (when the scene is lit), tone, colour, split tone, haze, edge lines, grain,
// levels and dither (or a palette), then the screen effects (pattern, mask, vignette; the warp bends where the image is
// read). Every setting at its neutral value leaves the image unchanged. The texture is the world drawn at retro
// resolution (uPixel.y texels per retro pixel each way), enlarged by the caller.

uniform sampler2D texture0;
// The 2D view's light map (system/light_map.h), stored at half scale (0.5 = unchanged, 1 = twice as bright), and where
// it lies: light map uv = uLightPlace.xy * texture uv + uLightPlace.zw (both with v up the screen). uLightOn 0: unlit.
uniform sampler2D uLightMap;
uniform vec4 uLightPlace;
uniform float uLightOn;
uniform vec2 uTexSize;   // Render texture size in texels
uniform float uLevels;   // Levels per colour channel; <= 1 disables quantising
uniform float uDither;   // Dither strength (0 = off, ~1 = one full level of noise)
uniform vec3 uPalette[16]; // Palette colours (RGB 0..1); only the first uPaletteSize are used
uniform float uPaletteSize; // Colours in the palette; < 2 means no palette (uLevels quantises instead)
uniform float uPaletteMode; // 0 = nearest colour, 1 = ramp (brightness along the palette)
// The screen effects (PostFxEffects in post_process.h), on top of the look, in WINDOW pixels:
uniform vec4 uPattern;    // type (0 none, 1 lines, 2 grid, 3 dots), spacing (px), thickness (px), darkness
uniform vec4 uScreen;     // pattern angle (radians), mask type (0 columns, 1 slots), mask width (px), mask strength
uniform vec4 uVignette;   // strength, radius, falloff (power), roundness (0 the screen's shape, 1 a circle)
uniform vec2 uWarp;       // curve (barrel bulge), corner radius (fraction of the screen)
uniform vec4 uDots;       // gap darkness (0 = off), dot size (fraction of the retro pixel), dot roundness (0 square, 1 circle),
                          // window pixels per texel (the layer's enlargement)
// The rest of the look, packed four to a vec4 (post_process_raylib.c, SetLookUniforms):
uniform vec4 uPixel;      // pixel aspect, texels per retro pixel, chromatic aberration, soft (1) / sharp (0)
uniform vec4 uTone;       // exposure (stops), brightness, contrast, gamma
uniform vec4 uTone2;      // toe, shoulder, saturation, vibrance
uniform vec4 uColour;     // hue (radians), temperature, tint, split strength
uniform vec4 uShadow;     // shadow colour, split balance
uniform vec4 uHighlight;  // highlight colour, haze strength
uniform vec4 uHazeColour; // haze colour, quantise (0 colour, 1 brightness)
uniform vec4 uLevelsRgb;  // red, green, blue levels (<= 1: uLevels), grain colour (0 mono, 1 colour)
uniform vec4 uDitherSet;  // type (0 bayer2, 1 bayer4, 2 bayer8, 3 noise, 4 halftone, 5 lines, 6 crosshatch),
                          // scale (retro pixels per cell), rate (changes per second), angle (radians)
uniform vec4 uEdge;       // edge colour, edge strength
uniform vec4 uFinish;     // edge threshold, grain, grain size, grain rate (new patterns per second, 0 = static)
uniform float uTime;      // Seconds since start
uniform float uDitherGrid; // 0: dither cells of retro pixels; 1: of window pixels (a fine pattern inside big pixels)

const float PATTERN_PERIOD = 4.0; // Retro pixels between halftone dots, lines and hatching (times the dither scale)
const vec3 LUMA = vec3(0.2126, 0.7152, 0.0722);

// ---- Patterns -------------------------------------------------------------------------------------------------

// 2x2 Bayer matrix [[0,2],[3,1]] / 4, evaluated arithmetically because GLSL ES 100 has no array initialisers.
// The raw index in [0, 1) (0, 1/4, 2/4, 3/4); the dither functions below centre it.
float bayer2Raw(vec2 p)
{
    p = mod(p, 2.0);
    return (p.x * 2.0 + p.y * 3.0 - p.x * p.y * 4.0) / 4.0;
}

// Larger Bayer indices, each built from the 2x2 one: the fine pattern weighted by the coarse position (the classic
// recursive construction, so bayer4Raw is the familiar [[0,8,2,10],[12,4,14,6],[3,11,1,9],[15,7,13,5]] / 16).
float bayer4Raw(vec2 p)
{
    return (4.0 * bayer2Raw(p) + bayer2Raw(floor(p / 2.0))) / 4.0;
}

float bayer8Raw(vec2 p)
{
    return (4.0 * bayer2Raw(p) + bayer4Raw(floor(p / 2.0))) / 4.0;
}

// Bayer thresholds for an n x n grid: the index plus half of one of its n^2 steps, so the values sit in the middle of
// their steps and average exactly 0.5 (without it a 2x2 grid averages 0.375 and darkens every dithered colour by an
// eighth of a level).
float bayer2(vec2 p) { return bayer2Raw(p) + 0.5 / 4.0; }
float bayer4(vec2 p) { return bayer4Raw(p) + 0.5 / 16.0; }
float bayer8(vec2 p) { return bayer8Raw(p) + 0.5 / 64.0; }

// Interleaved gradient noise: an even, irregular threshold per cell, cheap and texture-free. In [0, 1). It is a
// structured pattern (faint diagonal order), so it must never be slid a fixed step per frame: that shows as a wave.
float noise(vec2 p)
{
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

// A white-noise hash of a 3D point (no sine, so it behaves the same on every GPU). In [0, 1). With the frame number as
// one coordinate it gives fresh, unrelated values each frame (grain), unlike moving one 2D pattern.
float hash3(vec3 p)
{
    p = fract(p * 0.1031);
    p += dot(p, p.zyx + 31.32);
    return fract((p.x + p.y) * p.z);
}

// A random offset for animation step `frame`, so an animated pattern jumps somewhere new each step instead of sliding.
vec2 frameJump(float frame)
{
    return floor(vec2(hash3(vec3(frame, 1.0, 7.0)), hash3(vec3(frame, 3.0, 11.0))) * 256.0);
}

// `p` turned by `angle` radians.
vec2 rotate(vec2 p, float angle)
{
    float c = cos(angle);
    float s = sin(angle);
    return vec2(c * p.x - s * p.y, s * p.x + c * p.y);
}

// The golden ratio's fraction: added to every Bayer threshold once per change (wrapped round 1), the most evenly spread
// sequence of offsets, so no two nearby changes look alike.
const float GOLDEN_FRACTION = 0.6180340;

// The dither threshold (0 .. 1) of cell `cell` (a retro pixel, or a window pixel on the screen grid). Low thresholds
// round down first, so the halftone, lines and crosshatch patterns (low at their centres) grow dark marks as the colour
// darkens. With a rate the pattern changes that many times a second:
// - BAYER stays where it is and its thresholds are turned round instead (every cell's threshold plus the same amount,
//   wrapped round 1: temporal dithering). The set of thresholds stays evenly spread, so each colour keeps exactly its
//   share of raised pixels, but WHICH pixels are raised changes: the dots blink in place. Moving the grid instead, by a
//   step or even to a random place, reads as the pattern shuffling about (the eye pairs the new grid with the nearest
//   match of the old one and sees motion).
// - NOISE and the drawn patterns jump to a random place each change (never a fixed slide, which shows as a wave).
float ditherThreshold(vec2 cell)
{
    float type = uDitherSet.x;
    float scale = max(uDitherSet.y, 1.0);
    float frame = (uDitherSet.z > 0.0) ? floor(uTime * uDitherSet.z) : 0.0;
    vec2 jump = (uDitherSet.z > 0.0) ? frameJump(mod(frame, 1024.0)) : vec2(0.0);
    vec2 p = floor(cell / scale);
    // The turn in whole steps of the grid's n^2 thresholds, so the turned thresholds are the same set in another order
    // (their average stays exactly 0.5: no brightness pulse from change to change).
    float turn = fract(mod(frame, 1024.0) * GOLDEN_FRACTION);
    if (type < 0.5) { return fract(bayer2(p) + floor(turn * 4.0) / 4.0); }
    if (type < 1.5) { return fract(bayer4(p) + floor(turn * 16.0) / 16.0); }
    if (type < 2.5) { return fract(bayer8(p) + floor(turn * 64.0) / 64.0); }
    if (type < 3.5) { return noise(p + jump); }

    // The drawn patterns jump too: to a random place within their period (0 .. PATTERN_PERIOD cells), not a slide.
    vec2 q = rotate(cell / scale + jump * (PATTERN_PERIOD / 256.0), uDitherSet.w) / PATTERN_PERIOD;
    if (type < 4.5) { return length(fract(q) - 0.5) * 1.41421; }   // Halftone: distance from the dot centre
    if (type < 5.5) { return abs(fract(q.y) - 0.5) * 2.0; }         // Lines: distance from the line
    return min(abs(fract(q.x + q.y) - 0.5), abs(fract(q.x - q.y) - 0.5)) * 2.0; // Crosshatch: the nearer line
}

// ---- Palette ----------------------------------------------------------------------------------------------------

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

// ---- Pixels -----------------------------------------------------------------------------------------------------

// Texels per retro pixel along x and y: the block, widened or heightened by the pixel aspect.
vec2 blockSize()
{
    float aspect = max(uPixel.x, 0.01);
    return uPixel.y * vec2(max(aspect, 1.0), max(1.0 / aspect, 1.0));
}

// The colour of retro pixel `cell`. Sharp: its first texel (the texture is point filtered). Soft: the average of every
// texel drawn for it. One smoothly filtered (bilinear) sample at a point on the texel lattice already averages the 2 x 2
// texels round it, which is the whole block at a pixel aspect of 1 (a 2 x 2 block, one tap, at its centre). A pixel
// aspect other than 1 makes the block wider or taller (up to 8 texels on that side), so the block is split into as many
// equal parts as it holds 2-texel spans and each part is sampled at its own centre; reading only the block's centre
// would average just the middle two texels and ignore the rest.
vec4 sampleCell(vec2 cell)
{
    vec2 block = blockSize();
    vec2 origin = cell * block;
    if (uPixel.w <= 0.5)
    {
        return texture2D(texture0, (origin + vec2(0.5)) / uTexSize);
    }
    // Taps each way: one per two texels of the block, at least one (the small subtraction keeps an exact multiple of
    // two from rounding up).
    vec2 taps = max(ceil(block * 0.5 - vec2(0.0001)), vec2(1.0));
    vec4 sum = vec4(0.0);
    // Constant loop bounds (4 taps is the most an aspect of 4 or 1/4 needs), so the GLSL ES 100 build accepts it.
    for (int j = 0; j < 4; j++)
    {
        if (float(j) >= taps.y)
        {
            break;
        }
        for (int i = 0; i < 4; i++)
        {
            if (float(i) >= taps.x)
            {
                break;
            }
            vec2 centre = origin + block * (vec2(float(i), float(j)) + 0.5) / taps;
            sum += texture2D(texture0, centre / uTexSize);
        }
    }
    return sum / (taps.x * taps.y);
}

// The retro pixel under texture coordinate `uv`.
vec2 cellAt(vec2 uv)
{
    return floor(uv * uTexSize / blockSize());
}

// ---- Tone and colour --------------------------------------------------------------------------------------------

// `c` turned `angle` radians round the grey axis of the colour cube (keeps brightness, moves hue).
vec3 hueShift(vec3 c, float angle)
{
    const vec3 axis = vec3(0.57735);
    float cosine = cos(angle);
    return c * cosine + cross(axis, c) * sin(angle) + axis * dot(axis, c) * (1.0 - cosine);
}

// Exposure, white balance, brightness, contrast, gamma, toe and shoulder, saturation, vibrance, hue, then split tone.
vec3 grade(vec3 c)
{
    c *= exp2(uTone.x);
    c *= vec3(1.0 + 0.25 * uColour.y, 1.0 - 0.25 * uColour.z, 1.0 - 0.25 * uColour.y);
    c += uTone.y;
    c = (c - 0.5) * (1.0 + uTone.z) + 0.5;
    c = pow(max(c, 0.0), vec3(1.0 / max(uTone.w, 0.01)));

    // Toe and shoulder: cubic bends that keep black and white fixed and change the slope at each end.
    vec3 x = clamp(c, 0.0, 1.0);
    x -= uTone2.x * 2.0 * x * (1.0 - x) * (1.0 - x);
    x += uTone2.y * 2.0 * x * x * (1.0 - x);
    c = x;

    float luma = dot(c, LUMA);
    c = mix(vec3(luma), c, 1.0 + uTone2.z);
    float chroma = max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));
    c = mix(vec3(luma), c, 1.0 + uTone2.w * (1.0 - clamp(chroma, 0.0, 1.0)));
    c = hueShift(c, uColour.x);

    if (uColour.w > 0.0)
    {
        // Split tone: only each colour's hue (its difference from its own grey) is added, more so the stronger.
        float weight = smoothstep(0.0, 1.0, clamp(dot(c, LUMA) + uShadow.w * 0.5, 0.0, 1.0));
        vec3 shadow_shift = uShadow.rgb - vec3(dot(uShadow.rgb, LUMA));
        vec3 highlight_shift = uHighlight.rgb - vec3(dot(uHighlight.rgb, LUMA));
        c += mix(shadow_shift, highlight_shift, weight) * uColour.w * 2.0;
    }
    return clamp(c, 0.0, 1.0);
}

// ---- Levels -----------------------------------------------------------------------------------------------------

// `value` stepped to `levels` levels, offset by the dither threshold first.
float stepLevels(float value, float levels, float threshold)
{
    float steps = levels - 1.0;
    return floor(value * steps + 0.5 + threshold * uDither) / steps;
}

// Levels (per channel or by brightness), or the palette, with the dither threshold `threshold` (centred on 0).
vec3 quantise(vec3 c, float threshold)
{
    if (uPaletteSize >= 2.0)
    {
        // Palette styles: the threshold, scaled to about one step between palette colours, offsets the colour before
        // it is mapped, so areas between two palette colours turn into a pattern of both.
        float offset = threshold * uDither / (uPaletteSize - 1.0);
        if (uPaletteMode > 0.5)
        {
            return rampPaletteColour(dot(c, vec3(0.299, 0.587, 0.114)) + offset);
        }
        return nearestPaletteColour(c + vec3(offset));
    }
    if (uHazeColour.w > 0.5)
    {
        // Brightness only: step the brightness and scale the colour to it, so the hue stays smooth.
        if (uLevels <= 1.0)
        {
            return c;
        }
        float luma = dot(c, LUMA);
        float stepped = clamp(stepLevels(luma, uLevels, threshold), 0.0, 1.0);
        return clamp(c * (stepped / max(luma, 0.0001)), 0.0, 1.0);
    }
    // Each channel on its own: its own levels if set, else the common levels.
    vec3 levels = vec3(uLevelsRgb.r > 1.0 ? uLevelsRgb.r : uLevels, uLevelsRgb.g > 1.0 ? uLevelsRgb.g : uLevels,
                       uLevelsRgb.b > 1.0 ? uLevelsRgb.b : uLevels);
    if (levels.r > 1.0) { c.r = stepLevels(c.r, levels.r, threshold); }
    if (levels.g > 1.0) { c.g = stepLevels(c.g, levels.g, threshold); }
    if (levels.b > 1.0) { c.b = stepLevels(c.b, levels.b, threshold); }
    return clamp(c, 0.0, 1.0);
}

void main()
{
    // Warp: a CRT screen bulges, so sample through a barrel distortion (the centre stays put, the edges are pulled in),
    // and black out what falls outside the screen with its rounded corners.
    vec2 uv = FRAG_TEXCOORD;
    float screen_mask = 1.0;
    if (uWarp.x > 0.0)
    {
        vec2 offset = uv - 0.5;
        uv = 0.5 + offset * (1.0 + uWarp.x * dot(offset, offset));
        vec2 corner = max(abs(uv - 0.5) - (0.5 - uWarp.y), 0.0);
        if (length(corner) > uWarp.y)
        {
            screen_mask = 0.0;
        }
    }

    // Pixels: the retro pixel under this point, and its colour (red and blue from cells pulled apart toward the edges
    // when there is chromatic aberration). A layer without a retro style (uPixel.y 0: screen effects only, or
    // supersampled) is read as it is, so its smooth filtering still averages a supersampled target.
    vec2 cell = floor(uv * uTexSize);
    vec4 colour;
    if (uPixel.y > 0.0)
    {
        cell = cellAt(uv);
        colour = sampleCell(cell);
        if (uPixel.z > 0.0)
        {
            vec2 spread = (uv - 0.5) * uPixel.z * 0.02;
            colour.r = sampleCell(cellAt(uv + spread)).r;
            colour.b = sampleCell(cellAt(uv - spread)).b;
        }
    }
    else
    {
        colour = texture2D(texture0, uv);
    }

    // Lighting (the 2D view's light map, when the scene is lit): the light at this retro pixel's centre (so a retro
    // pixel keeps one colour), or at this point for a layer without retro pixels, decoded from half scale. Applied
    // first, as light falls on the scene before any camera look, and before the levels so lit colours land on them.
    if (uLightOn > 0.5)
    {
        vec2 light_uv = (uPixel.y > 0.0) ? (cell + 0.5) * blockSize() / uTexSize : uv;
        colour.rgb = clamp(colour.rgb * 2.0 * texture2D(uLightMap, uLightPlace.xy * light_uv + uLightPlace.zw).rgb,
                           0.0, 1.0);
    }

    // Tone, colour and split tone, then haze toward the top of the screen (texture y runs up the screen).
    vec3 c = grade(colour.rgb);
    if (uHighlight.w > 0.0)
    {
        float height = clamp(uv.y, 0.0, 1.0);
        c = mix(c, uHazeColour.rgb, uHighlight.w * height * height);
    }

    // Edge lines: where brightness changes sharply between neighbouring retro pixels (in the source, before grading).
    if (uEdge.w > 0.0 && uPixel.y > 0.0)
    {
        float left = dot(sampleCell(cell - vec2(1.0, 0.0)).rgb, LUMA);
        float right = dot(sampleCell(cell + vec2(1.0, 0.0)).rgb, LUMA);
        float down = dot(sampleCell(cell - vec2(0.0, 1.0)).rgb, LUMA);
        float up = dot(sampleCell(cell + vec2(0.0, 1.0)).rgb, LUMA);
        float gradient = length(vec2(right - left, up - down));
        float line = smoothstep(uFinish.x, uFinish.x + 0.05, gradient) * uEdge.w;
        c = mix(c, uEdge.rgb, line);
    }

    // Grain: noise per grain cell, a new pattern uFinish.w times a second (0: one fixed pattern, as on paper or a lens).
    if (uFinish.y > 0.0)
    {
        // White noise per grain cell and pattern step (wrapped so the hash keeps its float precision): each new pattern
        // is unrelated speckle with no direction, as film grain is.
        vec2 grain_cell = floor(cell / max(uFinish.z, 1.0));
        float grain_frame = (uFinish.w > 0.0) ? mod(floor(uTime * uFinish.w), 1024.0) : 0.0;
        vec3 grain = (uLevelsRgb.w > 0.5)
                         ? vec3(hash3(vec3(grain_cell, grain_frame)), hash3(vec3(grain_cell + 31.0, grain_frame)),
                                hash3(vec3(grain_cell + 67.0, grain_frame)))
                         : vec3(hash3(vec3(grain_cell, grain_frame)));
        c = clamp(c + (grain - 0.5) * uFinish.y, 0.0, 1.0);
    }

    // Levels and dither (or the palette), LAST of the look's colour changes: everything above (the lighting, grading,
    // haze, edge lines and grain) is reduced with the image, so every pixel of the look lands on a level or a palette
    // colour. Only the screen effects below (a tube's pattern, mask and vignette) sit on top of it. The threshold's cell
    // is the retro pixel, or with the screen grid the window pixel this fragment covers (gl_FragCoord), so a big retro
    // pixel of one colour gets a fine pattern across it, as the PS1 dithered at its output resolution.
    vec2 dither_cell = (uDitherGrid > 0.5) ? floor(gl_FragCoord.xy) : cell;
    c = quantise(c, ditherThreshold(dither_cell) - 0.5);
    colour.rgb = c;

    // Dots (a dot-matrix or LED display): each retro pixel is a lit dot on a dark ground. The distance from the cell's
    // centre is measured in texels (the cell is blockSize() texels, wider or taller at a pixel aspect other than 1), as
    // the blend between the square (Chebyshev) and round (Euclidean) distance, so one roundness setting turns a square
    // dot into a circle. The dot's edge is one window pixel wide (uDots.w window pixels cover a texel), so it is smooth
    // whatever the retro pixel size.
    if (uDots.x > 0.0 && uPixel.y > 0.0)
    {
        vec2 block = blockSize();
        vec2 from_centre = (fract(uv * uTexSize / block) - 0.5) * block;
        float distance_to_centre = mix(max(abs(from_centre.x), abs(from_centre.y)), length(from_centre), uDots.z);
        float radius = 0.5 * min(block.x, block.y) * uDots.y;
        float lit = clamp((radius - distance_to_centre) * max(uDots.w, 1.0) + 0.5, 0.0, 1.0); // Edge: one window pixel
        colour.rgb *= mix(1.0, lit, uDots.x);
    }
    // The screen effects, each on its own. The pattern and the mask follow WINDOW pixels (gl_FragCoord), not retro
    // pixels, as on a real tube.

    // Pattern: lines, a grid or dots, turned by the pattern angle, darkening what they cover. Lines at angle 0 are
    // scanlines: one row (the thickness) in every `spacing` rows. At angle 0 the turn leaves the coordinates exact.
    if (uPattern.x > 0.5 && uPattern.w > 0.0)
    {
        float turn_sin = sin(uScreen.x);
        float turn_cos = cos(uScreen.x);
        vec2 p = vec2(turn_cos * gl_FragCoord.x + turn_sin * gl_FragCoord.y,
                      turn_cos * gl_FragCoord.y - turn_sin * gl_FragCoord.x);
        vec2 phase = mod(p, uPattern.y); // 0 .. spacing each way within the pattern's cell
        bool covered;
        if (uPattern.x < 1.5)
        {
            covered = phase.y < uPattern.z; // Lines
        }
        else if (uPattern.x < 2.5)
        {
            covered = phase.x < uPattern.z || phase.y < uPattern.z; // Grid: lines both ways
        }
        else
        {
            covered = length(phase - 0.5 * uPattern.y) < 0.5 * uPattern.z; // Dots at each cell's centre
        }
        if (covered)
        {
            colour.rgb *= 1.0 - uPattern.w;
        }
    }

    // Mask: columns `width` pixels wide favouring red, green and blue in turn (an aperture grille). Slots shift the
    // columns along by one every band of 2 x width rows and darken the row between bands (a slot mask).
    if (uScreen.w > 0.0)
    {
        float width = max(uScreen.z, 1.0);
        float column = floor(gl_FragCoord.x / width);
        bool slots = uScreen.y > 0.5;
        if (slots)
        {
            column += floor(gl_FragCoord.y / (2.0 * width));
        }
        float which = mod(column, 3.0);
        float g = uScreen.w;
        colour.rgb *= (which < 1.0)   ? vec3(1.0 + g, 1.0 - g, 1.0 - g)
                      : (which < 2.0) ? vec3(1.0 - g, 1.0 + g, 1.0 - g)
                                      : vec3(1.0 - g, 1.0 - g, 1.0 + g);
        if (slots && mod(gl_FragCoord.y, 2.0 * width) < 1.0)
        {
            colour.rgb *= 1.0 - g;
        }
    }

    // Vignette: darkens with the distance from the centre beyond the radius, raised to the falloff (2 is the classic
    // soft fade; a high strength and a low falloff give a hard porthole). Roundness 0 follows the screen's shape (an
    // oval on a wide screen), 1 makes a circle.
    if (uVignette.x > 0.0)
    {
        vec2 from_centre = FRAG_TEXCOORD - 0.5;
        from_centre.x *= mix(1.0, uTexSize.x / max(uTexSize.y, 1.0), uVignette.w);
        float beyond = max(length(from_centre) - uVignette.y, 0.0);
        colour.rgb *= clamp(1.0 - uVignette.x * pow(beyond, uVignette.z), 0.0, 1.0);
    }
    // Outside the curved screen the colour goes to black but keeps its alpha, so a transparent part of a layer stays
    // transparent (a world drawn in its own layer does not paint over the others).
    colour.rgb = clamp(colour.rgb * screen_mask, 0.0, 1.0);

    OUT_COLOUR = colour;
}
