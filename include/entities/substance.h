#ifndef SUBSTANCE_H
#define SUBSTANCE_H
#include <stdbool.h>
// A substance: what a matter body is made of, physically (not how it looks: that is MaterialComponent). It decides the
// body's mass (density times the volume of its matter cells) and how it breaks under an impact. A flat POD, copied by
// value.
typedef struct Substance
{
    float density;       // Mass per unit volume, > 0
    float hardness;      // Impact energy per unit volume needed to remove matter, > 0 (high: chips only under hard hits)
    float brittleness;   // 0 .. 1: 0 chips off small pieces, 1 shatters over a wide area
    float cohesion;      // 0 .. 1: 0 crumbles (loosely held cells fall away with a break), 1 holds together
    float melting_point; // Stored and editable, but nothing reads it yet (reserved for heat); any finite value
    float variation;     // 0 .. 1: how much breaks differ: 0 the same shape breaks the same way every time, 1 fragment
                         // sizes vary by up to half and every break is laid out afresh (still replayable: see MatterComponent)
} Substance;
// A new substance's values: density 1, hardness 2000, brittleness 0.3, cohesion 0.5, melting point 1000, variation 0.5.
Substance Substance_Default(void);
// Whether every value is finite and in range (see the field comments).
bool Substance_IsValid(const Substance *substance);
#endif
