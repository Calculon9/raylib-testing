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

bool LabelComponent_InitialiseFromPrefabId(LabelComponent *component, const char *prefab_id)
{
    if (!prefab_id)
    {
        return false;
    }
    // The kind prefix (the catalogue's 2d_ / 3d_) names the prefab's world kind, not the thing.
    if ((prefab_id[0] == '2' || prefab_id[0] == '3') && prefab_id[1] == 'd' && prefab_id[2] == '_')
    {
        prefab_id += 3;
    }
    char text[LABEL_TEXT_MAX];
    size_t length = 0;
    for (; prefab_id[length] != '\0' && length + 1 < sizeof text; length++)
    {
        const char c = prefab_id[length];
        text[length] = (c == '_') ? ' ' : c;
    }
    text[length] = '\0';
    if (text[0] >= 'a' && text[0] <= 'z')
    {
        text[0] = (char)(text[0] - 'a' + 'A');
    }
    return LabelComponent_Initialise(component, text);
}

bool LabelComponent_IsValid(const LabelComponent *component)
{
    return component && LabelTextValid(component->text, LABEL_TEXT_MAX);
}
