#ifndef EXTRUSION_COMPONENT_H
#define EXTRUSION_COMPONENT_H
#include <stdbool.h>
#include <stdint.h>

// Gives a polygon entity a visual HEIGHT, so a tilted perspective camera draws it as a solid instead of a flat shape.
// Purely visual: the collider and everything else stay the flat footprint polygon, and under a flat top-down camera the
// entity draws exactly as it always did.
//
// The solid is a stack of RINGS. Each ring is the footprint scaled about its centre by `scale` and lifted to `height`;
// faces join each ring to the next, and the top ring (when its scale is above zero) is the roof. A PROFILE preset
// generates the rings, so one mechanism draws boxes, tapers, pyramids, domes and spheres (a "lathe": a profile turned
// round the vertical axis). On a round footprint (a many-sided polygon) a dome or sphere looks round; on a square one
// it gives a square dome, a pyramid or a rounded pillow.

// The ring presets.
typedef enum ExtrusionProfile
{
    EXTRUSION_PROFILE_BOX = 0, // Straight walls: the footprint at the ground and at the top
    EXTRUSION_PROFILE_TAPER,   // Straight sloping walls to the footprint scaled by top_scale (0 = a pyramid or cone)
    EXTRUSION_PROFILE_DOME,    // A quarter circle: full size at the ground, closing to a point at the top
    EXTRUSION_PROFILE_SPHERE,  // A half circle: a point on the ground, full size half way up, a point at the top
    EXTRUSION_PROFILE_COUNT
} ExtrusionProfile;

// Curved profiles are drawn as this many bands of flat faces (more is smoother but costs more faces).
#define EXTRUSION_MIN_SEGMENTS 2
#define EXTRUSION_MAX_SEGMENTS 12
#define EXTRUSION_DEFAULT_SEGMENTS 6
// Top scale a new TAPER starts with (half the footprint).
#define EXTRUSION_DEFAULT_TOP_SCALE 0.5f
// Most rings any profile generates (a sphere with EXTRUSION_MAX_SEGMENTS bands).
#define EXTRUSION_MAX_RINGS (EXTRUSION_MAX_SEGMENTS + 1)

typedef struct ExtrusionComponent
{
    float   height;    // Height of the solid in WORLD units (> 0, finite).
    float   top_scale; // TAPER only: size of the top relative to the footprint, 0 .. 1 (0 = a point)
    uint8_t profile;   // ExtrusionProfile (stored narrow)
    uint8_t segments;  // DOME / SPHERE: bands of faces, EXTRUSION_MIN_SEGMENTS .. EXTRUSION_MAX_SEGMENTS
} ExtrusionComponent;

typedef struct ExtrusionComponentParams
{
    float            height;
    float            top_scale; // TAPER: 0 .. 1 (start from EXTRUSION_DEFAULT_TOP_SCALE; 0 is a pyramid)
    ExtrusionProfile profile;   // Zero-initialised params give BOX, today's extrusion
    int              segments;  // <= 0 means EXTRUSION_DEFAULT_SEGMENTS
} ExtrusionComponentParams;

// One ring of the solid: the footprint scaled about its centre by `scale` (0 .. 1) at `height` world units.
typedef struct ExtrusionRing
{
    float height;
    float scale;
} ExtrusionRing;

// Initialise an extrusion from params. Returns false when the height is not finite and positive, the profile is
// unknown, or top_scale is not finite. top_scale is clamped to 0 .. 1 and segments to the allowed range (a zero
// top_scale on a TAPER is kept: it is a pyramid).
bool ExtrusionComponent_Initialise(ExtrusionComponent *component, const ExtrusionComponentParams *params);

// Return whether the component holds a finite, positive height, a known profile, top_scale in 0 .. 1 and segments in
// range.
bool ExtrusionComponent_IsValid(const ExtrusionComponent *component);

// Generate the rings of the solid, bottom to top, into out (capacity at least EXTRUSION_MAX_RINGS). Returns how many
// were written (at least 2), or 0 for an invalid component.
int Extrusion_BuildRings(const ExtrusionComponent *component, ExtrusionRing *out, int capacity);

// The scale of the solid at `height` (linear between rings), for placing labels on the surface.
float Extrusion_ScaleAtHeight(const ExtrusionRing *rings, int ring_count, float height);

// Profile names for the scene file and prefabs ("box", "taper", "dome", "sphere"). ToName returns NULL for an
// out-of-range value; FromName returns false (leaving *out untouched) for an unknown name.
const char *ExtrusionProfile_ToName(ExtrusionProfile profile);
bool ExtrusionProfile_FromName(const char *name, ExtrusionProfile *out);

#endif
