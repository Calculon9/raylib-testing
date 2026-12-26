/**********************************************************************************************
 *
 * STATIC SLEEPERS AND EVENT WAKING: wake evaluation and static treatment
 *
 * The per-frame decision code of world/sleep_wake.h (which documents the wake events A to F and the loud
 * versus quiet rule): evaluating the wake events, holding sleep onset while a support record ages, clearing
 * the warm impulses of woken bodies, and making sleepers immovable before the solve. These run once per frame
 * over the contacts or records and are called only from world2d_contacts.c, so they live here rather than as
 * header-only code. The small list, support-side and query helpers stay inline in the header.
 *
 **********************************************************************************************/
#include <stdlib.h> // qsort
#include "world/sleep_wake.h"

// Wake one body through the host and remember it. Returns true if it was asleep.
static bool SleepWake_Commit(const SleepWakeHost *host, SleepWakeScratch *s, EntityId id, bool loud)
{
    if (id == INVALID_ENTITY_ID || !host->wake(host->user, id, loud))
        return false;
    SleepWake_ListPush(s, &s->woken, &s->woken_count, &s->woken_capacity, id);
    return true;
}

// Mark the sleeping side of every sleeper contact with the events A, B, E and F (contact-based rules).
static void SleepWake_MarkContactEvents(ContactCache *c)
{
    for (int i = 0; i < c->count; i++)
    {
        const SolverContact *k = &c->contacts[i];
        bool a_sleeps = (k->flags & CONTACT_FLAG_A_SLEEPING) != 0u;
        bool b_sleeps = (k->flags & CONTACT_FLAG_B_SLEEPING) != 0u;
        if (a_sleeps == b_sleeps)
            continue; // Both awake (nothing to wake) or both asleep (a sensor pair; no awake side).
        int sleeper = a_sleeps ? k->body_a : k->body_b;
        int other = a_sleeps ? k->body_b : k->body_a;
        if (sleeper <= 0)
            continue;
        const SolverBody *sb = &c->bodies[sleeper];
        if (sb->inv_mass == 0.0f && sb->inv_inertia == 0.0f)
            continue; // Position-locked: nothing a wake could change.
        bool rotor = sb->inv_mass == 0.0f;
        uint32_t mark = 0u;

        if (other > 0)
        {
            // Closing speed of the awake body toward the sleeper (the sleeper's own velocity is zero).
            float closing, sliding;
            ContactSolver_RelativeSpeeds(&c->bodies[k->body_a], &c->bodies[k->body_b], k, &closing, &sliding);
            float approach = a_sleeps ? -closing : closing;
            if (approach > c->wake_v_thr)
                mark |= rotor ? BODY_STAT_WAKE_QUIET : BODY_STAT_WAKE_LOUD; // A. IMPACT
            if (k->flags & CONTACT_FLAG_NEW)
                mark |= BODY_STAT_WAKE_QUIET;                                  // B. NEW CONTACT
            if (c->bodies[other].inv_mass == 0.0f && approach > c->config.wake_kinematic_speed_min)
                mark |= BODY_STAT_WAKE_QUIET;                                  // E. KINEMATIC TOUCH
        }
        if (!rotor && k->depth0 > c->config.wake_embed_depth)
            mark |= BODY_STAT_WAKE_QUIET;                                      // F. EMBEDDED (pair or static contact)
        c->body_stats[sleeper].flags |= mark;
    }
}

