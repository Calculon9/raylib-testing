/**********************************************************************************************
 *
 * STATIC SLEEPERS AND EVENT WAKING (pure)
 *
 * A sleeping body is IMMOVABLE in the solver and wakes on EVENTS, never on how hard it is leant on.
 * Before the solve every body that is still asleep is given zero inverse mass and inertia and zero working
 * velocity (like slot 0 in contact_cache.h), and the effective masses of its contacts are recomputed. An
 * awake body resting on a sleeper is therefore supported exactly as by the floor: it takes all the position
 * correction and its weight never reaches the sleeper. Because a zero-inverse-mass body cannot be moved by
 * the velocity or the NGS position phase, sleepers cannot drift either.
 *
 * WAKE EVENTS (evaluated once per frame, after detection and before the solve)
 *   A. IMPACT          an awake body closes on the sleeper faster than c->wake_v_thr.        LOUD
 *   B. NEW CONTACT     the pair had no persistence record before this frame.                 QUIET
 *   C. SUPPORT LOST    a persistence record whose other end lay below the sleeper has gone.  LOUD
 *   D. NEIGHBOUR WAKES a body below the sleeper was loudly woken last frame and the pair
 *                      touched on the frame before or this frame (read from the RECORDS, not from
 *                      this frame's contacts: the woken body may already have moved away).  LOUD
 *   E. KINEMATIC TOUCH an awake position-locked body (inverse mass 0) moves into it.         QUIET (guard)
 *   F. EMBEDDED        a sleeper contact deeper than wake_embed_depth.                       QUIET (guard)
 *
 * LOUD vs QUIET: a loud wake means the body may move, so whatever rests on it must be released: the entity is
 * flagged WOKEN and rule D carries the wave up ONE LAYER PER FRAME (a tall column unzips over a few frames).
 * A quiet wake only makes the body dynamic so it can be nudged or corrected; it releases nothing.
 *
 * Position-locked sleepers (inverse mass and inertia both 0) can never change state, so no rule wakes them.
 * Rotors (inverse mass 0, inertia > 0) wake quietly on A, B and E only.
 *
 * Support side: gravity-relative "below". The direction from the sleeper to the other body must lie within
 * support_down_cos of straight down. With zero gravity every contact counts.
 *
 * The decision logic is here so the engine and the tests run the same code; the engine supplies only the
 * SleepWakeHost callbacks (entity lookups and the wake itself).
 *
 * THREADING: single threaded. MEMORY: TryAllocateBytes only; a failed list growth is non-fatal.
 *
 **********************************************************************************************/
#ifndef SLEEP_WAKE_H
#define SLEEP_WAKE_H

#include "world/contact_cache.h"
#include "world/contact_persist.h"

typedef enum SleeperKind
{
    SLEEPER_NONE = 0,    // Awake, missing or not resolvable.
    SLEEPER_DYNAMIC = 1, // Asleep and able to move.
    SLEEPER_ROTOR = 2,   // Asleep, inverse mass 0 but can rotate.
    SLEEPER_LOCKED = 3   // Asleep, inverse mass and inertia 0: waking it changes nothing.
} SleeperKind;

typedef struct SleepWakeHost // The only window onto entities; the engine fills it with world2d_contacts.c glue.
{
    void *user;
    int (*sleeper_kind)(void *user, EntityId id);            // SleeperKind of the entity right now.
    bool (*wake)(void *user, EntityId id, bool loud);        // Newtonoid_Wake (loud) or Newtonoid_WakeQuiet; true if it was asleep.
    void (*hold_sleep)(void *user, EntityId id);             // Clamp an AWAKE body's sleep timer one frame short of sleeping (NULL = no hold).
    bool (*still_adjacent)(void *user, EntityId a, EntityId b); // Bodies within a small margin of touching (NULL = never; wake as before).
} SleepWakeHost;

typedef struct SleepWakeScratch // Growable lists owned by the world and reused every frame.
{
    EntityId *woken;                    // Every body woken by the last Resolve (loud or quiet), sorted afterwards.
    int woken_count, woken_capacity;
    EntityId *prev;                     // Bodies loudly woken since the last Resolve (the caller fills this first).
    int prev_count, prev_capacity;
    size_t bytes;
    bool alloc_failed;
} SleepWakeScratch;

//----------------------------------------------------------------------------------
// Lists
//----------------------------------------------------------------------------------

