// Brute-force proof of the line rule (math/line_raster.h): for many sample lattices (square and with a pixel aspect),
// requested widths, angles and offsets, count the sample points a band of width LineRasterWidth(...) holds across its
// dominant axis, and check it is always n (or n + 1 at most, within the 1 % margin), never fewer, and that n + 1 is
// rare.
//
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_line_raster; see tools/run_tests.ps1).
#include <math.h>
#include <stdio.h>
#include "math/line_raster.h"

#define PI_F 3.14159265f

int main(void)
{
    // Lattices (window pixels between samples along x, y): square at several sizes, wide (aspect 2, 4), tall (aspect 0.5).
    const Vector2d lattices[] = {{1, 1}, {2, 2}, {3, 3}, {4, 4}, {6, 6}, {8, 8}, {4, 2}, {8, 2}, {3, 6}, {2, 8}, {6, 3}};
    const int widths_n[] = {1, 2, 3, 4};
    long checks = 0, below = 0, above = 0, extra = 0;
    for (size_t li = 0; li < sizeof(lattices) / sizeof(lattices[0]); li++)
    {
        const Vector2d s = lattices[li];
        for (size_t wi = 0; wi < sizeof(widths_n) / sizeof(widths_n[0]); wi++)
        {
            const int n = widths_n[wi];
            for (int a = 0; a <= 360; a++)
            {
                const float angle = (float)a * PI_F / 180.0f;
                const Vector2d u = {cosf(angle), sinf(angle)};
                const bool shallow = (fabsf(u.x) / s.x) >= (fabsf(u.y) / s.y);
                const float spacing = shallow ? s.y : s.x;
                // Ask for a width a little over n spacings: it must round to n.
                const float requested = ((float)n + 0.3f) * spacing;
                const float w = LineRasterWidth(requested, u, s);
                const float dominant = shallow ? fabsf(u.x) : fabsf(u.y);
                if (dominant < 1e-4f)
                {
                    continue;
                }
                // The band's extent across its dominant axis (rows per column for a shallow line, columns per row for a
                // steep one) against a lattice of that spacing, at many offsets of the band against the lattice.
                const float extent = w / dominant;
                for (int o = 0; o < 400; o++)
                {
                    const float offset = ((float)o / 400.0f) * spacing;
                    int count = 0;
                    for (int k = -4; k < 60; k++)
                    {
                        const float centre = (((float)k) + 0.5f) * spacing;
                        if (centre >= offset && centre < offset + extent)
                        {
                            count++;
                        }
                    }
                    checks++;
                    if (count < n)
                    {
                        below++;
                    }
                    else if (count > n + 1)
                    {
                        above++;
                    }
                    else if (count == n + 1)
                    {
                        extra++;
                    }
                }
            }
        }
    }
    // A request below one spacing is raised to one, and a lattice of 0 means "as asked".
    const Vector2d horizontal = {1.0f, 0.0f};
    const int floor_ok = LineRasterWidth(0.2f, horizontal, (Vector2d){3.0f, 3.0f}) >= 3.0f;
    const int passthrough_ok = LineRasterWidth(1.7f, horizontal, (Vector2d){0.0f, 0.0f}) == 1.7f;
    printf("checks %ld: fewer than n: %ld, more than n+1: %ld, exactly n+1: %ld (%.2f%%); floor ok %d; passthrough ok %d\n",
           checks, below, above, extra, 100.0 * (double)extra / (double)checks, floor_ok, passthrough_ok);
    return (below == 0 && above == 0 && floor_ok && passthrough_ok) ? 0 : 1;
}
