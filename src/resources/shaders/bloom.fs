#version 330
//
// Bloom (bloom_raylib.c). Two passes share this shader, chosen by uMode:
//   0 - bright pass: shrinks the lit viewport image 4 times (four smoothly filtered taps a source texel from the
//       centre each average 2 x 2 texels, so together they cover the 4 x 4 block a small texel stands for), keeping
//       only what is brighter than uThreshold, easing in so the glow fades in rather than switching on;
//   1 - blur: one direction (uDirection) of a 9-tap Gaussian blur, done in 5 smoothly filtered taps (each pair of
//       neighbouring weights read with one tap between them). Run across, then down.

in vec2 fragTexCoord;
in vec4 fragColor;

uniform sampler2D texture0;
uniform int uMode;
uniform vec2 uTexel;       // Size of one texel of the image being read, in texture coordinates
uniform vec2 uDirection;   // Blur: (1, 0) across or (0, 1) down
uniform float uThreshold;  // Bright pass: luminance above which a pixel glows

out vec4 finalColor;

const float BLUR_SPREAD = 2.0; // Blur taps this many small texels apart: a wider glow from the same 5 taps

// The part of `colour` that glows: none below the threshold, all of it at full white, easing in between.
vec3 Bright(vec3 colour)
{
    float luminance = dot(colour, vec3(0.2126, 0.7152, 0.0722));
    return colour * clamp((luminance - uThreshold) / (1.0 - uThreshold), 0.0, 1.0);
}

void main()
{
    if (uMode == 0)
    {
        vec3 sum = Bright(texture(texture0, fragTexCoord + (uTexel * vec2(-1.0, -1.0))).rgb) +
                   Bright(texture(texture0, fragTexCoord + (uTexel * vec2(1.0, -1.0))).rgb) +
                   Bright(texture(texture0, fragTexCoord + (uTexel * vec2(-1.0, 1.0))).rgb) +
                   Bright(texture(texture0, fragTexCoord + (uTexel * vec2(1.0, 1.0))).rgb);
        finalColor = vec4(0.25 * sum, 1.0);
        return;
    }

    vec2 step = uDirection * uTexel * BLUR_SPREAD;
    vec3 sum = texture(texture0, fragTexCoord).rgb * 0.2270270270;
    sum += (texture(texture0, fragTexCoord + (step * 1.3846153846)).rgb +
            texture(texture0, fragTexCoord - (step * 1.3846153846)).rgb) * 0.3162162162;
    sum += (texture(texture0, fragTexCoord + (step * 3.2307692308)).rgb +
            texture(texture0, fragTexCoord - (step * 3.2307692308)).rgb) * 0.0702702703;
    finalColor = vec4(sum, 1.0);
}