static inline bool SleepWake_ListPush(SleepWakeScratch *s, EntityId **list, int *count, int *capacity, EntityId id)
{
    if (*count >= *capacity)
    {
        int new_capacity = *capacity > 0 ? *capacity * 2 : 64;
        EntityId *grown = (EntityId *)TryAllocateBytes((size_t)new_capacity * sizeof(EntityId));
        if (!grown)
        {
            s->alloc_failed = true;
            return false;
        }
        if (*list)
        {
            memcpy(grown, *list, (size_t)*count * sizeof(EntityId));
            Deallocate((void **)list, (size_t)*capacity * sizeof(EntityId));
            s->bytes -= (size_t)*capacity * sizeof(EntityId);
        }
        *list = grown;
        *capacity = new_capacity;
        s->bytes += (size_t)new_capacity * sizeof(EntityId);
    }
    (*list)[(*count)++] = id;
    return true;
}

// Forget last frame's lists (keeps the buffers). Call before filling `prev`.
static inline void SleepWake_BeginFrame(SleepWakeScratch *s)
{
    s->woken_count = 0;
    s->prev_count = 0;
}

// Add a body that was loudly woken since the last Resolve (WOKEN flag read by the caller).
static inline void SleepWake_AddPrevWoken(SleepWakeScratch *s, EntityId id)
{
    SleepWake_ListPush(s, &s->prev, &s->prev_count, &s->prev_capacity, id);
}

static inline void SleepWake_Free(SleepWakeScratch *s)
{
    if (s->woken)
        Deallocate((void **)&s->woken, (size_t)s->woken_capacity * sizeof(EntityId));
    if (s->prev)
        Deallocate((void **)&s->prev, (size_t)s->prev_capacity * sizeof(EntityId));
    memset(s, 0, sizeof(*s));
}

// True once if a list could not grow since the last call.
static inline bool SleepWake_TakeAllocFailureReport(SleepWakeScratch *s)
{
    bool failed = s->alloc_failed;
    s->alloc_failed = false;
    return failed;
}

// True when the body was woken by the last Resolve (binary search of the sorted list).
static inline bool SleepWake_WasWoken(const SleepWakeScratch *s, EntityId id)
{
    return s->woken_count > 0 && ContactPersist_IdListed(s->woken, s->woken_count, id);
}

//----------------------------------------------------------------------------------
// Support side
//----------------------------------------------------------------------------------

// True when a body in direction `dir_y` (the y component of the unit direction FROM THE SLEEPER TO THE OTHER
// BODY) lies below the sleeper with respect to gravity: gravity > 0 pulls toward +y, so "below" is +y.
// With zero gravity there is no below and every contact counts.
static inline bool SleepWake_IsSupportSide(float dir_y, float gravity, float down_cos)
{
    if (gravity == 0.0f)
        return true;
    float g_sign = gravity > 0.0f ? 1.0f : -1.0f;
    return g_sign * dir_y > down_cos;
}

// y component of the direction from `sleeper` to the other end of a canonical record whose stored normal
// (quantised, y part `dir_y_ab`) points from id_a to id_b: as stored when the sleeper is A, negated when B.
static inline float SleepWake_DirFromSleeper(int8_t dir_y_ab, EntityId id_a, EntityId sleeper)
{
    float y = (float)dir_y_ab / 127.0f;
    return sleeper == id_a ? y : -y;
}

//----------------------------------------------------------------------------------
// Wake evaluation and static treatment (world/world2d_sleep_wake.c): once per frame, called from world2d_contacts.c
//----------------------------------------------------------------------------------

// Decide and apply all wakes of this frame (events A to F above). The caller has filled s->prev and run
// ContactPersist_Sweep's records through `gone`. Every body woken is appended to s->woken (sorted before
// return). Returns the number woken.
int SleepWake_Resolve(ContactCache *c, ContactPersist *p, const GonePair *gone, int gone_count,
                      const SleepWakeHost *host, SleepWakeScratch *s);
// Clamp the sleep timer of awake bodies resting on an ageing support record, so they do not sleep and wake again.
void SleepWake_HoldAgeing(const ContactCache *c, const ContactPersist *p, const SleepWakeHost *host);
// Clear the stored warm impulses of every contact that touches a body woken this frame.
void SleepWake_ClearWarmOfWoken(ContactCache *c, const SleepWakeScratch *s);
// Make every body flagged BODY_STAT_STATIC immovable (zero inverse mass, inertia and velocity).
void ContactCache_MakeSleepersStatic(ContactCache *c);
// Recompute K_n / K_t of every contact that touches a static sleeper.
void ContactCache_RefreshEffectiveMass(ContactCache *c);

#endif // SLEEP_WAKE_H
