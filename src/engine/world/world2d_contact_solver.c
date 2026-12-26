/**********************************************************************************************
 *
 * 2D CONTACT SOLVER (pure)
 *
 * The SOLVE half of the contact pipeline described in world/contact_cache.h: the bottom-up solve order
 * (radix sort on contact height), warm starting, the sequential-impulse velocity iterations, the NGS
 * position iterations, the per-body results and the warm table rebuild. The data structures, the
 * allocation code and ContactCache_Add stay inline in the header (detection calls them per contact);
 * the functions here run once per frame over the whole cache, so a call boundary costs nothing, and
 * the small per-contact primitives below remain static inline in this one file so they still inline
 * into the iteration loops. Only world2d_contacts.c calls the entry points.
 *
 **********************************************************************************************/
#include "world/contact_cache.h"

//----------------------------------------------------------------------------------
// Sorting (bottom-up solve order)
//----------------------------------------------------------------------------------

// Map a contact height to a 16-bit sort key (descending flips it so the floor comes first).
static inline uint32_t ContactCache_SortKey(float y, float y_min, float inv_range, bool descending)
{
    float t = (y - y_min) * inv_range;
    uint32_t key = 0u;
    if (t > 0.0f) // NaN fails the test and maps to 0 (y_min).
        key = t >= 1.0f ? 65535u : (uint32_t)(t * 65535.0f);
    return descending ? 65535u - key : key;
}

// Stable two-pass LSD radix sort of order[] on a 16-bit height key. Gravity > 0 puts the largest y
// (the floor) first, gravity < 0 the smallest y first; gravity == 0 leaves emission order. Ties keep
// emission order. y_min/y_max bound the key range (the grid's vertical extent).
void ContactCache_Sort(ContactCache *c, float y_min, float y_max)
{
    int n = c->count;
    if (n <= 0 || !c->order || !c->order_tmp)
        return;
    for (int i = 0; i < n; i++)
        c->order[i] = (uint32_t)i;
    float range = y_max - y_min;
    if (c->gravity == 0.0f || !(range > 0.0f))
        return;
    bool descending = c->gravity > 0.0f;
    float inv_range = 1.0f / range;

    uint32_t count_lo[256] = {0}, count_hi[256] = {0};
    for (int i = 0; i < n; i++)
    {
        uint32_t key = ContactCache_SortKey(c->meta[i].py, y_min, inv_range, descending);
        count_lo[key & 255u]++;
        count_hi[key >> 8]++;
    }
    uint32_t sum_lo = 0, sum_hi = 0;
    for (int i = 0; i < 256; i++)
    {
        uint32_t lo = count_lo[i], hi = count_hi[i];
        count_lo[i] = sum_lo;
        count_hi[i] = sum_hi;
        sum_lo += lo;
        sum_hi += hi;
    }
    for (int i = 0; i < n; i++) // Pass 1: low byte, emission order in, stable scatter to scratch.
    {
        uint32_t key = ContactCache_SortKey(c->meta[i].py, y_min, inv_range, descending);
        c->order_tmp[count_lo[key & 255u]++] = (uint32_t)i;
    }
    for (int i = 0; i < n; i++) // Pass 2: high byte over pass 1's order.
    {
        uint32_t idx = c->order_tmp[i];
        uint32_t key = ContactCache_SortKey(c->meta[idx].py, y_min, inv_range, descending);
        c->order[count_hi[key >> 8]++] = idx;
    }
}

//----------------------------------------------------------------------------------
// Solver primitives
//----------------------------------------------------------------------------------

// Apply a normal impulse magnitude `dn` (pushes A along -n, B along +n) and a tangent impulse `dt_`
// (+t on A, -t on B). Slot 0 has zero inverse mass and inertia, so writes to it multiply by zero.
static inline void ContactSolver_ApplyImpulse(SolverBody *a, SolverBody *b, const SolverContact *k, float dn, float dtan)
{
    float nx = k->nx, ny = k->ny;
    float tx = -ny, ty = nx;
    float px = nx * dn - tx * dtan; // Impulse on B.
    float py = ny * dn - ty * dtan;
    a->vx -= a->inv_mass * px;
    a->vy -= a->inv_mass * py;
    a->w -= a->inv_inertia * (k->rax * py - k->ray * px);
    b->vx += b->inv_mass * px;
    b->vy += b->inv_mass * py;
    b->w += b->inv_inertia * (k->rbx * py - k->rby * px);
}

// ContactSolver_RelativeSpeeds lives in the header (the wake pass in world2d_sleep_wake.c uses it too).

// Apply last frame's accumulated impulses so the iterations only correct the change.
void ContactSolver_WarmStart(ContactCache *c)
{
    for (int i = 0; i < c->count; i++)
    {
        SolverContact *k = &c->contacts[i];
        if (k->lambda_n == 0.0f && k->lambda_t == 0.0f)
            continue;
        ContactSolver_ApplyImpulse(&c->bodies[k->body_a], &c->bodies[k->body_b], k, k->lambda_n, k->lambda_t);
    }
}