// Decide and apply all wakes of this frame. The caller has filled s->prev (bodies loudly woken since the last
// pass) and run ContactPersist_Sweep's records through `gone`. Order:
//   1. C. SUPPORT LOST from the delivered gone records, then D. NEIGHBOUR WAKES from the persistence records.
//      Both are woken at once; neither depends on contact order, and a body woken here propagates NEXT frame
//      (it is not in s->prev), so nothing cascades within the pass.
//   2. A, B, E, F from the contacts, marked on body_stats and then committed in slot order (loud wins).
// Every body woken is appended to s->woken (sorted before return). Returns the number woken.
int SleepWake_Resolve(ContactCache *c, ContactPersist *p, const GonePair *gone, int gone_count,
                      const SleepWakeHost *host, SleepWakeScratch *s)
{
    s->woken_count = 0;

    // C. SUPPORT LOST: wake an asleep end that rested on the other end of a pair that has gone. A plain grace
    // expiry (neither NOTED nor LAST_CARRIED) may only be flicker, so the bodies are first checked for
    // adjacency; if they are still adjacent the record is re-armed instead and the sleeper stays asleep. A
    // deliberate loss (NoteGone, or a carry that stopped) wakes at once, exactly as before. If the record
    // cannot be re-armed (allocation failure) the sleeper is woken, as before.
    for (int i = 0; i < gone_count; i++)
    {
        const GonePair *g = &gone[i];
        EntityId ends[2] = {g->id_a, g->id_b};
        bool deliberate = (g->flags & (GONE_NOTED | GONE_LAST_CARRIED)) != 0u;
        bool checked = false, rearmed = false; // The adjacency answer is asked at most once per pair.
        for (int e = 0; e < 2; e++)
        {
            if (host->sleeper_kind(host->user, ends[e]) != SLEEPER_DYNAMIC)
                continue;
            if (!SleepWake_IsSupportSide(SleepWake_DirFromSleeper(g->dir_y, g->id_a, ends[e]), c->gravity,
                                         c->config.support_down_cos))
                continue;
            if (!deliberate && !checked)
            {
                checked = true;
                rearmed = host->still_adjacent && host->still_adjacent(host->user, g->id_a, g->id_b) &&
                          ContactPersist_Rearm(p, g);
            }
            if (!rearmed)
                SleepWake_Commit(host, s, ends[e], true);
        }
    }

    // D. NEIGHBOUR WAKES: a body loudly woken last frame releases the sleepers that rested on it, if the pair
    // touched or was carried on the frame before this one or on this one (last_stamp >= stamp - 1). Read from the records so the wave does not depend
    // on fresh SAT contacts (the woken body has usually moved by now).
    if (s->prev_count > 0 && p->records && p->stamp > 0u)
    {
        if (s->prev_count > 1)
            qsort(s->prev, (size_t)s->prev_count, sizeof(EntityId), ContactPersist_CompareIds);
        for (int i = 0; i < p->capacity; i++)
        {
            const PersistRecord *r = &p->records[i];
            if (!ContactPersist_RecordLive(r) || r->last_stamp + 1u < p->stamp)
                continue;
            EntityId ends[2] = {r->id_a, r->id_b};
            for (int e = 0; e < 2; e++)
            {
                EntityId woken_end = ends[1 - e], sleeper = ends[e];
                if (!ContactPersist_IdListed(s->prev, s->prev_count, woken_end) ||
                    host->sleeper_kind(host->user, sleeper) != SLEEPER_DYNAMIC)
                    continue;
                if (SleepWake_IsSupportSide(SleepWake_DirFromSleeper(r->dir_y, r->id_a, sleeper), c->gravity,
                                            c->config.support_down_cos))
                    SleepWake_Commit(host, s, sleeper, true);
            }
        }
    }

    // A, B, E, F from this frame's contacts.
    if (c->bodies && c->body_stats)
    {
        SleepWake_MarkContactEvents(c);
        for (int slot = 1; slot < c->body_count; slot++)
        {
            uint32_t flags = c->body_stats[slot].flags;
            if (flags & BODY_STAT_WAKE_LOUD)
                SleepWake_Commit(host, s, c->body_stats[slot].id, true);
            else if (flags & BODY_STAT_WAKE_QUIET)
                SleepWake_Commit(host, s, c->body_stats[slot].id, false);
        }
    }

    if (s->woken_count > 1)
        qsort(s->woken, (size_t)s->woken_count, sizeof(EntityId), ContactPersist_CompareIds);
    return s->woken_count;
}

