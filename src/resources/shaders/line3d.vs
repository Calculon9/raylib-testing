#version 330
//
// Lines in 3D (gfx3d_raylib.c, Gfx3d_DrawLine): outlines and grid lines of the 3D view, a constant width in window
// pixels like the 2D view's, but depth-tested so solids hide what is behind them. Each line is a quad; every corner
// carries its own end, the other end, which side of the line it is on and the width. Both ends are taken to window
// pixels, the corner is pushed sideways there, and then the frame's 2D transform takes it to clip space. Depth comes
// from the corner's own end, pulled a little toward the camera so a line on a face is not hidden by that face.

in vec3 vertexPosition; // This end (world-local)
in vec3 vertexNormal;   // The other end (world-local)
in vec2 vertexTexCoord; // x: side (-1 or 1); y: width in window pixels
in vec4 vertexColor;

uniform mat4 uPixel; // World-local to window pixels, homogeneous: (px w, py w, depth, w)
uniform mat4 uFrame; // Window pixels to clip space (the frame's 2D transform: screen or post-process layer)

out vec4 fragColor;

// Clip depth (of 2) a one-pixel line is drawn nearer than the surface it lies on, at w = 1 (the focus distance). The
// corners take their end's depth, but the surface under a corner can be deeper by its depth slope times the corner's
// distance from the line (half the width), steep on a floor seen at a low angle; so the pull grows with the width (a
// line widened to a large retro pixel is pulled that much more), and a line of one pixel or less keeps exactly the base
// pull.
//
// The depth is z / w = a + b / (d w) (camera.c): it falls off as 1 / w, so a surface seen at a given angle changes
// its depth by an amount per window pixel that falls off as 1 / w too (a pixel covers more ground the further away it
// is, but the depth curve flattens faster). A pull that keeps the same angle covered at every distance is therefore
// DEPTH_PULL / w. A constant pull would over-cover far lines, which then show through surfaces that are in front of
// them by a distance growing as the square of w. The constant itself is the one measured value left: the pull that
// covers a floor at the steepest angle the camera allows, at w = 1. Nearer than w = 0.5 the pull stays at its w = 0.5
// value, so a line right in front of the camera is not pulled without limit.
const float DEPTH_PULL = 0.0004;

void main()
{
    fragColor = vertexColor;
    vec4 here = uPixel * vec4(vertexPosition, 1.0);
    vec4 there = uPixel * vec4(vertexNormal, 1.0);
    vec2 a = here.xy / here.w;
    vec2 b = there.xy / there.w;
    vec2 along = b - a;
    float length_px = length(along);
    vec2 across = length_px > 0.0001 ? vec2(-along.y, along.x) / length_px : vec2(0.0);
    vec2 corner = a + (across * vertexTexCoord.x * 0.5 * vertexTexCoord.y);
    vec4 clip = uFrame * vec4(corner, 0.0, 1.0);
    gl_Position = vec4(clip.xy, (here.z / here.w) - (DEPTH_PULL * max(1.0, vertexTexCoord.y) / max(here.w, 0.5)), 1.0);
}