// One normal + friction visit of a contact (accumulated impulses, clamped).
static inline void ContactSolver_SolveContact(ContactCache *c, SolverContact *k)
{
    SolverBody *a = &c->bodies[k->body_a];
    SolverBody *b = &c->bodies[k->body_b];
    float closing, sliding;
    ContactSolver_RelativeSpeeds(a, b, k, &closing, &sliding);

    // Normal: drive the closing speed to -bias; the accumulated impulse can only push.
    float dl = (closing + k->bias) * k->inv_k_n;
    float l_new = fmaxf(k->lambda_n + dl, 0.0f);
    dl = l_new - k->lambda_n;
    k->lambda_n = l_new;
    if (dl != 0.0f)
        ContactSolver_ApplyImpulse(a, b, k, dl, 0.0f);

    // Friction: cancel sliding inside the cone |lambda_t| <= mu * lambda_n. The CLAMPED delta is applied.
    if (k->inv_k_t > 0.0f)
    {
        ContactSolver_RelativeSpeeds(a, b, k, &closing, &sliding);
        float dlt = -sliding * k->inv_k_t;
        float limit = k->friction * k->lambda_n;
        float lt_new = fmaxf(-limit, fminf(k->lambda_t + dlt, limit));
        dlt = lt_new - k->lambda_t;
        k->lambda_t = lt_new;
        if (dlt != 0.0f)
            ContactSolver_ApplyImpulse(a, b, k, 0.0f, dlt);
    }
}

// K iterations over the sorted order: forward on even iterations, reverse on odd, so the weight of a
// stack is carried both up and down.
void ContactSolver_VelocityIterations(ContactCache *c)
{
    int n = c->count;
    for (int it = 0; it < c->config.velocity_iterations; it++)
    {
        if ((it & 1) == 0)
            for (int q = 0; q < n; q++)
                ContactSolver_SolveContact(c, &c->contacts[c->order[q]]);
        else
            for (int q = n - 1; q >= 0; q--)
                ContactSolver_SolveContact(c, &c->contacts[c->order[q]]);
    }
}

// Remaining overlap of a contact after the position deltas so far: -sep = depth0 - n . (dp_b - dp_a).
static inline float ContactSolver_DepthNow(const ContactCache *c, const SolverContact *k)
{
    const SolverBody *a = &c->bodies[k->body_a];
    const SolverBody *b = &c->bodies[k->body_b];
    return k->depth0 - (k->nx * (b->dpx - a->dpx) + k->ny * (b->dpy - a->dpy));
}

// Move A and B apart by `delta` along n, split by inverse mass (a zero-inverse-mass body stays put).
static inline void ContactSolver_PushApart(ContactCache *c, const SolverContact *k, float delta)
{
    SolverBody *a = &c->bodies[k->body_a];
    SolverBody *b = &c->bodies[k->body_b];
    float total = a->inv_mass + b->inv_mass;
    if (!(total > 0.0f) || delta <= 0.0f)
        return;
    float wa = a->inv_mass / total;
    float wb = 1.0f - wa;
    a->dpx -= wa * delta * k->nx;
    a->dpy -= wa * delta * k->ny;
    b->dpx += wb * delta * k->nx;
    b->dpy += wb * delta * k->ny;
}

// Container walls are immovable and the AABB must end flush with them, so the whole remaining depth
// is removed at once (no beta, no max_correction, no slop). This rule is for CONTAINER contacts only.
static inline void ContactSolver_SnapToWall(ContactCache *c, const SolverContact *k)
{
    SolverBody *a = &c->bodies[k->body_a];
    if (!(a->inv_mass > 0.0f))
        return;
    float depth = ContactSolver_DepthNow(c, k);
    if (depth > 0.0f)
    {
        a->dpx -= depth * k->nx;
        a->dpy -= depth * k->ny;
    }
}

// NGS position phase for one visit: pair and solid-cell contacts (an ordinary static partner) are
// rate-limited soft corrections; container contacts snap (see above).
static inline void ContactSolver_PositionContact(ContactCache *c, const SolverContact *k, uint8_t kind)
{
    if (kind == CONTACT_KIND_CONTAINER)
    {
        ContactSolver_SnapToWall(c, k);
        return;
    }
    float violation = ContactSolver_DepthNow(c, k) - c->config.linear_slop; // -(sep + slop)
    if (violation > 0.0f)
        ContactSolver_PushApart(c, k, fminf(c->config.position_beta * violation, c->config.max_correction));
}

