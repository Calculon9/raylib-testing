#version 330
//
// Lit solids (gfx2d_raylib.c, Gfx_BeginLitSolid): per-pixel lighting of an extruded solid's walls and outline edges,
// from the world's sun, its ambient light (darkness) and its point lights. The light map leaves walls alone, so this is
// all the light a wall gets. A point light shines from its height (Lighting_PointLightHeight), as for its shadows.

in vec2 fragTexCoord;
in vec4 fragColor; // The surface colour: the wall's fill or texture tint, or the outline colour
in vec3 fragWorld; // World-local x, y and height of this pixel
in vec3 fragNormal; // Outward normal of the surface (a face's, or an edge's faces' average)

uniform sampler2D texture0;
uniform int uMode;              // 0: wall face, 1: outline edge (rim light)
uniform vec2 uTowardSun;        // Unit vector toward the sun (0 with no sun)
uniform float uSunStrength;     // Extra brightness of a wall facing the sun
uniform float uSunAmbient;      // Brightness of a wall facing away from the sun
uniform int uBands;             // Cel shading tones; below 2 = smooth
uniform vec3 uAmbient;          // The world's ambient light per channel (1 = no darkness)
uniform int uLightCount;        // Point lights used below (SCENE_MAX_POINT_LIGHTS at most)
uniform vec4 uLights[8];        // Point light: x, y (world-local), radius, height above the ground
uniform vec3 uLightColours[8];  // Point light: colour x intensity

out vec4 finalColor;

const float WALL_GAIN = 0.6;   // A wall facing a light brightens by this x amount x the light's colour
const float WALL_SHADOW = 0.3; // A wall facing away darkens by this x amount x the light's mean brightness
const float RIM_GAIN = 0.8;    // An outline facing a light moves toward the light's colour by this x amount

// Snap a light amount down to steps of 1 / bands (keeping its sign) when cel shading is on.
float SnapToBands(float amount)
{
    if (uBands < 2)
    {
        return amount;
    }
    float bands = float(uBands);
    return sign(amount) * floor(abs(amount) * bands) / bands;
}

// How much a light reaches this pixel (1 at the light, 0 at its radius) and the unit direction to it; 0 when out of reach.
float LightReach(int i, out vec3 direction)
{
    vec3 to_light = vec3(uLights[i].xy - fragWorld.xy, uLights[i].w - fragWorld.z);
    float gap = length(to_light);
    direction = gap > 0.00001 ? to_light / gap : vec3(0.0);
    return gap < uLights[i].z ? 1.0 - (gap / uLights[i].z) : 0.0;
}

void main()
{
    // The surface's outward normal (re-normalised: interpolation shortens it between differing vertex normals).
    vec3 normal = length(fragNormal) > 0.00001 ? normalize(fragNormal) : vec3(0.0, 0.0, 1.0);

    if (uMode == 1)
    {
        // Outline edge: lit by the lights it faces, so it is brightest where it is nearest and squarest to a light.
        vec3 rim = vec3(0.0);
        for (int i = 0; i < uLightCount; i++)
        {
            vec3 direction;
            float amount = SnapToBands(LightReach(i, direction) * dot(normal, direction));
            rim += uLightColours[i] * max(amount, 0.0);
        }
        finalColor = vec4(min(fragColor.rgb + (RIM_GAIN * rim), vec3(1.0)), fragColor.a);
        return;
    }

    // The sun: a wall gets its ambient, plus its strength where it faces the sun; an upward face blends toward full
    // brightness (the roof's plain colour). With cel shading the shade snaps to tones between ambient and full.
    float horizontal = length(normal.xy);
    float sun_facing = horizontal > 0.000001 ? dot(normal.xy, uTowardSun) / horizontal : 0.0;
    float side = uSunAmbient + (uSunStrength * max(sun_facing, 0.0));
    float shade = side + ((1.0 - side) * max(normal.z, 0.0));
    float range = 1.0 - uSunAmbient;
    if (uBands >= 2 && range > 0.0001)
    {
        float bands = float(uBands);
        float band = min(floor(clamp((shade - uSunAmbient) / range, 0.0, 1.0) * bands), bands - 1.0);
        shade = uSunAmbient + (range * (band / (bands - 1.0)));
    }

    // The world's darkness, then each point light by how near it is and how squarely the wall faces it.
    vec3 light = shade * uAmbient;
    vec3 lit = vec3(0.0);
    float shadow = 0.0;
    for (int i = 0; i < uLightCount; i++)
    {
        vec3 direction;
        float amount = SnapToBands(LightReach(i, direction) * dot(normal, direction));
        lit += uLightColours[i] * max(amount, 0.0);
        shadow += max(-amount, 0.0) * ((uLightColours[i].r + uLightColours[i].g + uLightColours[i].b) / 3.0);
    }
    light = max(light + (WALL_GAIN * lit) - vec3(WALL_SHADOW * shadow), vec3(0.0));

    vec4 texel = texture(texture0, fragTexCoord);
    finalColor = vec4(texel.rgb * fragColor.rgb * light, texel.a * fragColor.a);
    // A (nearly) clear texel is not drawn at all, so in the 3D view, where surfaces write depth, a sprite's transparent
    // corners do not hide what is behind them. (The 2D view writes no depth, so there it looks the same.)
    if (finalColor.a < 0.1)
    {
        discard;
    }
}
