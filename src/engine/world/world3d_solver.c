/**********************************************************************************************
*
WORLD 3D SOLVER MODULE (implementation)
*
The 3D world's per-step contact handling after detection: waking sleepers, the touch events, the sequential-impulse
solve (warm start, velocity iterations, NGS position iterations) and the sleep islands. The 2D counterpart is
world2d_contact_solver.c. The step that calls these in order (Step) is in world3d.c; the shared types and helpers are in
world/world3d_internal.h.
*
**********************************************************************************************/
#include "world/world3d_internal.h"

//----------------------------------------------------------------------------------
// Wake, events, sensors
//----------------------------------------------------------------------------------

// The wake rules (the 2D engine's events, applied until nothing changes, so a wake runs through a sleeping pile):
// a sleeper that touches nothing has lost its support; one embedded deeper than the wake depth had the world change
// under it; and one touched by an awake body is woken by it. Sensors wake nothing.
void WakeSleepers(World3d *w)
{
    // Support lost and embedding: count each sleeper's (non-sensor) contacts in the island scratch.
    for (int i = 0; i < w->bodies.count; i++)
    {
        w->island[i] = 0;
    }
    for (int i = 0; i < w->contacts.count; i++)
    {
        const Contact3d *k = &CONTACTS(w)[i];
        if (BODIES(w)[k->body_a].sensor || (k->body_b >= 0 && BODIES(w)[k->body_b].sensor))
        {
            continue;
        }
        bool embedded = k->depth0 > w->config.wake_embed_depth;
        w->island[k->body_a]++;
        if (embedded && IsAsleep(w, k->body_a))
        {
            Body3d_Wake(&BODIES(w)[k->body_a]);
        }
        if (k->body_b >= 0)
        {
            w->island[k->body_b]++;
            if (embedded && IsAsleep(w, k->body_b))
            {
                Body3d_Wake(&BODIES(w)[k->body_b]);
            }
        }
    }
    for (int i = 0; i < w->bodies.count; i++)
    {
        if (BODIES(w)[i].asleep && w->island[i] == 0)
        {
            Body3d_Wake(&BODIES(w)[i]);
        }
    }

    // Awake bodies wake the sleepers they touch, until no more wake.
    bool changed = true;
    for (int pass = 0; changed && pass <= w->bodies.count; pass++)
    {
        changed = false;
        for (int i = 0; i < w->contacts.count; i++)
        {
            const Contact3d *k = &CONTACTS(w)[i];
            if (k->body_b < 0 || BODIES(w)[k->body_a].sensor || BODIES(w)[k->body_b].sensor)
            {
                continue;
            }
            if (IsAwakeDynamic(w, k->body_a) && IsAsleep(w, k->body_b))
            {
                Body3d_Wake(&BODIES(w)[k->body_b]);
                changed = true;
            }
            else if (IsAwakeDynamic(w, k->body_b) && IsAsleep(w, k->body_a))
            {
                Body3d_Wake(&BODIES(w)[k->body_a]);
                changed = true;
            }
        }
    }
}

// Append one event; dropped when memory runs out.
static void PushEvent(World3d *w, World3dEvent event)
{
    LArray_Push(&w->events, &event);
}

// A touch's key fields: what body A touches and which one.
static World3dEvent EventOfTouch(uint64_t touch, bool begin)
{
    return (World3dEvent){.begin = begin,
                          .body = (int)((touch >> 48) & 0xFFF),
                          .kind = (World3dTouchKind)(touch >> 60),
                          .other = (int)((touch >> 30) & 0x3FFFF)};
}

