#version 330
//
// CUSTOM FILTER - your own filter over the world (Visual panel, EFFECTS tab: Custom).
//
// Edit and save this file while the game is running, then press F5 (or RECOMPILE SHADERS on the GRAPHICS tab).
// If it does not compile, the last version that did keeps running and the error (with its line number) goes to
// the LOG tab.
//
// It runs once per pixel of the game viewport, after lighting and before bloom (so whatever you make bright
// still blooms). Read the lit world at any point with texture(texture0, uv) and return a colour.
//
//   fragTexCoord  this pixel's position in the image, 0 .. 1 (0, 0 = BOTTOM left: y runs up the screen)
//   texture0      the lit world image
//   uTexSize      its size in pixels (1.0 / uTexSize is one pixel in texture coordinates)
//   uTime         seconds since the game started (for animation)
//   uParams       P1 .. P4 from the EFFECTS tab, as uParams.x .. uParams.w (tune without editing)

in vec2 fragTexCoord;
in vec4 fragColor;

uniform sampler2D texture0;
uniform vec2 uTexSize;
uniform float uTime;
uniform vec4 uParams;

out vec4 finalColor;

void main()
{
    vec2 uv = fragTexCoord;
    vec3 colour = texture(texture0, uv).rgb;

    // ---- Try one of these (remove the // at the start of a line), or write your own ----

    // Grayscale, P1 = how much (0 .. 1):
    // colour = mix(colour, vec3(dot(colour, vec3(0.2126, 0.7152, 0.0722))), uParams.x);

    // Posterise to P1 levels per channel (try 4):
    // colour = floor(colour * uParams.x) / max(uParams.x - 1.0, 1.0);

    // Wobble, P1 = strength in pixels, P2 = speed:
    // colour = texture(texture0, uv + vec2(sin(uv.y * 40.0 + uTime * uParams.y), 0.0) * uParams.x / uTexSize).rgb;

    // Edge lines (Sobel), P1 = line strength:
    // vec2 px = 1.0 / uTexSize;
    // float l = dot(texture(texture0, uv - vec2(px.x, 0)).rgb - texture(texture0, uv + vec2(px.x, 0)).rgb, vec3(1.0))
    //         + dot(texture(texture0, uv - vec2(0, px.y)).rgb - texture(texture0, uv + vec2(0, px.y)).rgb, vec3(1.0));
    // colour *= 1.0 - clamp(abs(l) * uParams.x, 0.0, 1.0);

    finalColor = vec4(colour, 1.0);
}
