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
#include "system/frame_profiler.h" // PROFILE_COUNT_ADD (contact solves; the tests link a no-op stub)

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

//----------------------------------------------------------------------------------
// Renumbering after a removal
//----------------------------------------------------------------------------------
// A body's index after the swap-pop that removed body `removed` and moved body `moved_from` into its slot (-1 when the
// removed body was the last, so nothing moved): -1 for the removed body itself, `removed` for the moved one, else as it was.
static int RenumberedIndex(int index, int removed, int moved_from)
{
    if (index == removed)
    {
        return -1;
    }
    return (index == moved_from) ? removed : index;
}

// Renumber one key (a contact's or a touch's) for the removal: false when it names the removed body. Only a body pair's
// `other` field is a body index (a floor, wall or block key's is not). A pair key keeps its lower index in the body A
// field; *out_flipped reports a pair whose two indices changed order (its fields are swapped to keep that rule).
static bool RenumberKey(uint64_t key, int removed, int moved_from, uint64_t *out_key, bool *out_flipped)
{
    const int kind = (int)(key >> 60);
    int body = RenumberedIndex((int)((key >> 48) & 0xFFF), removed, moved_from);
    int other = (int)((key >> 30) & 0x3FFFF);
    if (kind == KEY_KIND_PAIR)
    {
        other = RenumberedIndex(other, removed, moved_from);
    }
    if (body < 0 || other < 0)
    {
        return false;
    }
    *out_flipped = (kind == KEY_KIND_PAIR && body > other);
    if (*out_flipped)
    {
        const int swap = body;
        body = other;
        other = swap;
    }
    *out_key = ContactKey3d(kind, body, other, (int)(key & FEATURE_MASK));
    return true;
}

