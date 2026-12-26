#ifndef LINE_RASTER_H
#define LINE_RASTER_H
#include "math/cvectors2d.h" // Vector2d

// THE RULE FOR HOW WIDE A LINE IS DRAWN IN A LOW-RESOLUTION LAYER (every line goes through it: 2D lines, outlines, the
// 3D view's lines and the lit solids' edges).
//
// A low-res layer is built from point samples: the screen shows one value per sample point, the points lying on a
// lattice `sample_px` window pixels apart (a retro pixel; wider than tall or taller than wide at a pixel aspect other than
// 1). A line is a band, and it shows wherever a sample point falls inside the band, so its thickness is the NUMBER OF
// SAMPLE POINTS the band holds, and that depends on the band's extent along the lattice axis it is most aligned with,
// not on its width across it.
//
// A band whose extent along a lattice axis is exactly n sample spacings holds exactly n sample points there, wherever it
// lies and at any slope (a half-open interval of length n * spacing contains exactly n points of a lattice with that
// spacing). Take the line's unit direction u. It is "shallow" (it moves one column for less than one row) when
// |u.x| / sample_px.x >= |u.y| / sample_px.y; a shallow band of width w has the vertical extent w / |u.x|, and a steep
// one the horizontal extent w / |u.y|. So the width that gives exactly n samples is
//
//     shallow:  w = n * sample_px.y * |u.x|          steep:  w = n * sample_px.x * |u.y|
//
// with n the requested width in whole retro pixels on that axis (never fewer than one). A line can then neither fall
// between sample points and vanish nor straddle one more than another of the same width. This is how a Bresenham line
// behaves: one sample per column (or row) whatever the slope. A diagonal line is thinner across itself than a
// horizontal one with the same n, which is inherent to a pixel grid.
//
// LINE_RASTER_MARGIN: positions are rounded to a fine sub-pixel grid by the GPU, so a band edge that lands within a
// hair of a sample point could add or drop that point. The extent is made this much (1 %) larger than n spacings, so a
// line never has fewer than n samples; a few in a hundred get one more.
#define LINE_RASTER_MARGIN 1.01f

// The width (window pixels) to draw a line at, given the width `requested` (window pixels), its direction in window
// pixels (any length; either way along the line gives the same answer) and `sample_px`, the window pixels between sample
// points along x and y in the layer being drawn (either 0 or less: not a low-res layer, the requested width is used as
// it is).
float LineRasterWidth(float requested, Vector2d direction, Vector2d sample_px);

#endif // LINE_RASTER_H
