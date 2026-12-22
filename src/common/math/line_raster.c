#include <math.h>
#include <stdbool.h>
#include "math/line_raster.h"

// See line_raster.h for the rule and its derivation.
float LineRasterWidth(float requested, Vector2d direction, Vector2d sample_px)
{
    if (!(sample_px.x > 0.0f) || !(sample_px.y > 0.0f))
    {
        return requested; // Not a low-res layer: the line is drawn at the width it asked for
    }
    const float length = sqrtf((direction.x * direction.x) + (direction.y * direction.y));
    // Shallow (it advances a column per row or less) or steep, in lattice terms; a point counts as shallow.
    const float along_x = (length > 1e-6f) ? fabsf(direction.x) / length : 1.0f;
    const float along_y = (length > 1e-6f) ? fabsf(direction.y) / length : 0.0f;
    const bool shallow = (along_x / sample_px.x) >= (along_y / sample_px.y);
    // The spacing counted across the line's dominant axis (rows for a shallow line, columns for a steep one), and the
    // cosine that turns an extent along that axis into a width across the line.
    const float spacing = shallow ? sample_px.y : sample_px.x;
    const float dominant = shallow ? along_x : along_y;
    // Whole retro pixels the line asks for, and never fewer than one (a thinner line would fall between sample points).
    const float spacings = fmaxf(1.0f, roundf(requested / spacing));
    return spacings * spacing * dominant * LINE_RASTER_MARGIN;
}
