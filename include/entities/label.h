#ifndef LABEL_COMPONENT_H
#define LABEL_COMPONENT_H
#include <stdbool.h>
/**********************************************************************************************
 *
 * LABEL COMPONENT
 *
 * A body's name ("Pressurised tank"): shown in the panels' headers and the hover line, and drawn above the body in the
 * view while the toolbar's Names toggle is on. Any 2D or 3D body may carry one; a body without one has no name. The
 * text is a fixed buffer (so the component stays small and is copied by value like the others): printable ASCII, at
 * most LABEL_TEXT_MAX - 1 characters, never empty.
 *
 **********************************************************************************************/
#define LABEL_TEXT_MAX 32
#define LABEL_DEFAULT_TEXT "Unnamed"
typedef struct LabelComponent
{
    char text[LABEL_TEXT_MAX]; // The name, NUL-terminated
} LabelComponent;
// Initialise a label from `text`: false (the component untouched) when it is NULL, empty, too long or holds a character
// that is not printable ASCII.
bool LabelComponent_Initialise(LabelComponent *component, const char *text);
// Initialise a label from a catalogue prefab id ("3d_crate", "2d_standing_smiley"): the id without its 2d_ / 3d_ prefix,
// underscores made spaces, the first letter a capital ("Crate", "Standing smiley"). False (the component untouched) when
// nothing is left, or the name is not one LabelComponent_Initialise would accept.
bool LabelComponent_InitialiseFromPrefabId(LabelComponent *component, const char *prefab_id);
// Whether the component holds a text LabelComponent_Initialise would accept.
bool LabelComponent_IsValid(const LabelComponent *component);
#endif