// Sort an array of keys in place (heap sort: no allocation, and no worst case).
static void SortKeys(uint64_t *keys, int count)
{
    // Build a max-heap, then move the largest to the end one at a time.
    for (int start = (count / 2) - 1; start >= 0; start--)
    {
        for (int root = start;;)
        {
            int child = (2 * root) + 1;
            if (child >= count)
            {
                break;
            }
            if (child + 1 < count && keys[child + 1] > keys[child])
            {
                child++;
            }
            if (keys[root] >= keys[child])
            {
                break;
            }
            uint64_t swap = keys[root];
            keys[root] = keys[child];
            keys[child] = swap;
            root = child;
        }
    }
    for (int end = count - 1; end > 0; end--)
    {
        uint64_t swap = keys[0];
        keys[0] = keys[end];
        keys[end] = swap;
        for (int root = 0;;)
        {
            int child = (2 * root) + 1;
            if (child >= end)
            {
                break;
            }
            if (child + 1 < end && keys[child + 1] > keys[child])
            {
                child++;
            }
            if (keys[root] >= keys[child])
            {
                break;
            }
            swap = keys[root];
            keys[root] = keys[child];
            keys[child] = swap;
            root = child;
        }
    }
}

// The touch events of this step: this step's touches (contact keys without the feature, sorted, unique) against last
// step's. A new touch is a begin, with the fastest closing speed of its contacts; a vanished one is an end.
void UpdateTouches(World3d *w)
{
    // This step's touch keys, sorted, with repeats dropped.
    w->touches.count = 0;
    for (int i = 0; i < w->contacts.count; i++)
    {
        uint64_t touch = CONTACTS(w)[i].key & ~FEATURE_MASK;
        LArray_Push(&w->touches, &touch);
    }
    uint64_t *touches = TOUCHES(w->touches);
    const uint64_t *previous = TOUCHES(w->touches_previous);
    SortKeys(touches, w->touches.count);
    int unique = 0;
    for (int i = 0; i < w->touches.count; i++)
    {
        if (unique == 0 || touches[unique - 1] != touches[i])
        {
            touches[unique++] = touches[i];
        }
    }
    w->touches.count = unique;

    // Merge the two sorted lists: keys only in this step's began, keys only in last step's ended.
    int p = 0, c = 0;
    while (p < w->touches_previous.count || c < w->touches.count)
    {
        uint64_t prev = (p < w->touches_previous.count) ? previous[p] : UINT64_MAX;
        uint64_t cur = (c < w->touches.count) ? touches[c] : UINT64_MAX;
        if (prev == cur)
        {
            p++;
            c++;
            continue;
        }
        if (cur < prev)
        {
            // Began: its fastest-closing contact gives the impact speed, point and normal.
            World3dEvent event = EventOfTouch(cur, true);
            for (int i = 0; i < w->contacts.count; i++)
            {
                const Contact3d *k = &CONTACTS(w)[i];
                if ((k->key & ~FEATURE_MASK) != cur)
                {
                    continue;
                }
                Vector3d relative = Body3d_PointVelocity(&BODIES(w)[k->body_a], k->point);
                if (k->body_b >= 0)
                {
                    relative = VectorDiff_3d(relative, Body3d_PointVelocity(&BODIES(w)[k->body_b], k->point));
                }
                float closing = -VectorDot_3d(k->normal, relative);
                if (closing >= event.impact_speed || (event.normal.x == 0.0f && event.normal.y == 0.0f && event.normal.z == 0.0f))
                {
                    event.impact_speed = fmaxf(closing, 0.0f);
                    event.point = k->point;
                    event.normal = k->normal;
                }
                event.sensor = BODIES(w)[k->body_a].sensor || (k->body_b >= 0 && BODIES(w)[k->body_b].sensor);
            }
            PushEvent(w, event);
            c++;
        }
        else
        {
            World3dEvent event = EventOfTouch(prev, false);
            event.sensor = BODIES(w)[event.body].sensor ||
                           (event.kind == WORLD3D_TOUCH_BODY && BODIES(w)[event.other].sensor);
            PushEvent(w, event);
            p++;
        }
    }

    // This step's touches become last step's (swap the two lists, so neither is reallocated every step).
    LArray swap = w->touches_previous;
    w->touches_previous = w->touches;
    w->touches = swap;
    w->touches.count = 0;
}

