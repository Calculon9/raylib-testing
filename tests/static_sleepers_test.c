// Pure tests for static sleepers + event waking in the 2D solver.
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_static_sleepers; see tools/run_tests.ps1).
// Uses the REAL contact_cache.h, contact_persist.h and sleep_wake.h, linked with world2d_contact_solver.c and
// world2d_sleep_wake.c. Only the entity host (a fake entity array with Newtonoid_Wake / Newtonoid_WakeQuiet semantics) is test code.
// The persistence table's probe-length metric (ContactPersist_MaxProbe) was removed from the engine, so MaxProbe
// below recomputes it from the table's public fields.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "world/contact_cache.h"
#include "world/contact_persist.h"
#include "world/sleep_wake.h"

// ---- allocator stand-ins (zero-filled; failure switch) ----
static int g_fail_all = 0, g_live = 0;
void *TryAllocateBytes(size_t bytes)
{
    if (g_fail_all) return NULL;
    g_live++;
    return calloc(1, bytes);
}
size_t Deallocate(void **p, size_t bytes) { free(*p); *p = NULL; g_live--; return bytes; }

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); g_fail++; } } while (0)
#define NEAR(a, b, tol) (fabs((double)(a) - (double)(b)) <= (tol))

static EntityId Id(int slot) { return EntityId_Create((uint32_t)slot, 1u); }
// Longest probe sequence needed to find any live record (hash quality; the engine no longer provides this).
static int MaxProbe(const ContactPersist *p)
{
    int worst = 0;
    if (!p->records)
        return 0;
    uint32_t mask = (uint32_t)p->capacity - 1u;
    for (int i = 0; i < p->capacity; i++)
    {
        const PersistRecord *r = &p->records[i];
        if (!(r->flags & PERSIST_FLAG_USED))
            continue;
        uint32_t h = ContactPersist_Hash(r->id_a, r->id_b, p->log2_capacity);
        int probes = 1;
        while ((int)h != i)
        {
            h = (h + 1u) & mask;
            probes++;
        }
        if (probes > worst)
            worst = probes;
    }
    return worst;
}

// ---- fake world ----
#define MAXE 800
#define MAXL 700
typedef struct { EntityId id; bool alive, asleep, woken_flag, last_wake_loud, pinned; float inv_mass, inv_inertia, vx, vy, sleep_timer; int wake_count; } Ent;
typedef struct { int a, b; float nx, ny, depth, gap; bool emit, mask_ok; } Link; // A = entity a, normal A->B; gap = SAT distance
typedef struct
{
    Ent e[MAXE]; int ne;
    Link l[MAXL]; int nl;
    ContactCache c; ContactPersist p; SleepWakeScratch s;
    float dt; int frame;
    int last_woken; int new_flags; int last_contacts;
    bool use_hold, use_adj; // R2 (i) hold / R2 (ii) adjacency callbacks; off = behaviour before the fix
} Scene;

static int FindEnt(Scene *sc, EntityId id) { for (int i = 0; i < sc->ne; i++) if (sc->e[i].id == id) return i; return -1; }
static int HostKind(void *u, EntityId id)
{
    Scene *sc = u; int i = FindEnt(sc, id);
    if (i < 0 || !sc->e[i].alive || !sc->e[i].asleep) return SLEEPER_NONE;
    if (sc->e[i].inv_mass == 0.0f) return sc->e[i].inv_inertia == 0.0f ? SLEEPER_LOCKED : SLEEPER_ROTOR;
    return SLEEPER_DYNAMIC;
}
static bool HostWake(void *u, EntityId id, bool loud)
{
    Scene *sc = u; int i = FindEnt(sc, id);
    if (i < 0 || !sc->e[i].alive || !sc->e[i].asleep) return false;
    sc->e[i].asleep = false; sc->e[i].last_wake_loud = loud; sc->e[i].wake_count++;
    sc->e[i].sleep_timer = 0.0f; // both wakes reset the sleep timer
    if (loud) sc->e[i].woken_flag = true; // Newtonoid_Wake sets WOKEN, Newtonoid_WakeQuiet does not
    return true;
}
#define TEST_TIME_TO_SLEEP 0.3f // equals TIME_TO_SLEEP in newtonoid.c
// Mirrors Newtonoid_HoldSleep: keep the accrued time but stop the next step from sleeping.
static void HostHold(void *u, EntityId id)
{
    Scene *sc = u; int i = FindEnt(sc, id);
    if (i < 0 || !sc->e[i].alive || sc->e[i].asleep) return;
    float limit = TEST_TIME_TO_SLEEP - 1.5f * sc->dt;
    if (sc->e[i].sleep_timer > limit) sc->e[i].sleep_timer = limit;
}
// Stand-in for World2d_CheckAdjacencySat: the link's gap against the margin (sleep_inhibit_depth), dead bodies never adjacent.
static bool HostAdjacent(void *u, EntityId a, EntityId b)
{
    Scene *sc = u; int ia = FindEnt(sc, a), ib = FindEnt(sc, b);
    if (ia < 0 || ib < 0 || !sc->e[ia].alive || !sc->e[ib].alive) return false;
    for (int i = 0; i < sc->nl; i++)
        if ((sc->l[i].a == ia && sc->l[i].b == ib) || (sc->l[i].a == ib && sc->l[i].b == ia))
            return sc->l[i].gap <= sc->c.config.sleep_inhibit_depth;
    return false;
}

static void SceneInit(Scene *sc, float dt)
{
    memset(sc, 0, sizeof *sc);
    sc->dt = dt;
    sc->c.config = ContactSolverConfig_Default();
    ContactCache_Reserve(&sc->c, 256, MAXE + 1, MAXE);
    sc->p.grace = sc->c.config.persist_grace;
}
static void SceneFree(Scene *sc) { ContactCache_Free(&sc->c); ContactPersist_Free(&sc->p); SleepWake_Free(&sc->s); }
static int AddEnt(Scene *sc, int slot, bool asleep)
{
    Ent *e = &sc->e[sc->ne]; memset(e, 0, sizeof *e);
    e->id = Id(slot); e->alive = true; e->asleep = asleep; e->inv_mass = 1.0f; e->inv_inertia = 1.0f;
    return sc->ne++;
}
static void AddLink(Scene *sc, int a, int b, float nx, float ny, float depth)
{
    Link *l = &sc->l[sc->nl++]; l->a = a; l->b = b; l->nx = nx; l->ny = ny; l->depth = depth; l->emit = true; l->mask_ok = true;
}
static int Awake(Scene *sc) { int n = 0; for (int i = 0; i < sc->ne; i++) n += sc->e[i].alive && !sc->e[i].asleep; return n; }

static int SlotOf(Scene *sc, int ent)
{
    Ent *e = &sc->e[ent];
    int slot = ContactCache_AcquireBody(&sc->c, ent, e->vx, e->vy, 0.0f, e->inv_mass, e->inv_inertia);
    ContactCache_SetBodyId(&sc->c, slot, e->id);
    return slot;
}

