/**********************************************************************************************
*
HASH MODULE
*
FNV-1a, the small byte hash the engine uses to tell whether something has changed or to place it in a hash table (a
shape key, the static world under a body, a convex solid). Not for security. Start from the seed, then fold in each
piece of data in turn: h = Hash_Fnv1a64(HASH_FNV1A64_SEED, &a, sizeof a); h = Hash_Fnv1a64(h, &b, sizeof b); ...
Folding in bytes (not values cast to integers) is well defined for any type, floats included.
*
**********************************************************************************************/
#ifndef HASH_H
#define HASH_H
#include <stddef.h>
#include <stdint.h>

#define HASH_FNV1A64_SEED 1469598103934665603ull // FNV-1a's 64-bit offset basis
#define HASH_FNV1A32_SEED 2166136261u            // FNV-1a's 32-bit offset basis

// Fold `length` bytes at `data` into the 64-bit FNV-1a hash `h`, and return it.
static inline uint64_t Hash_Fnv1a64(uint64_t h, const void *data, size_t length)
{
    const unsigned char *bytes = (const unsigned char *)data;
    for (size_t i = 0; i < length; i++)
    {
        h = (h ^ bytes[i]) * 1099511628211ull; // FNV-1a's 64-bit prime
    }
    return h;
}

// Fold `length` bytes at `data` into the 32-bit FNV-1a hash `h`, and return it.
static inline uint32_t Hash_Fnv1a32(uint32_t h, const void *data, size_t length)
{
    const unsigned char *bytes = (const unsigned char *)data;
    for (size_t i = 0; i < length; i++)
    {
        h = (h ^ bytes[i]) * 16777619u; // FNV-1a's 32-bit prime
    }
    return h;
}

#endif // HASH_H