// Kp position iterations (same direction rule as the velocity phase) followed by one final sweep over
// the container contacts: the last forward/reverse pass may have pushed a floor-row body back into a
// wall, and the invariant "no AABB outside the grid" is owned by this sweep. Velocities are untouched.
void ContactSolver_PositionIterations(ContactCache *c)
{
    int n = c->count;
    for (int it = 0; it < c->config.position_iterations; it++)
    {
        if ((it & 1) == 0)
            for (int q = 0; q < n; q++)
            {
                uint32_t i = c->order[q];
                ContactSolver_PositionContact(c, &c->contacts[i], c->meta[i].kind);
            }
        else
            for (int q = n - 1; q >= 0; q--)
            {
                uint32_t i = c->order[q];
                ContactSolver_PositionContact(c, &c->contacts[i], c->meta[i].kind);
            }
    }
    for (int i = 0; i < c->container_end; i++)
        if (c->meta[i].kind == CONTACT_KIND_CONTAINER)
            ContactSolver_SnapToWall(c, &c->contacts[i]);
}

//----------------------------------------------------------------------------------
// Per-body results
//----------------------------------------------------------------------------------

// One pass over the contacts: per body the largest detected depth (sleep-inhibit guard). The per-frame
// flags and depth are cleared first; the id is NOT, so it survives to the end of the frame. Slot 0 is not written.
// A contact whose OTHER side was a sleeper at detection does not count: a static sleeper cannot yield, so
// keeping the body awake achieves nothing (wake rule F still wakes a sleeper embedded deeper than
// wake_embed_depth). Container and solid-cell contacts (other side = slot 0) always count.
void ContactSolver_AccumulateBodyStats(ContactCache *c)
{
    for (int s = 1; s < c->body_count; s++)
    {
        c->body_stats[s].max_depth0 = 0.0f;
        c->body_stats[s].flags = 0u;
    }
    for (int i = 0; i < c->count; i++)
    {
        const SolverContact *k = &c->contacts[i];
        int slots[2] = {k->body_a, k->body_b};
        // Flag that marks the partner of each side: side 0 (A) looks at B, side 1 (B) looks at A.
        const uint32_t partner_asleep[2] = {CONTACT_FLAG_B_SLEEPING, CONTACT_FLAG_A_SLEEPING};
        for (int side = 0; side < 2; side++)
        {
            if (slots[side] <= 0 || (k->flags & partner_asleep[side]))
                continue;
            BodyStats *s = &c->body_stats[slots[side]];
            if (k->depth0 > s->max_depth0)
                s->max_depth0 = k->depth0;
        }
    }
}

// Rebuild the warm table from the final contacts (lambda_n, lambda_t, n). The table grows by a
// non-fatal allocation; if growth fails the old table is reused and entries beyond load 0.5 are
// dropped (stats.warm_dropped), so the next frame starts those contacts cold. The first entry for a
// key wins.
void ContactCache_StoreWarm(ContactCache *c)
{
    int needed = ContactCache_NextPow2(c->count * 2, 64);
    if (needed > c->warm_capacity)
    {
        size_t bytes = (size_t)needed * sizeof(WarmEntry);
        WarmEntry *table = (WarmEntry *)TryAllocateBytes(bytes);
        if (table)
        {
            if (c->warm)
                Deallocate((void **)&c->warm, c->warm_bytes);
            c->warm = table;
            c->warm_bytes = bytes;
            c->warm_capacity = needed;
            int log2 = 0;
            while ((1 << log2) < needed)
                log2++;
            c->warm_log2 = log2;
        }
        else
            c->alloc_failed = true;
    }
    c->warm_count = 0;
    int impulse_contacts = 0;
    for (int i = 0; i < c->count; i++)
        if (c->contacts[i].lambda_n > 0.0f)
            impulse_contacts++;
    c->stats.impulse_contacts = impulse_contacts;
    if (!c->warm)
    {
        c->stats.warm_dropped = c->count;
        c->prev_dt = 0.0f;
        return;
    }
    memset(c->warm, 0, c->warm_bytes);
    uint32_t mask = (uint32_t)c->warm_capacity - 1u;
    int limit = c->warm_capacity / 2;
    for (int i = 0; i < c->count; i++)
    {
        const SolverContact *k = &c->contacts[i];
        const ContactMeta *m = &c->meta[i];
        uint64_t key = 0u;
        if (m->kind == CONTACT_KIND_PAIR)
            key = ContactKey_Pair(m->id_a, m->id_b);
        else if (m->kind == CONTACT_KIND_CONTAINER)
            key = ContactKey_Container(m->id_a, (int)m->aux);
        else
            key = ContactKey_SolidCell(m->id_a, (int)m->aux);
        if (key == 0u || (k->lambda_n == 0.0f && k->lambda_t == 0.0f))
            continue; // Nothing worth remembering.
        if (c->warm_count >= limit)
        {
            c->stats.warm_dropped++;
            continue;
        }
        uint32_t h = ContactWarm_Hash(key, c->warm_log2);
        bool duplicate = false;
        while (c->warm[h].key != 0u)
        {
            if (c->warm[h].key == key)
            {
                duplicate = true;
                break;
            }
            h = (h + 1u) & mask;
        }
        if (duplicate)
            continue;
        c->warm[h] = (WarmEntry){key, k->lambda_n, k->lambda_t, k->nx, k->ny};
        c->warm_count++;
    }
    c->prev_dt = c->dt;
}
