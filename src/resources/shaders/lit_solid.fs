#version 330
//
// Lit solids (gfx2d_raylib.c, Gfx2d_BeginLitSolid): per-pixel lighting of an extruded solid's walls and outline edges,
// from the world's sun, its ambient light (darkness) and its point lights. The light map leaves walls alone, so this is
// all the light a wall gets. A point light shines from its height (Lighting_PointLightHeight), as for its shadows. In the 3D
// view a point light may also have a shadow map (PointVisibility), which cuts its share where something blocks it.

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
uniform vec4 uLightColours[8];  // Point light: rgb = colour x intensity, w = falloff (0 straight line .. 1 soft curve)
uniform vec4 uLightDirs[8];     // Spot light: xyz = the unit direction its cone points (world-local)
uniform vec4 uLightCones[8];    // Spot light: x = cos(the cone's half-angle) (-2 = no cone, a point light), y = cos(its inner edge)

// The 3D view's sun (gfx3d_raylib.c is the only file that sets these; the 2D view leaves them all 0, so it runs the
// original shading below unchanged).
uniform int uSunModel;          // 0: the flat sun (the 2D view). 1: the sun has an elevation (the 3D view)
uniform vec2 uSunElevation;     // (cos, sin) of the sun's elevation above the horizon
uniform int uSunShadow;         // 1: look the sun's shadow map up for this draw
uniform sampler2D uShadowMap;   // The sun's depth map (unit 1), read as plain depth and compared by hand
uniform mat4 uShadowMatrix;     // World-local to the sun's clip space
uniform vec4 uShadowParams;     // x: map size in texels, y: map depth per texel of ground, z: wall normal offset (local units), w: slope bias clamp

// The 3D view's point-light shadow maps (gfx3d_raylib.c is the only file that sets these; the 2D view leaves them all 0, so
// no light there has a map and the loop below is the original). One depth atlas holds six 90 degree faces (a cube) for each
// mapped light; the constants and the face table come from world/point_shadow.h, so map and lookup agree.
uniform sampler2D uPointShadowMap;  // The atlas (unit 2), read as plain depth and compared by hand
uniform int uPointShadowSlot[8];    // Per light (as uLights): 0 = no map, else the light's atlas slot + 1
uniform vec4 uPointShadowParams;    // x: face size in texels, y: guard texels, z: near plane, w: wall normal offset in texels
uniform vec4 uPointShadowBias;      // x: constant bias in texels, y: slope factor, z: slope clamp in texels
uniform vec2 uPointShadowAtlas;     // The atlas size in texels
uniform vec3 uPointShadowAxes[18];  // Per face: right, up, forward (three entries each)

uniform float uCellVariety; // Matter cells' brightness variety (the 3D view sets it per matter draw; 0 everywhere else)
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
// The falloff blends the straight line 1 - t (0, how lights always looked) with the soft curve (1 - t^2)^2 (1: a rounded
// core that eases to zero at the radius), t being the distance as a fraction of the radius. The same rule as
// Lighting_FalloffReach on the CPU (the 2D light map's pool).
float LightReach(int i, out vec3 direction)
{
    vec3 to_light = vec3(uLights[i].xy - fragWorld.xy, uLights[i].w - fragWorld.z);
    float gap = length(to_light);
    direction = gap > 0.00001 ? to_light / gap : vec3(0.0);
    if (gap >= uLights[i].z)
    {
        return 0.0;
    }
    float t = gap / uLights[i].z;
    float soft = 1.0 - (t * t);
    float reach = mix(1.0 - t, soft * soft, uLightColours[i].w);
    // A spot light shines only inside its cone: full brightness inside the inner edge, none beyond the outer, a smoothstep
    // between (LightCone_Factor on the CPU, the 2D light map's pool). `direction` runs to the light, so the way from the
    // light to this pixel is its negative.
    if (uLightCones[i].x > -1.5)
    {
        float outer = uLightCones[i].x;
        float inner = uLightCones[i].y;
        float cone = clamp((dot(-direction, uLightDirs[i].xyz) - outer) / max(inner - outer, 0.00001), 0.0, 1.0);
        reach *= cone * cone * (3.0 - (2.0 * cone));
    }
    return reach;
}

