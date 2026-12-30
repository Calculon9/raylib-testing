#include <string.h>
#include "entities/label.h"

// Whether `text` is a name a label can hold: 1 .. LABEL_TEXT_MAX - 1 printable ASCII characters.
static bool LabelTextValid(const char *text, size_t limit)
{
    if (!text || text[0] == '\0')
    {
        return false;
    }
    for (size_t i = 0; i < limit; i++)
    {
        const unsigned char c = (unsigned char)text[i];
        if (c == '\0')
        {
            return true;
        }
        if (c < 0x20 || c > 0x7E)
        {
            return false;
        }
    }
    return false; // No terminator within the limit: too long
}

bool LabelComponent_Initialise(LabelComponent *component, const char *text)
{
    if (!component || !LabelTextValid(text, LABEL_TEXT_MAX))
    {
        return false;
    }
    memset(component->text, 0, sizeof component->text); // Zeroed past the text, so saves and undo compare equal
    strcpy(component->text, text);
    return true;
}

bool LabelComponent_IsValid(const LabelComponent *component)
{
    return component && LabelTextValid(component->text, LABEL_TEXT_MAX);
}