// Put the contacts that are solved first: neither side a sensor, and at least one side awake and dynamic. The others
// (between sleepers, or with a static body) were only needed for waking and events. Sets active_count.
void PartitionActiveContacts(World3d *w)
{
    int active = 0;
    for (int i = 0; i < w->contacts.count; i++)
    {
        const Contact3d *k = &CONTACTS(w)[i];
        bool sensor = BODIES(w)[k->body_a].sensor || (k->body_b >= 0 && BODIES(w)[k->body_b].sensor);
        if (!sensor && (IsAwakeDynamic(w, k->body_a) || IsAwakeDynamic(w, k->body_b)))
        {
            Contact3d swap = CONTACTS(w)[active];
            CONTACTS(w)[active] = CONTACTS(w)[i];
            CONTACTS(w)[i] = swap;
            active++;
        }
    }
    w->active_count = active;
}

//----------------------------------------------------------------------------------
// Solve
//----------------------------------------------------------------------------------

// Two unit tangents at right angles to the unit normal n and to each other (chosen the same way every step, so warm
// started friction impulses keep their meaning).
static void TangentsOf(Vector3d n, Vector3d *out_t1, Vector3d *out_t2)
{
    Vector3d helper = (fabsf(n.x) < 0.57f) ? (Vector3d){1.0f, 0.0f, 0.0f} : (Vector3d){0.0f, 1.0f, 0.0f};
    *out_t1 = VectorNormalize_3d(VectorCross_3d(n, helper));
    *out_t2 = VectorCross_3d(n, *out_t1);
}

// The inverse mass and inverse inertia a body has in the solve: none for a sleeper (it is not moved), as for slot 0
// in the 2D solver.
static float SolveInverseMass(const World3d *w, int i)
{
    return IsAwakeDynamic(w, i) ? BODIES(w)[i].inv_mass : 0.0f;
}

// 1 / the effective mass of the contact along direction `dir`: how much the bodies' relative speed along it changes
// per unit impulse (inverse masses plus the turning each arm adds). 0 when nothing can move.
static float InverseEffectiveMass(const World3d *w, const Contact3d *k, Vector3d dir)
{
    float sum = 0.0f;
    if (IsAwakeDynamic(w, k->body_a))
    {
        sum += BODIES(w)[k->body_a].inv_mass +
               VectorDot_3d(dir, VectorCross_3d(Basis3d_MultiplyVector(w->inv_inertia[k->body_a], VectorCross_3d(k->arm_a, dir)),
                                                k->arm_a));
    }
    if (IsAwakeDynamic(w, k->body_b))
    {
        sum += BODIES(w)[k->body_b].inv_mass +
               VectorDot_3d(dir, VectorCross_3d(Basis3d_MultiplyVector(w->inv_inertia[k->body_b], VectorCross_3d(k->arm_b, dir)),
                                                k->arm_b));
    }
    return (sum > 1e-9f) ? 1.0f / sum : 0.0f;
}

// The relative velocity of A against B at the contact.
static Vector3d RelativeVelocity(const World3d *w, const Contact3d *k)
{
    Vector3d v = Body3d_PointVelocity(&BODIES(w)[k->body_a], k->point);
    if (k->body_b >= 0)
    {
        v = VectorDiff_3d(v, Body3d_PointVelocity(&BODIES(w)[k->body_b], k->point));
    }
    return v;
}

// Apply impulse `p` at the contact: + to A, - to B (only to awake dynamic bodies).
static void ApplyContactImpulse(World3d *w, const Contact3d *k, Vector3d p)
{
    if (IsAwakeDynamic(w, k->body_a))
    {
        Body3d_ApplyImpulse(&BODIES(w)[k->body_a], p, k->point, &w->inv_inertia[k->body_a]);
    }
    if (IsAwakeDynamic(w, k->body_b))
    {
        Body3d_ApplyImpulse(&BODIES(w)[k->body_b], VectorScale_3d(p, -1.0f), k->point, &w->inv_inertia[k->body_b]);
    }
}