// How much of the sun reaches this pixel: 1 = all, 0 = blocked by something nearer the sun in the shadow map. The four
// map texels round the point are each compared on their own and weighted bilinearly, so an edge is one texel wide.
float SunVisibility(vec3 normal)
{
    vec3 to_sun = vec3(uTowardSun * uSunElevation.x, uSunElevation.y);
    float facing = dot(normal, to_sun);
    // Slope of the surface to the light: the depth difference between neighbouring map texels grows with it.
    float tan_angle = sqrt(max(1.0 - (facing * facing), 0.0)) / max(facing, 0.05);
    // Walls (and the sides of bodies) are pushed out horizontally so a wall edge-on to the sun does not shadow itself;
    // flat tops are left alone (the depth bias below handles them without lifting a shadow off the ground).
    vec3 offset = vec3(normal.xy, 0.0) * uShadowParams.z;
    vec3 coord = ((uShadowMatrix * vec4(fragWorld + offset, 1.0)).xyz * 0.5) + 0.5;
    if (any(lessThan(coord, vec3(0.0))) || any(greaterThan(coord, vec3(1.0))))
    {
        return 1.0; // Outside the map: lit
    }
    // The bias: one texel of ground along the light, widened by the slope (the 1.5 covers the filter's diagonal taps).
    float reference = coord.z - (uShadowParams.y * (1.0 + (1.5 * min(tan_angle, uShadowParams.w))));
    vec2 texel = (coord.xy * uShadowParams.x) - 0.5;
    vec2 base = floor(texel);
    vec2 weight = texel - base;
    float lit = 0.0;
    for (int y = 0; y < 2; y++)
    {
        for (int x = 0; x < 2; x++)
        {
            float depth = textureLod(uShadowMap, (base + vec2(float(x), float(y)) + 0.5) / uShadowParams.x, 0.0).r;
            lit += (reference <= depth ? 1.0 : 0.0) * (x == 0 ? 1.0 - weight.x : weight.x) *
                   (y == 0 ? 1.0 - weight.y : weight.y);
        }
    }
    return lit;
}

// The cube face a light-to-pixel offset lands on: its major axis, in the order +X, -X, +Y, -Y, +Z, -Z (a tie goes to the
// earlier axis), the same rule as PointShadow_Lookup on the CPU.
int PointShadowFace(vec3 offset)
{
    vec3 magnitude = abs(offset);
    if (magnitude.x >= magnitude.y && magnitude.x >= magnitude.z)
    {
        return offset.x >= 0.0 ? 0 : 1;
    }
    if (magnitude.y >= magnitude.z)
    {
        return offset.y >= 0.0 ? 2 : 3;
    }
    return offset.z >= 0.0 ? 4 : 5;
}