// See world3d_internal.h. Last step's contacts, warm impulses and touches are kept and renumbered instead of being
// dropped: dropping the touches made every touch left in the world report a begin on the next step, and a cold start
// with every body woken jolted resting piles. Only the bodies that touched the removed one are woken (the wake rules
// carry it on through a pile from there).
void RenumberAfterRemoval(World3d *w, int removed, int moved_from)
{
    // Contacts: wake what touched the removed body, renumber the rest in place (order kept, so the solved ones stay
    // first). A pair whose indices changed order is dropped rather than turned round: its feature bits and impulses
    // are relative to which body is A, so it simply starts cold.
    int kept = 0;
    int kept_active = 0;
    for (int i = 0; i < w->contacts.count; i++)
    {
        Contact3d contact = CONTACTS(w)[i];
        const int a = RenumberedIndex(contact.body_a, removed, moved_from);
        const int b = (contact.body_b < 0) ? contact.body_b : RenumberedIndex(contact.body_b, removed, moved_from);
        if (a < 0 || (contact.body_b >= 0 && b < 0))
        {
            const int survivor = (a < 0) ? b : a; // The other side of a contact with the removed body
            if (survivor >= 0 && survivor < w->bodies.count)
            {
                Body3d_Wake(&BODIES(w)[survivor]); // It may have rested on the removed body
            }
            continue;
        }
        uint64_t key = 0;
        bool flipped = false;
        if (!RenumberKey(contact.key, removed, moved_from, &key, &flipped) || flipped)
        {
            continue;
        }
        contact.body_a = a;
        contact.body_b = b;
        contact.key = key;
        CONTACTS(w)[kept++] = contact;
        kept_active += (i < w->active_count) ? 1 : 0;
    }
    w->contacts.count = kept;
    w->active_count = kept_active;
    StoreWarm(w); // The warm table is keyed by contact key: rebuilt from the renumbered contacts with their impulses

    // Touches: renumbered (a flipped pair turned round, which a touch key allows: it has no feature), then sorted again.
    uint64_t *touches = TOUCHES(w->touches_previous);
    int touch_count = 0;
    for (int i = 0; i < w->touches_previous.count; i++)
    {
        uint64_t key = 0;
        bool flipped = false;
        if (RenumberKey(touches[i], removed, moved_from, &key, &flipped))
        {
            touches[touch_count++] = key;
        }
    }
    SortKeys(touches, touch_count);
    w->touches_previous.count = touch_count;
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

// Copy into World3d.solver_bodies what the velocity passes read and write (SOLVER BODIES AND ROWS, world3d.h): every
// body's velocities, and the inverse mass and inertia of those solved this step (zero for the rest, so their velocity is
// read but never changed); the static world, after the bodies, is still and immovable.
static void PackSolverBodies(World3d *w)
{
    const int count = w->bodies.count;
    for (int i = 0; i < count; i++)
    {
        const Body3d *body = &BODIES(w)[i];
        const bool solved = IsAwakeDynamic(w, i);
        w->solver_bodies[i] = (World3dSolverBody){.linear_velocity = body->linear_velocity,
                                                  .angular_velocity = body->angular_velocity,
                                                  .inv_mass = solved ? body->inv_mass : 0.0f,
                                                  .inv_inertia = solved ? w->inv_inertia[i] : (Basis3d){0}};
    }
    w->solver_bodies[count] = (World3dSolverBody){0};
}

// Give the solved bodies their velocities from the solver bodies, once the velocity passes are done.
static void UnpackSolverBodies(World3d *w)
{
    for (int i = 0; i < w->bodies.count; i++)
    {
        if (IsAwakeDynamic(w, i))
        {
            BODIES(w)[i].linear_velocity = w->solver_bodies[i].linear_velocity;
            BODIES(w)[i].angular_velocity = w->solver_bodies[i].angular_velocity;
        }
    }
}

// Row `r`'s direction of contact `k`: 0 the normal, 1 and 2 the tangents.
static Vector3d RowDirection(const Contact3d *k, int r)
{
    return (r == 0) ? k->normal : (r == 1 ? k->tangent1 : k->tangent2);
}

// The velocity of A against B along row `r` of contact `k` (its rows `rows`), from the solver bodies.
static float RowSpeed(const World3d *w, const Contact3d *k, const World3dContactRows *rows, int r)
{
    const World3dSolverBody *a = &w->solver_bodies[rows->body_a];
    const World3dSolverBody *b = &w->solver_bodies[rows->body_b];
    return VectorDot_3d(RowDirection(k, r), VectorDiff_3d(a->linear_velocity, b->linear_velocity)) +
           VectorDot_3d(rows->ang_a[r], a->angular_velocity) - VectorDot_3d(rows->ang_b[r], b->angular_velocity);
}

// Apply impulse `j` along row `r` of contact `k`: + to A, - to B. A body that is not solved has no inverse mass or
// inertia in its solver body, so it is left as it is.
static void ApplyRowImpulse(World3d *w, const Contact3d *k, const World3dContactRows *rows, int r, float j)
{
    const Vector3d d = RowDirection(k, r);
    World3dSolverBody *a = &w->solver_bodies[rows->body_a];
    World3dSolverBody *b = &w->solver_bodies[rows->body_b];
    a->linear_velocity = VectorSum_3d(a->linear_velocity, VectorScale_3d(d, a->inv_mass * j));
    a->angular_velocity = VectorSum_3d(a->angular_velocity, VectorScale_3d(rows->turn_a[r], j));
    b->linear_velocity = VectorDiff_3d(b->linear_velocity, VectorScale_3d(d, b->inv_mass * j));
    b->angular_velocity = VectorDiff_3d(b->angular_velocity, VectorScale_3d(rows->turn_b[r], j));
}

// Work out contact `k`'s rows (its arms and tangents are set): for the normal and each tangent, r x d and the inverse
// inertia times it for both bodies, and each row's effective mass (1 / how much the relative speed along it changes per
// unit impulse; 0 when nothing can move) into `out_mass`.
static void MakeRows(const World3d *w, const Contact3d *k, World3dContactRows *rows, float out_mass[3])
{
    rows->body_a = k->body_a;
    rows->body_b = (k->body_b >= 0) ? k->body_b : w->bodies.count; // The static world's solver body
    const World3dSolverBody *a = &w->solver_bodies[rows->body_a];
    const World3dSolverBody *b = &w->solver_bodies[rows->body_b];
    for (int r = 0; r < 3; r++)
    {
        const Vector3d d = RowDirection(k, r);
        rows->ang_a[r] = VectorCross_3d(k->arm_a, d);
        rows->ang_b[r] = VectorCross_3d(k->arm_b, d);
        rows->turn_a[r] = Basis3d_MultiplyVector(a->inv_inertia, rows->ang_a[r]);
        rows->turn_b[r] = Basis3d_MultiplyVector(b->inv_inertia, rows->ang_b[r]);
        const float sum = a->inv_mass + b->inv_mass + VectorDot_3d(rows->ang_a[r], rows->turn_a[r]) +
                          VectorDot_3d(rows->ang_b[r], rows->turn_b[r]);
        out_mass[r] = (sum > 1e-9f) ? 1.0f / sum : 0.0f;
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

// Work out each solved contact's arms, tangents, rows (World3dContactRows), effective masses, material and bounce target,
// then warm start them; the contacts that are not solved only pick up their stored impulses (kept for when they are
// solved again). The velocities are packed into the solver bodies first, where the warm start and the velocity passes
// work (VelocityIterations gives them back). Should memory for the rows run out, the contacts past the last row are not
// solved this step.
void PrepareContacts(World3d *w, const StaticWorld *world)
{
    const ContactSolverConfig *config = &w->config;
    PackSolverBodies(w);
    w->contact_rows.count = 0;
    for (int i = 0; i < w->active_count; i++)
    {
        Contact3d *k = &CONTACTS(w)[i];
        const Body3d *a = &BODIES(w)[k->body_a];
        const Body3d *b = (k->body_b >= 0) ? &BODIES(w)[k->body_b] : NULL;
        k->arm_a = VectorDiff_3d(k->point, a->position);
        k->arm_b = b ? VectorDiff_3d(k->point, b->position) : ZERO_VECTOR_3D;
        TangentsOf(k->normal, &k->tangent1, &k->tangent2);
        World3dContactRows rows;
        float mass[3];
        MakeRows(w, k, &rows, mass);
        if (!LArray_Push(&w->contact_rows, &rows))
        {
            w->active_count = i;
            break;
        }
        k->mass_n = mass[0];
        k->mass_t1 = mass[1];
        k->mass_t2 = mass[2];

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
        float closing = RowSpeed(w, k, &rows, 0);
        k->bias = (closing < -config->restitution_threshold) ? -restitution * closing : 0.0f;
    }

    // Warm start: last step's impulses for each contact, applied now (solved ones only); the iterations only correct
    // the change.
    const World3dContactRows *rows = (const World3dContactRows *)w->contact_rows.items;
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
            ApplyRowImpulse(w, k, &rows[i], 0, k->lambda_n);
            ApplyRowImpulse(w, k, &rows[i], 1, k->lambda_t1);
            ApplyRowImpulse(w, k, &rows[i], 2, k->lambda_t2);
        }
    }
}

// One contact's friction along tangent row `r` (1 or 2): the impulse that stops sliding along it, the accumulated total
// clamped to the Coulomb limit (friction x the normal impulse). Returns the impulse applied.
static float SolveFriction(World3d *w, Contact3d *k, const World3dContactRows *rows, int r, float mass, float *lambda)
{
    float speed = RowSpeed(w, k, rows, r);
    float limit = k->friction * k->lambda_n;
    float total = ClampFloat(*lambda - (speed * mass), -limit, limit);
    float delta = total - *lambda;
    *lambda = total;
    ApplyRowImpulse(w, k, rows, r, delta);
    return delta;
}

static int IslandRoot(int *parent, int i); // The union-find root (with the sleeping, below)

// How much impulse `delta` along a row of effective mass `mass` changed the relative speed along it (0 when nothing can
// move).
static float SpeedChange(float delta, float mass)
{
    return (mass > 0.0f) ? fabsf(delta) / mass : 0.0f;
}

// Put each solved contact in its island for this step (SETTLED ISLANDS, world3d.h): the solved bodies joined by solved
// contacts (union-find in World3d.island, which the sleeping reuses afterwards: SleepIslands), each contact under the
// root of its solved body. Every island starts unsettled.
static void GroupSolverIslands(World3d *w, World3dContactRows *rows)
{
    for (int i = 0; i < w->bodies.count; i++)
    {
        w->island[i] = i;
        w->island_change[i] = 0.0f;
    }
    for (int i = 0; i < w->active_count; i++)
    {
        const Contact3d *k = &CONTACTS(w)[i];
        if (IsAwakeDynamic(w, k->body_a) && IsAwakeDynamic(w, k->body_b))
        {
            const int ra = IslandRoot(w->island, k->body_a);
            const int rb = IslandRoot(w->island, k->body_b);
            if (ra != rb)
            {
                w->island[ra] = rb;
            }
        }
    }
    for (int i = 0; i < w->active_count; i++)
    {
        const Contact3d *k = &CONTACTS(w)[i];
        rows[i].island = IslandRoot(w->island, IsAwakeDynamic(w, k->body_a) ? k->body_a : k->body_b);
    }
}

// After a pass: every island whose largest change stayed below WORLD3D_SOLVER_SETTLE_SPEED has settled (marked below 0);
// the others start the next pass from 0. False when no island is left to solve.
static bool SettleIslands(World3d *w)
{
    bool unsettled = false;
    for (int i = 0; i < w->bodies.count; i++)
    {
        if (w->island_change[i] < 0.0f)
        {
            continue;
        }
        if (w->island_change[i] < WORLD3D_SOLVER_SETTLE_SPEED)
        {
            w->island_change[i] = -1.0f;
            continue;
        }
        w->island_change[i] = 0.0f;
        unsettled = true;
    }
    return unsettled;
}

// The velocity iterations: friction, then the normal impulse that removes the closing speed (or reaches the bounce
// target), its accumulated total kept >= 0 (a contact pushes, never pulls). They work on the solver bodies and the rows
// PrepareContacts made, and give the solved bodies their velocities back at the end. An island stops early once a pass
// changes none of its contacts by more than the settle speed (SETTLED ISLANDS), after the least number of passes.
void VelocityIterations(World3d *w)
{
    World3dContactRows *rows = (World3dContactRows *)w->contact_rows.items;
    GroupSolverIslands(w, rows);
    long solves = 0;
    for (int iteration = 0; iteration < w->config.velocity_iterations; iteration++)
    {
        for (int i = 0; i < w->active_count; i++)
        {
            float *change = &w->island_change[rows[i].island];
            if (*change < 0.0f)
            {
                continue; // Its island has settled
            }
            Contact3d *k = &CONTACTS(w)[i];
            const float t1 = SolveFriction(w, k, &rows[i], 1, k->mass_t1, &k->lambda_t1);
            const float t2 = SolveFriction(w, k, &rows[i], 2, k->mass_t2, &k->lambda_t2);
            float speed = RowSpeed(w, k, &rows[i], 0);
            float total = fmaxf(k->lambda_n - ((speed - k->bias) * k->mass_n), 0.0f);
            float delta = total - k->lambda_n;
            k->lambda_n = total;
            ApplyRowImpulse(w, k, &rows[i], 0, delta);
            const float moved = SpeedChange(delta, k->mass_n) + SpeedChange(t1, k->mass_t1) + SpeedChange(t2, k->mass_t2);
            *change = fmaxf(*change, moved);
            solves++;
        }
        if (iteration + 1 >= WORLD3D_SOLVER_MIN_PASSES && !SettleIslands(w))
        {
            break;
        }
        if (iteration + 1 < WORLD3D_SOLVER_MIN_PASSES)
        {
            for (int b = 0; b < w->bodies.count; b++)
            {
                w->island_change[b] = 0.0f; // Too early to settle: start the next pass afresh
            }
        }
    }
    PROFILE_COUNT_ADD(PROFC_CONTACT_SOLVES_3D, solves);
    UnpackSolverBodies(w);
}

// The position iterations (NGS, as in the 2D solver): each contact's remaining overlap is tracked by projection
// (depth now = depth at detection - n . (dp_a - dp_b)), and a fraction of what is above the slop is removed by moving
// the bodies apart in proportion to their inverse masses (no speed is added, so no energy is injected). The inverse masses
// are the solver bodies' (PackSolverBodies), read through each contact's rows.
void PositionIterations(World3d *w)
{
    const World3dContactRows *rows = (const World3dContactRows *)w->contact_rows.items;
    const ContactSolverConfig *config = &w->config;
    for (int iteration = 0; iteration < config->position_iterations; iteration++)
    {
        for (int i = 0; i < w->active_count; i++)
        {
            const Contact3d *k = &CONTACTS(w)[i];
            // The inverse masses the velocity passes used (0 for a body that is not solved, and for the static world).
            const World3dContactRows *row = &rows[i];
            const float inv_a = w->solver_bodies[row->body_a].inv_mass;
            const float inv_b = w->solver_bodies[row->body_b].inv_mass;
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
// bodies joined by solved contacts form islands (World3d.island, grouped by the velocity passes this step: call after
// VelocityIterations), and an island whose every body has been slow for the time to sleep
// falls asleep together (velocities zeroed), so nothing sleeps while something it rests on or holds up still moves.
void SleepIslands(World3d *w, float dt)
{
    const int count = w->bodies.count;
    for (int i = 0; i < count; i++)
    {
        Body3d *body = &BODIES(w)[i];
        if (!IsAwakeDynamic(w, i))
        {
            continue;
        }
        const float surface_speed = VectorMagnitude_3d(body->linear_velocity) +
                                    (VectorMagnitude_3d(body->angular_velocity) * BodyReach(body));
        bool slow = surface_speed < WORLD3D_SLEEP_SPEED;
        body->sleep_timer = slow ? body->sleep_timer + dt : 0.0f;
    }
    // The islands are those the velocity passes grouped this step (GroupSolverIslands): the same solved bodies joined by
    // the same solved contacts, so they are not built again.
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