// SLEEP-ONSET HOLD: an awake body must not fall asleep while a support record under it is ageing (untouched
// for 0 < unseen_time < grace), because the record would then expire during the short sleep and rule C would
// wake it again (the sleep/wake cycle). The host clamps the end's sleep timer one frame short of sleeping, so
// it keeps its accrued quiet time and sleeps on the first frame the record is touched again. Uses the list
// ContactPersist_Sweep built, and the same support-side test as rule C. Call after Sweep, before the next
// frame's Newtonoid_Integrate (which decides sleep). The host ignores bodies that are already asleep.
void SleepWake_HoldAgeing(const ContactCache *c, const ContactPersist *p, const SleepWakeHost *host)
{
    if (!host->hold_sleep)
        return;
    for (int i = 0; i < p->ageing_count; i++)
    {
        const AgeingPair *a = &p->ageing[i];
        EntityId ends[2] = {a->id_a, a->id_b};
        for (int e = 0; e < 2; e++)
            if (SleepWake_IsSupportSide(SleepWake_DirFromSleeper(a->dir_y, a->id_a, ends[e]), c->gravity,
                                        c->config.support_down_cos))
                host->hold_sleep(host->user, ends[e]);
    }
}

// A woken body starts its first dynamic solve with no stored impulse: whatever the warm table held was built
// while the body was static (or against a body that was static), so it would be a one-frame transient. Call
// after any late detection, so the late contacts are cleared too.
void SleepWake_ClearWarmOfWoken(ContactCache *c, const SleepWakeScratch *s)
{
    if (s->woken_count <= 0 || !c->body_stats)
        return;
    for (int slot = 1; slot < c->body_count; slot++)
        if (SleepWake_WasWoken(s, c->body_stats[slot].id))
            c->body_stats[slot].flags |= BODY_STAT_WOKE_NOW;
    for (int i = 0; i < c->count; i++)
    {
        SolverContact *k = &c->contacts[i];
        if ((c->body_stats[k->body_a].flags | c->body_stats[k->body_b].flags) & BODY_STAT_WOKE_NOW)
        {
            k->lambda_n = 0.0f;
            k->lambda_t = 0.0f;
        }
    }
}

//----------------------------------------------------------------------------------
// Static treatment
//----------------------------------------------------------------------------------

// Make every body flagged BODY_STAT_STATIC immovable: zero inverse mass and inertia, zero working velocity.
void ContactCache_MakeSleepersStatic(ContactCache *c)
{
    if (!c->bodies || !c->body_stats)
        return;
    for (int slot = 1; slot < c->body_count; slot++)
    {
        if (!(c->body_stats[slot].flags & BODY_STAT_STATIC))
            continue;
        SolverBody *b = &c->bodies[slot];
        b->inv_mass = 0.0f;
        b->inv_inertia = 0.0f;
        b->vx = b->vy = b->w = 0.0f;
    }
}

// Recompute K_n / K_t of every contact that touches a static sleeper. A contact whose two bodies are both
// immovable (a sleeper against the container or a solid cell) gets inverse K = 0: the solver then computes a
// zero impulse for it without any branch in the hot loop.
void ContactCache_RefreshEffectiveMass(ContactCache *c)
{
    if (!c->bodies || !c->body_stats)
        return;
    for (int i = 0; i < c->count; i++)
    {
        SolverContact *k = &c->contacts[i];
        if (!((c->body_stats[k->body_a].flags | c->body_stats[k->body_b].flags) & BODY_STAT_STATIC))
            continue;
        float k_n, k_t;
        ContactCache_EffectiveMass(&c->bodies[k->body_a], &c->bodies[k->body_b], k->rax, k->ray, k->rbx, k->rby,
                                   k->nx, k->ny, &k_n, &k_t);
        k->inv_k_n = k_n > 1e-8f ? 1.0f / k_n : 0.0f;
        k->inv_k_t = k_t > 1e-8f ? 1.0f / k_t : 0.0f;
    }
}