// How much of point light `i` (mapped into atlas slot `slot`) reaches this pixel: 1 = all, 0 = something nearer the light
// blocks it. The face is picked from the direction to the pixel; the pixel's depth along the face's forward axis is compared
// with the four atlas texels round it (each on its own, weighted bilinearly as SunVisibility does, so an edge is one texel
// wide). The map stores perspective depth, which is turned back into distance along the axis before the compare.
float PointVisibility(int i, int slot, vec3 normal)
{
    float size = uPointShadowParams.x;
    float guard = uPointShadowParams.y;
    float near_plane = uPointShadowParams.z;
    float usable = size - (2.0 * guard); // Texels across the face's 90 degrees
    float radius = uLights[i].z;
    vec3 to_frag = fragWorld - vec3(uLights[i].xy, uLights[i].w);
    int face = PointShadowFace(to_frag);
    vec3 right = uPointShadowAxes[face * 3];
    vec3 up = uPointShadowAxes[(face * 3) + 1];
    vec3 forward = uPointShadowAxes[(face * 3) + 2];
    float depth = dot(to_frag, forward);
    if (depth <= near_plane)
    {
        return 1.0;
    }
    // One texel of the map, in world units, at this depth.
    float texel_world = 2.0 * depth / usable;
    // Walls (and the sides of bodies) are pushed out horizontally so a wall edge-on to the light does not shadow itself;
    // flat tops are left alone (the depth bias below handles them without lifting a shadow off the ground).
    vec3 pushed = to_frag + (vec3(normal.xy, 0.0) * (uPointShadowParams.w * texel_world));
    vec3 view = vec3(dot(pushed, right), dot(pushed, up), dot(pushed, forward));
    if (view.z <= near_plane || view.z >= radius)
    {
        return 1.0; // Beyond the light's reach (it gives nothing there) or inside the near plane: lit
    }
    // The face texel (the pushed point may leave the 90 degrees by a texel: clamped so the taps stay in the face).
    vec2 face_texel = clamp(((view.xy / view.z * (usable / size) * 0.5) + 0.5) * size, vec2(guard), vec2(size - guard));
    // The bias, in distance along the axis: a constant number of texels, plus the depth change per texel along the
    // receiving plane (the surface's slope as seen from the light), widened by the slope factor and capped.
    float facing = max(abs(dot(normal, to_frag)) / depth, 0.05);
    float per_texel = texel_world * max(abs(dot(normal, right)), abs(dot(normal, up))) / facing;
    float bias = (texel_world * uPointShadowBias.x) +
                 min(uPointShadowBias.y * per_texel, uPointShadowBias.z * texel_world);
    // The face's square in the atlas: three faces across, two per slot down.
    vec2 origin = vec2(size * float(face % 3), (size * 2.0 * float(slot)) + (size * float(face / 3)));
    vec2 texel = face_texel - 0.5;
    vec2 base = floor(texel);
    vec2 weight = texel - base;
    float lit = 0.0;
    for (int y = 0; y < 2; y++)
    {
        for (int x = 0; x < 2; x++)
        {
            vec2 uv = (origin + base + vec2(float(x), float(y)) + 0.5) / uPointShadowAtlas;
            float stored = textureLod(uPointShadowMap, uv, 0.0).r;
            // Back from the window depth to the distance along the axis (the perspective of PointShadow_FaceClip).
            float ndc = (2.0 * stored) - 1.0;
            float nearest = 2.0 * radius * near_plane / ((radius + near_plane) - (ndc * (radius - near_plane)));
            lit += (view.z - bias <= nearest ? 1.0 : 0.0) * (x == 0 ? 1.0 - weight.x : weight.x) *
                   (y == 0 ? 1.0 - weight.y : weight.y);
        }
    }
    return lit;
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
            rim += uLightColours[i].rgb * max(amount, 0.0);
        }
        finalColor = vec4(min(fragColor.rgb + (RIM_GAIN * rim), vec3(1.0)), fragColor.a);
        return;
    }

    // The sun: a wall gets its ambient, plus its strength where it faces the sun; an upward face blends toward full
    // brightness (the roof's plain colour). With cel shading the shade snaps to tones between ambient and full.
    float horizontal = length(normal.xy);
    float sun_facing = horizontal > 0.000001 ? dot(normal.xy, uTowardSun) / horizontal : 0.0;
    float side = uSunAmbient + (uSunStrength * max(sun_facing, 0.0));
    float shade;
    if (uSunModel == 1)
    {
        // 3D view: the roof's sun brightness falls with the sun's height, from ambient at the horizon to full overhead
        // (exactly 1.0 at 90 degrees, so the old shading is reproduced bit for bit).
        float roof = mix(uSunAmbient, 1.0, uSunElevation.y);
        shade = side + ((roof - side) * max(normal.z, 0.0));
        // The shadow takes away the sun's direct share only: back to ambient where the map says the sun is blocked. It
        // runs before the band snap below, so with cel shading a shadow is a whole step. Without a map (uSunShadow 0) the
        // maths above stands alone.
        if (uSunShadow == 1)
        {
            shade = uSunAmbient + ((shade - uSunAmbient) * SunVisibility(normal));
        }
    }
    else
    {
        shade = side + ((1.0 - side) * max(normal.z, 0.0)); // As before (the 2D view)
    }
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
        float amount = LightReach(i, direction) * dot(normal, direction);
        // A light with a map loses its share where something nearer the light blocks the pixel. It runs before the band
        // snap, as the sun's does, so with cel shading a shadow edge is a whole step. A pixel facing away keeps the facing-away
        // darkening below, mapped or not. Unmapped lights (uPointShadowSlot 0, always so in the 2D view) are untouched.
        if (amount > 0.0 && uPointShadowSlot[i] > 0)
        {
            amount *= PointVisibility(i, uPointShadowSlot[i] - 1, normal);
        }
        amount = SnapToBands(amount);
        lit += uLightColours[i].rgb * max(amount, 0.0);
        shadow += max(-amount, 0.0) * ((uLightColours[i].r + uLightColours[i].g + uLightColours[i].b) / 3.0);
    }
    light = max(light + (WALL_GAIN * lit) - vec3(WALL_SHADOW * shadow), vec3(0.0));

    vec4 texel = texture(texture0, fragTexCoord);
    finalColor = vec4(texel.rgb * fragColor.rgb * light, texel.a * fragColor.a);
    // Matter cells (uCellVariety > 0, the 3D view's matter bodies only): the texture coordinates count cells, so the
    // whole part names this pixel's cell. Its hash (0 .. 1) brightens or darkens the cell by up to half the variety,
    // so a block reads as separate cells. Where a cell shrinks towards a pixel on screen the change fades out, so far
    // surfaces do not shimmer.
    if (uCellVariety > 0.0)
    {
        vec2 cell = floor(fragTexCoord);
        float hash = fract(sin(dot(cell, vec2(12.9898, 78.233))) * 43758.5453);
        vec2 per_pixel = fwidth(fragTexCoord); // Cells crossed per screen pixel
        float fade = clamp(2.0 - (4.0 * max(per_pixel.x, per_pixel.y)), 0.0, 1.0);
        finalColor.rgb *= 1.0 + (uCellVariety * (hash - 0.5) * fade);
    }
    // A (nearly) clear texel is not drawn at all, so in the 3D view, where surfaces write depth, a sprite's transparent
    // corners do not hide what is behind them. (The 2D view writes no depth, so there it looks the same.)
    if (finalColor.a < 0.1)
    {
        discard;
    }
}
