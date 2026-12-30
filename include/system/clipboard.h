/**********************************************************************************************
 *
 * CLIPBOARD MODULE
 *
 * The system clipboard's text, behind two functions, so the rest of the game never names the platform
 * layer that provides it. The backend is raylib's clipboard today (system/clipboard.c); it can be
 * replaced there, for example by the operating system's own calls, without touching a caller.
 *
 **********************************************************************************************/
#ifndef CLIPBOARD_H
#define CLIPBOARD_H
#include <stdbool.h>
#include <stddef.h>
// Copy the clipboard's text into `out` (at most capacity - 1 characters, always terminated). False, leaving `out` empty,
// when the clipboard holds no text or the arguments are unusable.
bool Clipboard_GetText(char *out, size_t capacity);
// The clipboard's text without copying it (for text too long for a caller's buffer, such as a copied selection), or NULL when it
// holds none. Valid only until the next clipboard call or frame; read it at once and do not keep the pointer.
const char *Clipboard_PeekText(void);
// Replace the clipboard's text. A NULL text is ignored.
void Clipboard_SetText(const char *text);
#endif