// One engine-like frame: detection (emit / carry), then the wake pass. Optionally run the static pass + solve.
static void Frame(Scene *sc, bool solve)
{
    sc->frame++;
    ContactCache_BeginFrame(&sc->c, sc->ne, sc->dt, 10.0f);
    ContactPersist_BeginFrame(&sc->p, sc->dt);
    sc->new_flags = 0;
    for (int i = 0; i < sc->nl; i++)
    {
        Link *l = &sc->l[i]; Ent *a = &sc->e[l->a], *b = &sc->e[l->b];
        if (!a->alive || !b->alive) continue; // not enumerated by the broad phase
        if (a->asleep && b->asleep)
        {
            if (l->mask_ok) ContactPersist_Carry(&sc->p, a->id, b->id);
            continue;
        }
        if (!l->emit) continue; // SAT reports no overlap this frame
        bool existed = ContactPersist_Touch(&sc->p, a->id, b->id, l->nx, l->ny);
        ContactInput in = {0};
        in.id_a = a->id; in.id_b = b->id; in.body_a = SlotOf(sc, l->a); in.body_b = SlotOf(sc, l->b);
        in.kind = CONTACT_KIND_PAIR; in.nx = l->nx; in.ny = l->ny; in.depth = l->depth; in.py = (float)i;
        in.restitution = 0.5f; in.friction = 0.5f;
        in.flags = (a->asleep ? CONTACT_FLAG_A_SLEEPING : 0u) | (b->asleep ? CONTACT_FLAG_B_SLEEPING : 0u) |
                   (existed ? 0u : CONTACT_FLAG_NEW);
        if (!existed) sc->new_flags++;
        ContactCache_Add(&sc->c, &in);
    }
    SleepWake_BeginFrame(&sc->s);
    for (int i = 0; i < sc->ne; i++)
        if (sc->e[i].woken_flag) { sc->e[i].woken_flag = false; SleepWake_AddPrevWoken(&sc->s, sc->e[i].id); }
    int gone_n = 0;
    const GonePair *gone = ContactPersist_Sweep(&sc->p, &gone_n);
    SleepWakeHost host = {sc, HostKind, HostWake, sc->use_hold ? HostHold : NULL, sc->use_adj ? HostAdjacent : NULL};
    sc->last_woken = SleepWake_Resolve(&sc->c, &sc->p, gone, gone_n, &host, &sc->s);
    SleepWake_HoldAgeing(&sc->c, &sc->p, &host);
    sc->last_contacts = sc->c.count;
    if (!solve) return;
    SleepWake_ClearWarmOfWoken(&sc->c, &sc->s);
    for (int slot = 1; slot < sc->c.body_count; slot++)
        if (sc->e[sc->c.bodies[slot].object_index].asleep) sc->c.body_stats[slot].flags |= BODY_STAT_STATIC;
    ContactCache_MakeSleepersStatic(&sc->c);
    ContactCache_RefreshEffectiveMass(&sc->c);
    ContactCache_Sort(&sc->c, -100.0f, 100.0f);
    ContactSolver_WarmStart(&sc->c);
    ContactSolver_VelocityIterations(&sc->c);
    ContactSolver_PositionIterations(&sc->c);
    ContactSolver_AccumulateBodyStats(&sc->c);
    ContactCache_StoreWarm(&sc->c);
}

// A column of n bodies (entity 0 lowest). Link i joins upper (A = i+1) to lower (B = i), normal down (+y).
// Every body starts awake for 3 frames so the records exist, then all fall asleep.
static void MakeColumn(Scene *sc, int n, float dt)
{
    SceneInit(sc, dt);
    for (int i = 0; i < n; i++) AddEnt(sc, i + 1, false);
    for (int i = 0; i + 1 < n; i++) AddLink(sc, i + 1, i, 0.0f, 1.0f, 0.005f);
    for (int f = 0; f < 3; f++) Frame(sc, false);
    for (int i = 0; i < n; i++) sc->e[i].asleep = true;
}

// Engine frame order for the sleep model: Newtonoid_Integrate decides sleep first (every awake, non-pinned body is
// quiet: its timer grows by dt and it sleeps at TIME_TO_SLEEP), then detection and the wake pass (Frame).
static void Step(Scene *sc)
{
    for (int i = 0; i < sc->ne; i++)
    {
        Ent *e = &sc->e[i];
        if (!e->alive || e->asleep || e->pinned) continue;
        e->sleep_timer += sc->dt;
        if (e->sleep_timer >= TEST_TIME_TO_SLEEP) { e->asleep = true; e->sleep_timer = TEST_TIME_TO_SLEEP; }
    }
    Frame(sc, false);
}
// The persistence record of a pair (NULL if none).
static const PersistRecord *RecordOf(Scene *sc, int a, int b)
{
    EntityId x = sc->e[a].id, y = sc->e[b].id;
    if ((uint32_t)x > (uint32_t)y) { EntityId t = x; x = y; y = t; }
    int idx = ContactPersist_Find(&sc->p, x, y);
    return idx < 0 ? NULL : &sc->p.records[idx];
}

static uint32_t g_lcg = 12345u;
static float Lcg(void) { g_lcg = g_lcg * 1664525u + 1013904223u; return (float)((g_lcg >> 8) & 0xFFFF) / 65535.0f; }