// Find last step's impulses for `key`, or NULL.
static const World3dWarm *FindWarm(const World3d *w, uint64_t key)
{
    if (!w->warm || w->warm_capacity <= 0)
    {
        return NULL;
    }
    uint32_t mask = (uint32_t)w->warm_capacity - 1u;
    uint32_t h = ContactWarm_Hash(key, w->warm_log2); // The 2D warm table's hash
    for (int probe = 0; probe < w->warm_capacity; probe++)
    {
        const World3dWarm *entry = &w->warm[h];
        if (entry->key == key)
        {
            return entry;
        }
        if (entry->key == 0u)
        {
            return NULL;
        }
        h = (h + 1u) & mask;
    }
    return NULL;
}

// Rebuild the warm table from this step's contacts (load at most a half): the solved ones with their new impulses,
// and those between sleepers with the impulses they carried, so a woken pile starts from its resting pushes. On a
// failed allocation the table is emptied, so the next step simply starts cold.
void StoreWarm(World3d *w)
{
    int log2 = 0;
    int capacity = NextPow2(w->contacts.count * 2, 64, &log2);
    if (capacity != w->warm_capacity)
    {
        FreeArray((void **)&w->warm, w->warm_capacity, sizeof(World3dWarm));
        w->warm = (World3dWarm *)TryAllocateBytes((size_t)capacity * sizeof(World3dWarm));
        w->warm_capacity = w->warm ? capacity : 0;
        w->warm_log2 = log2;
        if (!w->warm)
        {
            return;
        }
    }
    else
    {
        MemorySet(w->warm, 0, (size_t)capacity * sizeof(World3dWarm));
    }
    uint32_t mask = (uint32_t)capacity - 1u;
    for (int i = 0; i < w->contacts.count; i++)
    {
        const Contact3d *k = &CONTACTS(w)[i];
        uint32_t h = ContactWarm_Hash(k->key, log2);
        while (w->warm[h].key != 0u && w->warm[h].key != k->key)
        {
            h = (h + 1u) & mask;
        }
        w->warm[h] = (World3dWarm){k->key, k->lambda_n, k->lambda_t1, k->lambda_t2};
    }
}

