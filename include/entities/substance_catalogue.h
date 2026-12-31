/**********************************************************************************************
*
SUBSTANCE CATALOGUE MODULE
*
The substance presets (steel, wood, glass...): named starting values for a Substance (entities/substance.h), loaded once
at boot from substances/ (its .json files) as fluids/ and tiles/ are: one file a preset, named by its file stem, in a
deterministic (sorted) order. A file holds any of "density", "hardness", "brittleness", "cohesion", "melting_point",
"variation", "grip" and "bounce" (the fields of Substance; one left out keeps Substance_Default's value). A preset is
copied into a body or a matter material as plain values: nothing remembers which preset was used, so editing the
values afterwards never touches the preset, and a body reads as a preset only while its values equal it
(SubstanceCatalogue_NameOf).
*
**********************************************************************************************/
#ifndef SUBSTANCE_CATALOGUE_H
#define SUBSTANCE_CATALOGUE_H
#include <stdbool.h>
#include "entities/substance.h"
// Longest stored preset name (the file stem), as a fluid's.
#define SUBSTANCE_NAME_MAX 64
// What a body whose values match no preset reads as.
#define SUBSTANCE_CUSTOM_NAME "custom"
// One preset: its name and its values.
typedef struct SubstancePreset
{
    char name[SUBSTANCE_NAME_MAX];
    Substance substance;
} SubstancePreset;
// Load substances/ (its .json files) into the catalogue (once; a second call does nothing). A malformed file is
// skipped with a warning.
void InitSubstanceCatalogue(void);
// Read substances/ again (a file added, edited or removed since boot shows up): the catalogue as InitSubstanceCatalogue
// would make it now. Presets are copied into bodies as plain values and nothing holds an index, so this is safe at any
// time; a SubstancePreset pointer from before the call is not valid after it. The pickers call it as they open.
void SubstanceCatalogue_Refresh(void);
// Release the catalogue's storage (idempotent).
void DisposeSubstanceCatalogue(void);
// How many presets there are (0 before InitSubstanceCatalogue or with no files).
int SubstanceCatalogue_Count(void);
// Preset `index`, or NULL when out of range.
const SubstancePreset *SubstanceCatalogue_Get(int index);
// The preset named `name` (case-sensitive), or NULL when there is none.
const SubstancePreset *SubstanceCatalogue_Find(const char *name);
// The name of the first preset whose values equal `substance` exactly, or NULL when it matches none (a custom one).
const char *SubstanceCatalogue_NameOf(const Substance *substance);
#endif