int main(void)
{
    const float dt60 = 1.0f / 60.0f;

    // ---- T1: awake body resting on a sleeper for 600 frames never wakes it; sleeper never moves ----
    {
        Scene sc; SceneInit(&sc, dt60);
        int s = AddEnt(&sc, 1, true), a = AddEnt(&sc, 2, false);
        AddLink(&sc, a, s, 0.0f, 1.0f, 0.005f);
        sc.p.stamp = 0;
        // Establish the record while both are awake, then sleep the lower body.
        sc.e[s].asleep = false; Frame(&sc, false); sc.e[s].asleep = true;
        int wakes = 0; bool moved = false;
        for (int f = 0; f < 600; f++)
        {
            sc.e[a].vy = 10.0f * dt60 + (Lcg() - 0.5f) * 0.6f; // gravity step + up to +/-0.3 u/s jitter
            Frame(&sc, true);
            wakes += sc.last_woken;
            int slot = ContactCache_AcquireBody(&sc.c, s, 0, 0, 0, 1, 0); // existing slot
            if (sc.c.bodies[slot].vx != 0 || sc.c.bodies[slot].vy != 0 || sc.c.bodies[slot].w != 0 ||
                sc.c.bodies[slot].dpx != 0 || sc.c.bodies[slot].dpy != 0) moved = true;
        }
        CHECK(wakes == 0 && sc.e[s].asleep);
        CHECK(!moved);
        int sl = ContactCache_AcquireBody(&sc.c, a, 0, 0, 0, 1, 0);
        CHECK(NEAR(sc.c.bodies[sl].vy, 0.0, 1e-3)); // held like on a floor
        SceneFree(&sc);
    }

    // ---- T2 / T3: impact threshold ----
    for (int variant = 0; variant < 2; variant++)
    {
        Scene sc; SceneInit(&sc, dt60);
        int s = AddEnt(&sc, 1, false), a = AddEnt(&sc, 2, false);
        AddLink(&sc, a, s, 0.0f, 1.0f, 0.005f);
        Frame(&sc, false); sc.e[s].asleep = true;
        sc.e[a].vy = variant == 0 ? 0.9f : 1.5f;
        Frame(&sc, true);
        if (variant == 0) CHECK(sc.e[s].asleep && sc.last_woken == 0);
        else CHECK(!sc.e[s].asleep && sc.e[s].last_wake_loud && sc.e[s].woken_flag);
        SceneFree(&sc);
    }

    // ---- T4: NEW contact wakes quietly; NEW is set exactly once ----
    {
        Scene sc; SceneInit(&sc, dt60);
        int s = AddEnt(&sc, 1, true), a = AddEnt(&sc, 2, false);
        AddLink(&sc, a, s, 0.0f, 1.0f, 0.005f);
        sc.e[a].vy = 0.3f;
        Frame(&sc, true);
        CHECK(sc.new_flags == 1);
        CHECK(!sc.e[s].asleep && !sc.e[s].last_wake_loud && !sc.e[s].woken_flag);
        Frame(&sc, true);
        CHECK(sc.new_flags == 0);
        SceneFree(&sc);
    }

    // ---- T5: contact absent for 3 frames then present: not gone, not new, no wake ----
    {
        Scene sc; SceneInit(&sc, dt60);
        int s = AddEnt(&sc, 1, false), a = AddEnt(&sc, 2, false);
        AddLink(&sc, a, s, 0.0f, 1.0f, 0.005f);
        Frame(&sc, false); sc.e[s].asleep = true;
        sc.l[0].emit = false;
        for (int f = 0; f < 3; f++) { Frame(&sc, true); CHECK(sc.e[s].asleep); }
        sc.l[0].emit = true;
        Frame(&sc, true);
        CHECK(sc.e[s].asleep && sc.new_flags == 0 && sc.p.count == 1);
        SceneFree(&sc);
    }

    // ---- T6: support removed: grace path wakes at frame 4 (60 Hz), NoteGone wakes at once; above stays asleep ----
    for (int variant = 0; variant < 2; variant++)
    {
        Scene sc; MakeColumn(&sc, 3, dt60); // 0 support, 1 sleeper on it, 2 above that
        if (variant == 1) ContactPersist_NoteGone(&sc.p, sc.e[0].id);
        sc.e[0].alive = false; // support removed
        int wake_frame = 0;
        for (int f = 1; f <= 8 && !wake_frame; f++) { Frame(&sc, false); if (!sc.e[1].asleep) wake_frame = f; }
        CHECK(wake_frame == (variant == 0 ? 4 : 1));
        CHECK(sc.e[2].asleep); // the body above it does not wake in the same frame
        SceneFree(&sc);
    }

    // ---- T7: 5-high column hit: one layer per frame, at 30 / 60 / 144 Hz, with and without fresh SAT contacts ----
    for (int pass = 0; pass < 2; pass++)
        for (int r = 0; r < 3; r++)
        {
            float dts[3] = {1.0f / 30.0f, 1.0f / 60.0f, 1.0f / 144.0f};
            Scene sc; MakeColumn(&sc, 5, dts[r]);
            int imp = AddEnt(&sc, 20, false); // lateral impactor on the lowest body (normal along x, not a support)
            AddLink(&sc, imp, 0, 1.0f, 0.0f, 0.005f);
            sc.e[imp].vx = 2.0f; // closes on body 0 at 2 u/s (> wake_v_thr)
            // Give the impactor a record so it is not "new" noise (quiet wakes would not matter here anyway).
            int awake_at[5] = {-1, -1, -1, -1, -1};
            for (int f = 0; f < 8; f++)
            {
                if (pass == 1) // A1 variant: once a body is awake its pairs are ABSENT from the emitted contacts
                    for (int i = 0; i + 1 < 5; i++) sc.l[i].emit = sc.e[i].asleep && sc.e[i + 1].asleep;
                Frame(&sc, false);
                for (int k = 0; k < 5; k++) if (awake_at[k] < 0 && !sc.e[k].asleep) awake_at[k] = f;
                sc.e[imp].vx = 0.0f; // single hit
            }
            for (int k = 0; k < 5; k++) CHECK(awake_at[k] == k); // layer k awake at frame k, none earlier, one per frame
            SceneFree(&sc);
        }

    // ---- T7b: a QUIET wake in the middle of the column does not advance the wave ----
    {
        Scene sc; MakeColumn(&sc, 5, dt60);
        int nb = AddEnt(&sc, 30, false); // brand-new neighbour touching body 2 at low speed -> rule B (quiet)
        AddLink(&sc, nb, 2, 1.0f, 0.0f, 0.005f);
        sc.e[nb].vx = 0.3f;
        for (int f = 0; f < 6; f++) Frame(&sc, false);
        CHECK(!sc.e[2].asleep && !sc.e[2].last_wake_loud);
        CHECK(sc.e[0].asleep && sc.e[1].asleep && sc.e[3].asleep && sc.e[4].asleep);
        SceneFree(&sc);
    }

    // ---- T8: support removed under a column: S2 at frame 0, S3 at 1, ... one per frame ----
    {
        Scene sc; MakeColumn(&sc, 5, dt60);
        ContactPersist_NoteGone(&sc.p, sc.e[0].id);
        sc.e[0].alive = false;
        int awake_at[5] = {-1, -1, -1, -1, -1};
        for (int f = 0; f < 8; f++)
        {
            for (int i = 0; i + 1 < 5; i++) sc.l[i].emit = sc.e[i].asleep && sc.e[i + 1].asleep; // pairs absent once awake (A1)
            Frame(&sc, false);
            for (int k = 1; k < 5; k++) if (awake_at[k] < 0 && !sc.e[k].asleep) awake_at[k] = f;
        }
        for (int k = 1; k < 5; k++) CHECK(awake_at[k] == k - 1);
        SceneFree(&sc);
    }

    // ---- T9: hit on the TOP body: only it wakes; nothing below propagates ----
    {
        Scene sc; MakeColumn(&sc, 5, dt60);
        int imp = AddEnt(&sc, 20, false);
        AddLink(&sc, imp, 4, 0.0f, 1.0f, 0.005f); // lands on the top from above, closing 3 u/s
        sc.e[imp].vy = 3.0f;
        for (int f = 0; f < 8; f++) { Frame(&sc, false); sc.e[imp].vy = 0.0f; }
        CHECK(!sc.e[4].asleep);
        for (int k = 0; k < 4; k++) CHECK(sc.e[k].asleep);
        SceneFree(&sc);
    }

    // ---- T10: sleeper-sleeper persistence by carry; expiry after the grace when the carry stops ----
    {
        Scene sc; MakeColumn(&sc, 2, dt60);
        for (int f = 0; f < 50; f++) { Frame(&sc, false); CHECK(sc.e[0].asleep && sc.e[1].asleep); }
        CHECK(sc.p.count == 1 && sc.p.pending == 0);
        sc.l[0].mask_ok = false; // carry stops
        Frame(&sc, false); CHECK(sc.e[1].asleep); // one missed frame: no wake
        int wake_frame = 0;
        for (int f = 2; f <= 8 && !wake_frame; f++) { Frame(&sc, false); if (!sc.e[1].asleep) wake_frame = f; }
        CHECK(wake_frame == 4); // 4 frames at 60 Hz = 0.0667 s >= 0.06 s grace
        CHECK(sc.e[0].asleep); // the lower body is not on the support side of the upper one
        SceneFree(&sc);
    }

    // ---- T11: a dragged body (mask NONE) is not carried: its record expires and the sleeper above falls ----
    {
        Scene sc; MakeColumn(&sc, 2, dt60);
        sc.l[0].mask_ok = false;
        int wake_frame = 0;
        for (int f = 1; f <= 8 && !wake_frame; f++) { Frame(&sc, false); if (!sc.e[1].asleep) wake_frame = f; }
        CHECK(wake_frame > 0);
        SceneFree(&sc);
    }

    // ---- T12: kinematic touch (E) and embedded (F) ----
    {
        for (int variant = 0; variant < 3; variant++)
        {
            Scene sc; SceneInit(&sc, dt60);
            int s = AddEnt(&sc, 1, false), k = AddEnt(&sc, 2, false);
            sc.e[k].inv_mass = 0.0f; sc.e[k].inv_inertia = 0.0f; // position-locked awake body
            AddLink(&sc, k, s, 1.0f, 0.0f, variant == 2 ? 0.11f : 0.005f);
            Frame(&sc, false); sc.e[s].asleep = true;
            sc.e[k].vx = variant == 0 ? 0.05f : (variant == 1 ? 0.5f : 0.0f);
            Frame(&sc, false);
            if (variant == 0) CHECK(sc.e[s].asleep);                 // stationary: never wakes it
            if (variant == 1) CHECK(!sc.e[s].asleep && !sc.e[s].last_wake_loud); // moving past: quiet wake
            if (variant == 2) CHECK(!sc.e[s].asleep && !sc.e[s].last_wake_loud); // embedded 0.11 > 0.1
            SceneFree(&sc);
        }
        Scene sc; SceneInit(&sc, dt60);
        int s = AddEnt(&sc, 1, false), a = AddEnt(&sc, 2, false);
        AddLink(&sc, a, s, 1.0f, 0.0f, 0.09f);
        Frame(&sc, false); sc.e[s].asleep = true; Frame(&sc, false);
        CHECK(sc.e[s].asleep); // depth 0.09 does not fire F
        SceneFree(&sc);
    }

    // ---- T13: awake body on a static sleeper behaves exactly like on slot 0 (the floor) ----
    {
        double vy_s = 0, dp_s = 0, ln_s = 0, vy_f = 0, dp_f = 0, ln_f = 0;
        for (int variant = 0; variant < 2; variant++)
        {
            ContactCache c = {0}; c.config = ContactSolverConfig_Default();
            ContactCache_Reserve(&c, 64, 8, 8);
            for (int f = 0; f < 30; f++)
            {
                ContactCache_BeginFrame(&c, 4, dt60, 10.0f);
                int up = ContactCache_AcquireBody(&c, 1, 0.1f, 10.0f * dt60, 0, 1, 1);
                int low = variant == 0 ? ContactCache_AcquireBody(&c, 0, 0, 0, 0, 1, 1) : CONTACT_BODY_STATIC;
                ContactInput in = {0};
                in.id_a = Id(2); in.id_b = Id(1); in.body_a = up; in.body_b = low; in.ny = 1; in.depth = 0.03f;
                in.friction = 0.5f; in.kind = CONTACT_KIND_PAIR; in.restitution = 0.0f;
                ContactCache_Add(&c, &in);
                if (variant == 0)
                {
                    c.body_stats[low].flags |= BODY_STAT_STATIC;
                    ContactCache_MakeSleepersStatic(&c);
                    ContactCache_RefreshEffectiveMass(&c);
                }
                ContactCache_Sort(&c, -10, 10);
                ContactSolver_WarmStart(&c);
                ContactSolver_VelocityIterations(&c);
                ContactSolver_PositionIterations(&c);
                ContactSolver_AccumulateBodyStats(&c);
                if (f == 29)
                {
                    double *vy = variant == 0 ? &vy_s : &vy_f, *dp = variant == 0 ? &dp_s : &dp_f, *ln = variant == 0 ? &ln_s : &ln_f;
                    *vy = c.bodies[up].vy; *dp = c.bodies[up].dpy; *ln = c.contacts[0].lambda_n;
                    if (variant == 0) CHECK(c.bodies[low].dpy == 0 && c.bodies[low].vy == 0);
                }
                ContactCache_StoreWarm(&c);
            }
            ContactCache_Free(&c);
        }
        CHECK(NEAR(vy_s, vy_f, 1e-6) && NEAR(dp_s, dp_f, 1e-6) && NEAR(ln_s, ln_f, 1e-6));
    }

    // ---- T13b: sleeper vs the container (both immovable) gets inv_k = 0 ----
    {
        ContactCache c = {0}; c.config = ContactSolverConfig_Default();
        ContactCache_Reserve(&c, 64, 8, 8);
        ContactCache_BeginFrame(&c, 4, dt60, 10.0f);
        int b = ContactCache_AcquireBody(&c, 0, 0, 0, 0, 1, 1);
        ContactInput in = {0};
        in.id_a = Id(1); in.id_b = INVALID_ENTITY_ID; in.body_a = b; in.body_b = 0; in.ny = 1; in.depth = 0.02f;
        in.kind = CONTACT_KIND_CONTAINER; in.aux = 3; in.friction = 0.5f;
        ContactCache_Add(&c, &in);
        CHECK(c.contacts[0].inv_k_n > 0.0f);
        c.body_stats[b].flags |= BODY_STAT_STATIC;
        ContactCache_MakeSleepersStatic(&c);
        ContactCache_RefreshEffectiveMass(&c);
        CHECK(c.contacts[0].inv_k_n == 0.0f && c.contacts[0].inv_k_t == 0.0f);
        ContactCache_Free(&c);
    }

    // ---- T14: determinism: shuffled emission order gives the same wake set and positions ----
    {
        enum { N = 50 };
        float speed[N]; for (int i = 0; i < N; i++) speed[i] = Lcg() * 2.0f; // closing speed on sleeper i
        unsigned reference = 0; double ref_dp[N];
        for (int round = 0; round < 21; round++)
        {
            int order[N]; for (int i = 0; i < N; i++) order[i] = i;
            if (round > 0) for (int i = N - 1; i > 0; i--) { int j = (int)(Lcg() * (float)(i + 1)); if (j > i) j = i; int t = order[i]; order[i] = order[j]; order[j] = t; }
            Scene *sc = calloc(1, sizeof *sc); SceneInit(sc, dt60);
            for (int i = 0; i < N; i++) { AddEnt(sc, 2 * i + 1, false); AddEnt(sc, 2 * i + 2, false); }
            for (int k = 0; k < N; k++) { int i = order[k]; AddLink(sc, 2 * i + 1, 2 * i, 0.0f, 1.0f, 0.005f); sc->l[sc->nl - 1].depth = 0.005f + 0.0001f * (float)i; }
            Frame(sc, false);
            for (int i = 0; i < N; i++) sc->e[2 * i].asleep = true;
            for (int i = 0; i < N; i++) sc->e[2 * i + 1].vy = speed[i];
            Frame(sc, true);
            unsigned woken_mask = 0; double dp[N];
            for (int i = 0; i < N; i++)
            {
                if (!sc->e[2 * i].asleep) woken_mask ^= (1u << (i % 31)) * (unsigned)(i + 1);
                int slot = ContactCache_AcquireBody(&sc->c, 2 * i + 1, 0, 0, 0, 1, 1);
                dp[i] = sc->c.bodies[slot].dpy;
            }
            if (round == 0) { reference = woken_mask; memcpy(ref_dp, dp, sizeof dp); }
            else
            {
                CHECK(woken_mask == reference);
                for (int i = 0; i < N; i++) CHECK(NEAR(dp[i], ref_dp[i], 1e-5));
            }
            int expected = 0; for (int i = 0; i < N; i++) expected += speed[i] > 1.0f;
            int woke = 0; for (int i = 0; i < N; i++) woke += !sc->e[2 * i].asleep;
            CHECK(woke == expected);
            SceneFree(sc); free(sc);
        }
    }

    // ---- T15: grace expiry is in physics time: 0.06 s +/- 1 step at 30 / 60 / 144 Hz ----
    {
        float dts[3] = {1.0f / 30.0f, 1.0f / 60.0f, 1.0f / 144.0f};
        for (int r = 0; r < 3; r++)
        {
            Scene sc; MakeColumn(&sc, 2, dts[r]);
            sc.l[0].mask_ok = false;
            int wake_frame = 0;
            for (int f = 1; f <= 40 && !wake_frame; f++) { Frame(&sc, false); if (!sc.e[1].asleep) wake_frame = f; }
            float t = (float)wake_frame * dts[r];
            CHECK(t >= 0.06f - 1e-4f && t < 0.06f + dts[r] + 1e-4f);
            SceneFree(&sc);
        }
    }

    // ---- T16: WOKEN lifecycle: loud sets it, quiet does not, the snapshot consumes it once ----
    {
        Scene sc; SceneInit(&sc, dt60);
        int a = AddEnt(&sc, 1, true), b = AddEnt(&sc, 2, true);
        SleepWakeHost host = {&sc, HostKind, HostWake, NULL, NULL};
        host.wake(&sc, sc.e[a].id, true); host.wake(&sc, sc.e[b].id, false);
        CHECK(sc.e[a].woken_flag && !sc.e[b].woken_flag);
        SceneFree(&sc);
    }

    // ---- T17: persistence table: ids, tombstones, compaction, generations, failure, by-value copy, hash quality ----
    {
        ContactPersist p = {0}; p.grace = 0.06f;
        ContactPersist_BeginFrame(&p, dt60);
        CHECK(!ContactPersist_Touch(&p, Id(1), Id(2), 0, 1));  // new
        CHECK(ContactPersist_Touch(&p, Id(2), Id(1), 0, -1));  // either order -> same record
        CHECK(p.count == 1);
        EntityId reused = EntityId_Create(1u, 2u);              // same slot, other generation = another pair
        CHECK(!ContactPersist_Touch(&p, reused, Id(2), 0, 1));
        CHECK(p.count == 2);
        // Many insert / expire cycles: tombstones are reclaimed, nothing leaks.
        for (int round = 0; round < 40; round++)
        {
            ContactPersist_BeginFrame(&p, 0.1f); // each frame exceeds the grace
            int n = 0; ContactPersist_Sweep(&p, &n);
            for (int i = 0; i < 300; i++) ContactPersist_Touch(&p, Id(100 + i), Id(500 + (i * 7 + round) % 300), 0, 1);
        }
        CHECK(p.count > 0 && p.tombstones <= p.capacity / 8 + 300);
        int found = 0; for (int i = 0; i < p.capacity; i++) found += (p.records[i].flags & PERSIST_FLAG_USED) != 0;
        CHECK(found == p.count);
        ContactPersist_Free(&p);
        CHECK(g_live == 0);

        // Allocation failure: Touch reports "existed" (never NEW), nothing is inserted, no crash.
        ContactPersist q = {0}; q.grace = 0.06f;
        g_fail_all = 1;
        ContactPersist_BeginFrame(&q, dt60);
        CHECK(ContactPersist_Touch(&q, Id(1), Id(2), 0, 1) && q.count == 0 && q.disabled_this_frame);
        CHECK(!ContactPersist_Carry(&q, Id(1), Id(2)));
        g_fail_all = 0;
        CHECK(ContactPersist_TakeAllocFailureReport(&q));
        ContactPersist_BeginFrame(&q, dt60);
        CHECK(!ContactPersist_Touch(&q, Id(1), Id(2), 0, 1)); // recovers next frame
        ContactPersist_Free(&q);

        // By-value copy (Universe moves worlds by value): inline path (5 ids) and heap path (100 ids).
        for (int ids = 5; ids <= 100; ids += 95)
        {
            ContactPersist a = {0}; a.grace = 0.06f;
            ContactPersist_BeginFrame(&a, dt60);
            for (int i = 0; i < ids; i++) ContactPersist_Touch(&a, Id(1000 + i), Id(2000 + i), 0, 1);
            ContactPersist_BeginFrame(&a, dt60);
            for (int i = 0; i < ids / 2; i++) ContactPersist_NoteGone(&a, Id(1000 + i));
            ContactPersist b = a; memset(&a, 0, sizeof a);
            for (int i = ids / 2; i < ids; i++) ContactPersist_NoteGone(&b, Id(1000 + i));
            CHECK(b.gone_count == ids);
            if (ids <= CONTACT_PERSIST_GONE_INLINE) CHECK(b.gone_heap == NULL && ContactPersist_GoneList(&b) == b.gone_inline);
            else CHECK(b.gone_heap != NULL);
            int n = 0; ContactPersist_Sweep(&b, &n);
            CHECK(n == ids && b.count == 0 && b.gone_count == 0); // no entry lost in either path
            ContactPersist_Free(&b);
        }
        CHECK(g_live == 0);

        // A2: hash quality. About 5,000 realistic pair keys, slot indices 1..2,048 with many shared low values.
        ContactPersist h = {0}; h.grace = 0.06f;
        ContactPersist_BeginFrame(&h, dt60);
        int inserted = 0;
        for (int i = 1; i <= 2048 && inserted < 5000; i++)
            for (int j = 1; j <= 3 && inserted < 5000; j++)
            {
                int other = i + j * 7; if (other > 2048) other -= 2048;
                if (other == i) continue;
                if (!ContactPersist_Touch(&h, Id(i), Id(other), 0, 1)) inserted++;
            }
        int maxp = MaxProbe(&h);
        printf("hash: %d records, capacity %d, max probe %d\n", h.count, h.capacity, maxp);
        CHECK(h.count > 4000 && maxp <= 24); // stated bound: at most 24 probes at load <= 0.5
        ContactPersist_Free(&h);
    }

    // ---- T18: quiet-woken body is in the woken list although its WOKEN flag stays clear ----
    {
        Scene sc; SceneInit(&sc, dt60);
        int s = AddEnt(&sc, 1, true), a = AddEnt(&sc, 2, false);
        AddLink(&sc, a, s, 0.0f, 1.0f, 0.005f);
        sc.e[a].vy = 0.3f;
        Frame(&sc, false);
        CHECK(!sc.e[s].asleep && !sc.e[s].woken_flag && SleepWake_WasWoken(&sc.s, sc.e[s].id));
        CHECK(!SleepWake_WasWoken(&sc.s, sc.e[a].id));
        SceneFree(&sc);
    }

    // ---- T19: mass removal: 600 gone records, 86 noted ids; then forced output-buffer failure drains over frames ----
    for (int variant = 0; variant < 2; variant++)
    {
        Scene *sc = calloc(1, sizeof *sc); SceneInit(sc, dt60);
        ContactCache_Reserve(&sc->c, 2048, MAXE + 1, MAXE);
        int supports = 86;
        for (int i = 0; i < supports; i++) AddEnt(sc, 1 + i, false);
        for (int i = 0; i < 600; i++) { int e = AddEnt(sc, 200 + i, false); AddLink(sc, e, i % supports, 0.0f, 1.0f, 0.005f); }
        for (int f = 0; f < 3; f++) Frame(sc, false);
        for (int i = 0; i < sc->ne; i++) sc->e[i].asleep = true;
        CHECK(sc->p.count == 600);
        for (int i = 0; i < supports; i++) { ContactPersist_NoteGone(&sc->p, sc->e[i].id); sc->e[i].alive = false; }
        if (variant == 1)
        {
            // Output buffer and woken list are already sized small / large, then every allocation fails.
            sc->p.out = (GonePair *)TryAllocateBytes(64 * sizeof(GonePair)); sc->p.out_capacity = 64;
            sc->s.woken = (EntityId *)TryAllocateBytes(1024 * sizeof(EntityId)); sc->s.woken_capacity = 1024;
            sc->s.prev = (EntityId *)TryAllocateBytes(64 * sizeof(EntityId)); sc->s.prev_capacity = 64;
            g_fail_all = 1;
        }
        int frames = 0, total_woken = 0;
        for (int f = 0; f < 40 && (Awake(sc) < 600 || sc->p.pending > 0); f++) { Frame(sc, false); total_woken += sc->last_woken; frames++; }
        g_fail_all = 0;
        if (variant == 0) CHECK(frames == 1);
        else CHECK(frames == 10); // ceil(600 / 64)
        CHECK(Awake(sc) == 600 && total_woken == 600 && sc->p.pending == 0 && sc->p.count == 0);
        SceneFree(sc); free(sc);
    }
    // ---- T20: locked sleeper never wakes; rotor wakes quietly and releases nothing ----
    {
        for (int variant = 0; variant < 2; variant++)
        {
            Scene sc; SceneInit(&sc, dt60);
            int plat = AddEnt(&sc, 1, false), above = AddEnt(&sc, 2, false), imp = AddEnt(&sc, 3, false);
            sc.e[plat].inv_mass = 0.0f; sc.e[plat].inv_inertia = variant == 0 ? 0.0f : 1.0f;
            AddLink(&sc, above, plat, 0.0f, 1.0f, 0.005f);
            AddLink(&sc, imp, plat, 0.0f, 1.0f, 0.005f);
            Frame(&sc, false);
            sc.e[plat].asleep = true; sc.e[above].asleep = true;
            sc.l[0].mask_ok = true;
            sc.e[imp].vy = 3.0f; // lands at 3 u/s
            for (int f = 0; f < 6; f++) { Frame(&sc, false); sc.e[imp].vy = 0.0f; }
            if (variant == 0) CHECK(sc.e[plat].asleep && !sc.e[plat].woken_flag && sc.e[above].asleep);
            else CHECK(!sc.e[plat].asleep && !sc.e[plat].last_wake_loud && sc.e[above].asleep);
            SceneFree(&sc);
        }
    }

    // ---- T21: NoteGone before BeginFrame is honoured this frame; after Sweep it is delivered next frame ----
    {
        ContactPersist p = {0}; p.grace = 0.06f;
        ContactPersist_BeginFrame(&p, dt60);
        ContactPersist_Touch(&p, Id(1), Id(2), 0, 1);
        ContactPersist_NoteGone(&p, Id(1));          // before this frame's BeginFrame
        ContactPersist_BeginFrame(&p, dt60);
        int n = 0; const GonePair *g = ContactPersist_Sweep(&p, &n);
        CHECK(n == 1 && g[0].flags & GONE_NOTED);
        ContactPersist_Touch(&p, Id(3), Id(4), 0, 1);
        ContactPersist_BeginFrame(&p, dt60);
        ContactPersist_Touch(&p, Id(3), Id(4), 0, 1); // touched this frame: protected from this note
        ContactPersist_Sweep(&p, &n);
        ContactPersist_NoteGone(&p, Id(3));          // after the sweep
        ContactPersist_BeginFrame(&p, dt60);
        g = ContactPersist_Sweep(&p, &n);
        CHECK(n == 1);
        ContactPersist_Free(&p);
    }

    // ---- T22: id canonicalisation ----
    {
        ContactPersist p = {0}; p.grace = 0.06f;
        ContactPersist_BeginFrame(&p, dt60);
        ContactPersist_Touch(&p, Id(5), Id(9), 0, 1);
        ContactPersist_BeginFrame(&p, dt60);
        CHECK(ContactPersist_Carry(&p, Id(9), Id(5)));
        CHECK(p.count == 1);
        const PersistRecord *r = NULL; for (int i = 0; i < p.capacity; i++) if (p.records[i].flags & PERSIST_FLAG_USED) r = &p.records[i];
        CHECK(r && (r->flags & PERSIST_FLAG_LAST_CARRIED) && ContactPersist_IsCarriedThisFrame(&p, r));
        ContactPersist_NoteGone(&p, Id(9));
        int n = 0; ContactPersist_Sweep(&p, &n);
        CHECK(n == 0); // carried this frame: not forced gone
        ContactPersist_Free(&p);
    }

    // ---- T23: wake threshold wiring is independent of the bounce threshold ----
    {
        for (int variant = 0; variant < 2; variant++)
        {
            Scene sc; SceneInit(&sc, dt60);
            sc.c.config.wake_impact_speed_min = variant == 0 ? 0.7f : 1.0f;
            int s = AddEnt(&sc, 1, false), a = AddEnt(&sc, 2, false);
            AddLink(&sc, a, s, 0.0f, 1.0f, 0.005f);
            Frame(&sc, false); sc.e[s].asleep = true;
            sc.e[a].vy = 0.8f;
            Frame(&sc, false);
            if (variant == 0) CHECK(!sc.e[s].asleep); else CHECK(sc.e[s].asleep);
            CHECK(sc.c.contacts[0].bias == 0.0f && sc.c.config.restitution_threshold == 1.0f);
            SceneFree(&sc);
        }
    }

    // ---- T25: direction contract for both id orders ----
    {
        // Sleeper is the lower id (A end), rests on top of a body below it (+y in the engine).
        for (int sleeper_is_a = 0; sleeper_is_a < 2; sleeper_is_a++)
        {
            Scene sc; SceneInit(&sc, dt60);
            int lo_id = sleeper_is_a ? 1 : 3;
            int sl = AddEnt(&sc, lo_id, false), below = AddEnt(&sc, 2, false), lateral = AddEnt(&sc, 5, false);
            AddLink(&sc, sl, below, 0.0f, 1.0f, 0.005f);      // normal sleeper -> below = down
            AddLink(&sc, sl, lateral, 1.0f, 0.0f, 0.005f);    // sleeper -> lateral = sideways
            Frame(&sc, false);
            sc.e[sl].asleep = true; sc.e[lateral].asleep = true;
            sc.e[below].woken_flag = true;                    // the body below was loudly woken last frame
            Frame(&sc, false);
            CHECK(!sc.e[sl].asleep);                          // sleeper on top of the woken body: released
            sc.e[sl].asleep = true; sc.e[sl].woken_flag = false;
            sc.e[lateral].woken_flag = true;                  // a lateral neighbour woke: must NOT release the sleeper
            Frame(&sc, false);
            CHECK(sc.e[sl].asleep);
            SceneFree(&sc);
        }
        CHECK(SleepWake_IsSupportSide(1.0f, 10.0f, 0.3f) && !SleepWake_IsSupportSide(0.2f, 10.0f, 0.3f) &&
              !SleepWake_IsSupportSide(-1.0f, 10.0f, 0.3f) && SleepWake_IsSupportSide(0.0f, 0.0f, 0.3f));
    }

    // ================= Cycling fixes (cycling-findings.md section 8.1) =================

    // ---- U1: seed + wave. A column of 10 sleepers sits on an awake pinned P through one support link that
    // is missing for the last 3 frames before the lowest body S would sleep, and is absent while S sleeps.
    // Before the fix S is woken by rule C every ~20 frames and rule D unzips the column; after it nothing wakes.
    for (int fixed = 0; fixed < 2; fixed++)
    {
        Scene *sc = calloc(1, sizeof *sc); SceneInit(sc, dt60);
        sc->use_hold = fixed; sc->use_adj = fixed;
        const int n = 10;
        for (int i = 0; i < n; i++) AddEnt(sc, 1 + i, false);
        int p_ent = AddEnt(sc, 100, false); sc->e[p_ent].pinned = true; // P: awake for ever, never quiet
        for (int i = 0; i + 1 < n; i++) AddLink(sc, i + 1, i, 0.0f, 1.0f, 0.005f);
        int plink = sc->nl; AddLink(sc, 0, p_ent, 0.0f, 1.0f, 0.005f);   // S (entity 0) rests on P
        sc->l[plink].gap = 0.01f;                                         // micro-gap: still adjacent
        int base[MAXE] = {0}; bool baselined = false;
        for (int f = 0; f < 260; f++)
        {
            Ent *s = &sc->e[0];
            // P's link overlaps while S is awake, except in the 3 frames before S would sleep; none while S sleeps.
            sc->l[plink].emit = !s->asleep && !(s->sleep_timer > TEST_TIME_TO_SLEEP - 3.0f * dt60 - 1e-4f);
            // State seen by the sleep decision at the start of the step: the P record's ageing from the last Sweep.
            const PersistRecord *rec = RecordOf(sc, 0, p_ent);
            bool was_asleep = s->asleep, record_ageing = rec && rec->unseen_time > 0.0f;
            Step(sc);
            if (fixed && !was_asleep && s->asleep) CHECK(!record_ageing); // never falls asleep over an ageing support record
            if (f == 59) { for (int i = 0; i < n; i++) base[i] = sc->e[i].wake_count; baselined = true; }
        }
        CHECK(baselined);
        int s_wakes = sc->e[0].wake_count - base[0], top_wakes = sc->e[n - 1].wake_count - base[n - 1];
        printf("U1 %s: S wakes %d, top wakes %d over 200 frames\n", fixed ? "fixed " : "before", s_wakes, top_wakes);
        if (!fixed) CHECK(s_wakes >= 8 && top_wakes >= 8); // ~3 wakes/s over 3.3 s, the wave reaches the top
        else CHECK(s_wakes == 0 && top_wakes == 0);
        SceneFree(sc); free(sc);
    }

    // ---- U2: a record that expires during a short sleep ----
    {
        // (a) Before the fix: S falls asleep with its support record already ageing; C wakes it at the 4th
        // untouched frame at 60 Hz and the 2nd at 30 Hz.
        float dts[2] = {1.0f / 60.0f, 1.0f / 30.0f};
        for (int r = 0; r < 2; r++)
        {
            Scene sc; SceneInit(&sc, dts[r]);
            int s = AddEnt(&sc, 1, false), p = AddEnt(&sc, 2, false);
            AddLink(&sc, s, p, 0.0f, 1.0f, 0.005f);
            for (int f = 0; f < 3; f++) Frame(&sc, false);
            sc.e[s].asleep = true; sc.l[0].emit = false;
            int wake_frame = 0;
            for (int f = 1; f <= 10 && !wake_frame; f++) { Frame(&sc, false); if (!sc.e[s].asleep) wake_frame = f; }
            CHECK(wake_frame == (r == 0 ? 4 : 2));
            SceneFree(&sc);
        }

        // (b) R2 (i): S holds 0.01 s of quiet time short of sleeping while the record ages, then sleeps
        // once the record is touched again; it never sleeps while unseen_time > 0.
        for (int r = 0; r < 2; r++)
        {
            Scene sc; SceneInit(&sc, dts[r]); sc.use_hold = true;
            int s = AddEnt(&sc, 1, false), p = AddEnt(&sc, 2, false); sc.e[p].pinned = true;
            AddLink(&sc, s, p, 0.0f, 1.0f, 0.005f);
            Step(&sc); // record created while S is quiet
            sc.e[s].sleep_timer = TEST_TIME_TO_SLEEP - 3.0f * dts[r]; // three steps from sleeping
            sc.l[0].emit = false;
            int held_steps = r == 0 ? 3 : 1; // untouched steps that stay inside the 0.06 s grace
            for (int f = 0; f < held_steps; f++)
            {
                Step(&sc);
                const PersistRecord *rec = RecordOf(&sc, s, p);
                CHECK(rec && rec->unseen_time > 0.0f && !sc.e[s].asleep);
                CHECK(sc.e[s].sleep_timer <= TEST_TIME_TO_SLEEP - 1.5f * dts[r] + 1e-6f);
                CHECK(sc.e[s].sleep_timer > TEST_TIME_TO_SLEEP - 3.0f * dts[r]); // quiet time kept, not reset
            }
            sc.l[0].emit = true;
            Step(&sc); // touched again: nothing left to hold
            CHECK(!sc.e[s].asleep);
            Step(&sc); // the next Newtonoid_Integrate crosses the threshold
            CHECK(sc.e[s].asleep);
            SceneFree(&sc);
        }

        // (c) R2 (ii): the record expires while S sleeps. Still adjacent -> S stays asleep for 60 frames;
        // the partner then slides away 0.1 -> S wakes within grace + one step.
        {
            Scene sc; SceneInit(&sc, dt60); sc.use_adj = true;
            int s = AddEnt(&sc, 1, false), p = AddEnt(&sc, 2, false); sc.e[p].pinned = true;
            AddLink(&sc, s, p, 0.0f, 1.0f, 0.005f);
            for (int f = 0; f < 3; f++) Frame(&sc, false);
            sc.e[s].asleep = true; sc.l[0].emit = false; sc.l[0].gap = 0.01f;
            for (int f = 0; f < 60; f++) { Frame(&sc, false); CHECK(sc.e[s].asleep); }
            CHECK(sc.e[s].wake_count == 0 && sc.p.count == 1); // the record was re-armed, not lost
            sc.l[0].gap = 0.1f;
            int latency = 0;
            for (int f = 1; f <= 10 && !latency; f++) { Frame(&sc, false); if (!sc.e[s].asleep) latency = f; }
            CHECK(latency >= 1 && latency <= 4); // bounded: one grace period (4 frames at 60 Hz)
            SceneFree(&sc);
        }

        // (d) Deliberate loss still wakes at once / at expiry even when the bodies are adjacent.
        {
            Scene sc; SceneInit(&sc, dt60); sc.use_adj = true;
            int s = AddEnt(&sc, 1, false), p = AddEnt(&sc, 2, false);
            AddLink(&sc, s, p, 0.0f, 1.0f, 0.005f);
            for (int f = 0; f < 3; f++) Frame(&sc, false);
            sc.e[s].asleep = true;
            ContactPersist_NoteGone(&sc.p, sc.e[p].id); // removal / teleport
            sc.l[0].emit = false;
            Frame(&sc, false);
            CHECK(!sc.e[s].asleep); // GONE_NOTED: woken in the first frame
            SceneFree(&sc);

            // A carried record that stops being carried (GONE_LAST_CARRIED) wakes too, even while adjacent.
            Scene sd; SceneInit(&sd, dt60); sd.use_adj = true;
            int s2 = AddEnt(&sd, 1, false), p2 = AddEnt(&sd, 2, false);
            AddLink(&sd, s2, p2, 0.0f, 1.0f, 0.005f);
            for (int f = 0; f < 3; f++) Frame(&sd, false);
            sd.e[s2].asleep = true; sd.e[p2].asleep = true;
            for (int f = 0; f < 5; f++) Frame(&sd, false);         // carried
            sd.l[0].mask_ok = false;                                // no longer carried, bodies stay adjacent (gap 0)
            int wake_frame = 0;
            for (int f = 1; f <= 8 && !wake_frame; f++) { Frame(&sd, false); if (!sd.e[s2].asleep) wake_frame = f; }
            CHECK(wake_frame == 4);
            SceneFree(&sd);
        }

        // (e) An allocation failure while re-arming falls back to waking (behaves as before).
        {
            Scene sc; SceneInit(&sc, dt60); sc.use_adj = true;
            int s = AddEnt(&sc, 1, false), p = AddEnt(&sc, 2, false); sc.e[p].pinned = true;
            AddLink(&sc, s, p, 0.0f, 1.0f, 0.005f);
            for (int f = 0; f < 3; f++) Frame(&sc, false);
            sc.e[s].asleep = true; sc.l[0].emit = false; sc.l[0].gap = 0.0f;
            // Buffers sized up front so only the re-arm insert can fail (the table looks over-full and cannot grow).
            sc.p.out = (GonePair *)TryAllocateBytes(64 * sizeof(GonePair)); sc.p.out_capacity = 64;
            sc.s.woken = (EntityId *)TryAllocateBytes(64 * sizeof(EntityId)); sc.s.woken_capacity = 64;
            sc.s.prev = (EntityId *)TryAllocateBytes(64 * sizeof(EntityId)); sc.s.prev_capacity = 64;
            int wake_frame = 0;
            for (int f = 1; f <= 8 && !wake_frame; f++)
            {
                bool expiry_frame = f == 4;
                if (expiry_frame) { sc.p.count += 600; g_fail_all = 1; }
                Frame(&sc, false);
                if (expiry_frame) { sc.p.count -= 600; g_fail_all = 0; }
                if (!sc.e[s].asleep) wake_frame = f;
            }
            CHECK(wake_frame == 4); // the record could not be re-armed, so the sleeper is woken as before
            SceneFree(&sc);
        }

        // (f) The ageing list is emptied (hold skipped) when it cannot grow; a later frame recovers.
        {
            Scene sc; SceneInit(&sc, dt60); sc.use_hold = true;
            int s = AddEnt(&sc, 1, false), p = AddEnt(&sc, 2, false); sc.e[p].pinned = true;
            AddLink(&sc, s, p, 0.0f, 1.0f, 0.005f);
            Step(&sc);
            sc.l[0].emit = false;
            g_fail_all = 1; Step(&sc); g_fail_all = 0;
            CHECK(sc.p.ageing_count == 0);
            CHECK(ContactPersist_TakeAllocFailureReport(&sc.p));
            Step(&sc);
            CHECK(sc.p.ageing_count == 1);
            SceneFree(&sc);
            CHECK(g_live == 0);
        }
    }

    // ---- U5: depth guard. Contacts against sleepers do not count; awake bodies, container and solid cells do ----
    {
        Scene sc; SceneInit(&sc, dt60);
        int x = AddEnt(&sc, 1, false), sleeper = AddEnt(&sc, 2, true);          // x vs a sleeper
        int y = AddEnt(&sc, 3, false), awake = AddEnt(&sc, 4, false);           // y vs an awake body
        int z = AddEnt(&sc, 5, false);                                          // z vs the container wall
        int w = AddEnt(&sc, 6, false), sleeper2 = AddEnt(&sc, 7, true);         // w: sleeper (B side) plus a wall
        AddLink(&sc, x, sleeper, 0.0f, 1.0f, 0.07f);                            // sleeper is the B end
        AddLink(&sc, sleeper2, y, 0.0f, 1.0f, 0.001f);                          // y: shallow contact, sleeper is the A end
        AddLink(&sc, y, awake, 0.0f, 1.0f, 0.07f);
        AddLink(&sc, sleeper2, w, 0.0f, -1.0f, 0.08f);                          // sleeper is the A end, w is the B end
        ContactCache_BeginFrame(&sc.c, sc.ne, sc.dt, 10.0f);
        ContactPersist_BeginFrame(&sc.p, sc.dt);
        for (int i = 0; i < sc.nl; i++)
        {
            Link *l = &sc.l[i]; Ent *a = &sc.e[l->a], *b = &sc.e[l->b];
            ContactInput in = {0};
            in.id_a = a->id; in.id_b = b->id; in.body_a = SlotOf(&sc, l->a); in.body_b = SlotOf(&sc, l->b);
            in.kind = CONTACT_KIND_PAIR; in.nx = l->nx; in.ny = l->ny; in.depth = l->depth; in.py = (float)i;
            in.restitution = 0.5f; in.friction = 0.5f;
            in.flags = (a->asleep ? CONTACT_FLAG_A_SLEEPING : 0u) | (b->asleep ? CONTACT_FLAG_B_SLEEPING : 0u);
            ContactCache_Add(&sc.c, &in);
        }
        ContactInput wall = {0};                                                // z and w against the container
        wall.id_a = sc.e[z].id; wall.id_b = INVALID_ENTITY_ID; wall.body_a = SlotOf(&sc, z); wall.body_b = CONTACT_BODY_STATIC;
        wall.kind = CONTACT_KIND_CONTAINER; wall.ny = 1.0f; wall.depth = 0.07f; wall.restitution = 0.5f; wall.friction = 0.5f;
        ContactCache_Add(&sc.c, &wall);
        wall.id_a = sc.e[w].id; wall.body_a = SlotOf(&sc, w); wall.aux = 1u; wall.depth = 0.02f;
        ContactCache_Add(&sc.c, &wall);
        ContactSolver_AccumulateBodyStats(&sc.c);
        float inhibit = sc.c.config.sleep_inhibit_depth;
        CHECK(sc.c.body_stats[SlotOf(&sc, x)].max_depth0 <= inhibit);           // only a deep contact against a sleeper: may sleep
        CHECK(sc.c.body_stats[SlotOf(&sc, x)].max_depth0 == 0.0f);
        CHECK(sc.c.body_stats[SlotOf(&sc, y)].max_depth0 > inhibit);            // deep contact against an awake body: inhibits
        CHECK(sc.c.body_stats[SlotOf(&sc, awake)].max_depth0 > inhibit);
        CHECK(sc.c.body_stats[SlotOf(&sc, z)].max_depth0 > inhibit);            // deep container contact: inhibits
        CHECK(NEAR(sc.c.body_stats[SlotOf(&sc, w)].max_depth0, 0.02, 1e-6));    // the sleeper's 0.08 is ignored, the wall's counts
        SceneFree(&sc);
    }

    printf(g_fail ? "STATIC SLEEPERS TEST FAILED (%d)\n" : "STATIC SLEEPERS TEST PASSED\n", g_fail);
    CHECK(g_live == 0);
    return g_fail ? 1 : 0;
}
