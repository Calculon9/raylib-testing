/**********************************************************************************************
 *
 * CLIPBOARD MODULE (implementation)
 *
 * The raylib backend. Replace the two bodies below to change where the text comes from; the header is the whole contract.
 *
 **********************************************************************************************/
#include "system/clipboard.h"
#include <string.h>
#include "raylib.h" // GetClipboardText / SetClipboardText
bool Clipboard_GetText(char *out, size_t capacity)
{
    if (!out || capacity == 0)
    {
        return false;
    }
    out[0] = '\0';
    const char *text = GetClipboardText(); // May be NULL, and is valid only until the next clipboard call
    if (!text || text[0] == '\0')
    {
        return false;
    }
    strncpy(out, text, capacity - 1);
    out[capacity - 1] = '\0';
    return true;
}
const char *Clipboard_PeekText(void)
{
    const char *text = GetClipboardText(); // May be NULL
    return (text && text[0] != '\0') ? text : NULL;
}
void Clipboard_SetText(const char *text)
{
    if (text)
    {
        SetClipboardText(text);
    }
}
