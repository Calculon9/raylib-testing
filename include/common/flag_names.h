#ifndef FLAG_NAMES_H
#define FLAG_NAMES_H

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

// Shared name table for bit-flag enums and plain enums. Each module keeps ONE table next to its enum and uses
// these helpers for both directions (name -> bit for loaders, bits -> names for writers), so a name is never
// spelled in two places. An alias (a legacy name for an existing bit) is listed AFTER the canonical entry:
// reading accepts it, writing always emits the first entry for a bit.
typedef struct FlagName
{
    const char *name; // Lower-case stable name
    int bit;          // Flag bit (or enum value for a plain enum table)
} FlagName;

// Find `name` (case-sensitive; callers lower-case first) in a table. Returns true and the bit when present.
static inline bool FlagNames_Find(const FlagName *table, size_t table_count, const char *name, int *out_bit)
{
    for (size_t i = 0; name && i < table_count; i++)
    {
        if (strcmp(name, table[i].name) == 0)
        {
            if (out_bit)
            {
                *out_bit = table[i].bit;
            }
            return true;
        }
    }
    return false;
}

// Name of an exact value (plain enum tables). Returns NULL when the value has no entry.
static inline const char *FlagNames_NameOf(const FlagName *table, size_t table_count, int value)
{
    for (size_t i = 0; i < table_count; i++)
    {
        if (table[i].bit == value)
        {
            return table[i].name;
        }
    }
    return NULL;
}

// Write the canonical name of every bit set in `flags` into `out_names` (at most `capacity`), in table order.
// Aliases are skipped because their bit was already emitted. Returns the number written. Bits with no table
// entry are ignored.
static inline size_t FlagNames_Collect(const FlagName *table, size_t table_count, int flags,
                                       const char **out_names, size_t capacity)
{
    size_t written = 0;
    int emitted = 0;
    for (size_t i = 0; i < table_count && written < capacity; i++)
    {
        int bit = table[i].bit;
        if (bit != 0 && (flags & bit) == bit && (emitted & bit) != bit)
        {
            out_names[written++] = table[i].name;
            emitted |= bit;
        }
    }
    return written;
}

#endif