// Work out each solved contact's arms, tangents, effective masses, material and bounce target, then warm start them;
// the contacts that are not solved only pick up their stored impulses (kept for when they are solved again).
void PrepareContacts(World3d *w, const StaticWorld *world)
{
    const ContactSolverConfig *config = &w->config;
    for (int i = 0; i < w->active_count; i++)
    {
        Contact3d *k = &CONTACTS(w)[i];
        const Body3d *a = &BODIES(w)[k->body_a];
        const Body3d *b = (k->body_b >= 0) ? &BODIES(w)[k->body_b] : NULL;
        k->arm_a = VectorDiff_3d(k->point, a->position);
        k->arm_b = b ? VectorDiff_3d(k->point, b->position) : ZERO_VECTOR_3D;
        TangentsOf(k->normal, &k->tangent1, &k->tangent2);
        k->mass_n = InverseEffectiveMass(w, k, k->normal);
        k->mass_t1 = InverseEffectiveMass(w, k, k->tangent1);
        k->mass_t2 = InverseEffectiveMass(w, k, k->tangent2);

        // Materials combine by geometric mean, as in the 2D engine (a 0.9 body on a 0.4 wall bounces at about 0.6). A
        // matter body's own values are first scaled by the surface of the cell the contact touches (its material's grip
        // and bounce; 1 and 1 for any other body), so an icy patch slips and a rubber one bounces.
        float grip_a, bounce_a, grip_b = 1.0f, bounce_b = 1.0f;
        MatterBody3d_SurfaceAt(a, k->point, &grip_a, &bounce_a);
        if (b)
        {
            MatterBody3d_SurfaceAt(b, k->point, &grip_b, &bounce_b);
        }
        float restitution = fminf(sqrtf((a->restitution * bounce_a) * (b ? b->restitution * bounce_b : world->restitution)),
                                  1.0f);
        k->friction = sqrtf((a->friction * grip_a) * (b ? b->friction * grip_b : world->friction));
        // Bounce only above the restitution threshold, so resting contacts (about g * dt of closing speed) stay still.
        // Measured here, before any contact is warm started, so the bounce answers the bodies' own approach and not
        // another contact's stored push.
        float closing = VectorDot_3d(k->normal, RelativeVelocity(w, k));
        k->bias = (closing < -config->restitution_threshold) ? -restitution * closing : 0.0f;
    }

    // Warm start: last step's impulses for each contact, applied now (solved ones only); the iterations only correct
    // the change.
    for (int i = 0; i < w->contacts.count; i++)
    {
        Contact3d *k = &CONTACTS(w)[i];
        const World3dWarm *warm = FindWarm(w, k->key);
        w->warm_hits += warm ? 1 : 0;
        k->lambda_n = warm ? warm->lambda_n : 0.0f;
        k->lambda_t1 = warm ? warm->lambda_t1 : 0.0f;
        k->lambda_t2 = warm ? warm->lambda_t2 : 0.0f;
        if (warm && i < w->active_count)
        {
            Vector3d p = VectorSum_3d(VectorScale_3d(k->normal, k->lambda_n),
                                      VectorSum_3d(VectorScale_3d(k->tangent1, k->lambda_t1),
                                                   VectorScale_3d(k->tangent2, k->lambda_t2)));
            ApplyContactImpulse(w, k, p);
        }
    }
}

// One contact's friction along a tangent: the impulse that stops sliding along it, the accumulated total clamped to
// the Coulomb limit (friction x the normal impulse).
static void SolveFriction(World3d *w, Contact3d *k, Vector3d tangent, float mass, float *lambda)
{
    float speed = VectorDot_3d(tangent, RelativeVelocity(w, k));
    float limit = k->friction * k->lambda_n;
    float total = fminf(fmaxf(*lambda - (speed * mass), -limit), limit);
    float delta = total - *lambda;
    *lambda = total;
    ApplyContactImpulse(w, k, VectorScale_3d(tangent, delta));
}

// The velocity iterations: friction, then the normal impulse that removes the closing speed (or reaches the bounce
// target), its accumulated total kept >= 0 (a contact pushes, never pulls).
void VelocityIterations(World3d *w)
{
    for (int iteration = 0; iteration < w->config.velocity_iterations; iteration++)
    {
        for (int i = 0; i < w->active_count; i++)
        {
            Contact3d *k = &CONTACTS(w)[i];
            SolveFriction(w, k, k->tangent1, k->mass_t1, &k->lambda_t1);
            SolveFriction(w, k, k->tangent2, k->mass_t2, &k->lambda_t2);
            float speed = VectorDot_3d(k->normal, RelativeVelocity(w, k));
            float total = fmaxf(k->lambda_n - ((speed - k->bias) * k->mass_n), 0.0f);
            float delta = total - k->lambda_n;
            k->lambda_n = total;
            ApplyContactImpulse(w, k, VectorScale_3d(k->normal, delta));
        }
    }
}

