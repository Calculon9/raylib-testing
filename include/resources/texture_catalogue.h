/**********************************************************************************************
*
TEXTURE CATALOGUE MODULE
*
The textures a picker offers (the dropdown on every Texture field): "none" first, then the generated textures the
registry makes by name (texture_registry.h: "@grain", "@cell:<look>"), then every image file in resources/textures/,
the home of the game's textures, sorted by name. An entry's PATH is what a component stores and a scene saves (the
registry's load path, "" for none); its LABEL is what the dropdown shows (a file's name without the folder).
*
The list is read from the folder each time it is refreshed (a picker refreshes as it opens), so a file dropped into the
folder shows up without a restart. Nothing holds an index into it: a component stores the path.
*
**********************************************************************************************/
#ifndef TEXTURE_CATALOGUE_H
#define TEXTURE_CATALOGUE_H
#include "resources/texture_registry.h" // TEXTURE_REGISTRY_PATH_MAX
// The folder the game's texture files live in (relative to the working directory, as every data folder is).
#define TEXTURE_FOLDER "resources/textures"
// Most entries the catalogue holds (it matches the shared dropdown's item slots, DROPDOWN_MAX_ITEMS). Files beyond it are
// left out, with a warning.
#define TEXTURE_CATALOGUE_MAX 32
// Read the folder again and rebuild the list (see above).
void TextureCatalogue_Refresh(void);
// How many entries there are (at least the "none" entry and the generated ones, once refreshed).
int TextureCatalogue_Count(void);
// Entry `index`'s path ("" for none), or NULL when out of range.
const char *TextureCatalogue_Path(int index);
// Entry `index`'s dropdown text ("none" for the none entry), or "" when out of range.
const char *TextureCatalogue_Label(int index);
// The dropdown text for a stored path: its entry's label when the path is in the list, "none" for "", else the path
// itself (a texture from outside the folder, which a scene may still name). Borrowed; valid until the next refresh or
// the next call.
const char *TextureCatalogue_LabelForPath(const char *path);
#endif