// The position iterations (NGS, as in the 2D solver): each contact's remaining overlap is tracked by projection
// (depth now = depth at detection - n . (dp_a - dp_b)), and a fraction of what is above the slop is removed by moving
// the bodies apart in proportion to their inverse masses (no speed is added, so no energy is injected).
void PositionIterations(World3d *w)
{
    const ContactSolverConfig *config = &w->config;
    for (int iteration = 0; iteration < config->position_iterations; iteration++)
    {
        for (int i = 0; i < w->active_count; i++)
        {
            const Contact3d *k = &CONTACTS(w)[i];
            const float inv_a = SolveInverseMass(w, k->body_a);
            const float inv_b = SolveInverseMass(w, k->body_b);
            const float weights = inv_a + inv_b;
            if (weights <= 0.0f)
            {
                continue;
            }
            Vector3d moved = w->position_delta[k->body_a];
            if (k->body_b >= 0)
            {
                moved = VectorDiff_3d(moved, w->position_delta[k->body_b]);
            }
            float depth = k->depth0 - VectorDot_3d(k->normal, moved);
            float correction = fminf(config->position_beta * (depth - config->linear_slop), config->max_correction);
            if (correction <= 0.0f)
            {
                continue;
            }
            float share = correction / weights;
            w->position_delta[k->body_a] = VectorSum_3d(w->position_delta[k->body_a], VectorScale_3d(k->normal, share * inv_a));
            if (k->body_b >= 0)
            {
                w->position_delta[k->body_b] =
                    VectorDiff_3d(w->position_delta[k->body_b], VectorScale_3d(k->normal, share * inv_b));
            }
        }
    }
}

//----------------------------------------------------------------------------------
// Sleeping
//----------------------------------------------------------------------------------

// The island (union-find root) of body i, flattening the path as it goes.
static int IslandRoot(int *parent, int i)
{
    while (parent[i] != i)
    {
        parent[i] = parent[parent[i]];
        i = parent[i];
    }
    return i;
}

// Sleep timers and islands: an awake body slower than the sleep speeds gains time, any other restarts; the awake
// bodies joined by solved contacts form islands, and an island whose every body has been slow for the time to sleep
// falls asleep together (velocities zeroed), so nothing sleeps while something it rests on or holds up still moves.
void SleepIslands(World3d *w, float dt)
{
    const int count = w->bodies.count;
    for (int i = 0; i < count; i++)
    {
        Body3d *body = &BODIES(w)[i];
        w->island[i] = i;
        if (!IsAwakeDynamic(w, i))
        {
            continue;
        }
        const float surface_speed = VectorMagnitude_3d(body->linear_velocity) +
                                    (VectorMagnitude_3d(body->angular_velocity) * BodyReach(body));
        bool slow = surface_speed < WORLD3D_SLEEP_SPEED;
        body->sleep_timer = slow ? body->sleep_timer + dt : 0.0f;
    }
    for (int i = 0; i < w->active_count; i++)
    {
        const Contact3d *k = &CONTACTS(w)[i];
        if (IsAwakeDynamic(w, k->body_a) && IsAwakeDynamic(w, k->body_b))
        {
            int ra = IslandRoot(w->island, k->body_a);
            int rb = IslandRoot(w->island, k->body_b);
            if (ra != rb)
            {
                w->island[ra] = rb;
            }
        }
    }
    // Each island's least sleep time, kept at its root (in the position deltas' x, free after integration).
    for (int i = 0; i < count; i++)
    {
        w->position_delta[i].x = INFINITY;
    }
    for (int i = 0; i < count; i++)
    {
        if (IsAwakeDynamic(w, i))
        {
            int root = IslandRoot(w->island, i);
            w->position_delta[root].x = fminf(w->position_delta[root].x, BODIES(w)[i].sleep_timer);
        }
    }
    for (int i = 0; i < count; i++)
    {
        if (IsAwakeDynamic(w, i) && w->position_delta[IslandRoot(w->island, i)].x >= BODY2D_TIME_TO_SLEEP)
        {
            Body3d *body = &BODIES(w)[i];
            body->asleep = true;
            body->linear_velocity = ZERO_VECTOR_3D;
            body->angular_velocity = ZERO_VECTOR_3D;
        }
    }
}
