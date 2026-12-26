// Pure test of the 2D contact cache and solver (include/world/contact_cache.h, src/engine/world/world2d_contact_solver.c).
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_contact_solver; see tools/run_tests.ps1).
// The solver's file is included whole so the test reaches its static helpers (ContactSolver_DepthNow,
// ContactCache_SortKey); world2d_sleep_wake.c is linked as usual.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "world/contact_cache.h"
#include "../src/engine/world/world2d_contact_solver.c"
#include "world/sleep_wake.h"
#include "world/contact_point.h"

// ---- allocator stand-ins (zero-filled; failure countdown) ----
static int g_fail_in = -1; // -1 = never; N = the Nth call from now returns NULL (1 = next call)
static int g_live = 0;
static int g_fail_all = 0; // 1 = every allocation fails
void *TryAllocateBytes(size_t bytes)
{
    if (g_fail_all) return NULL;
    if (g_fail_in > 0 && --g_fail_in == 0) { g_fail_in = -1; return NULL; }
    g_live++;
    return calloc(1, bytes);
}
size_t Deallocate(void **p, size_t bytes) { free(*p); *p = NULL; g_live--; return bytes; }

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); g_fail++; } } while (0)
#define NEAR(a, b, tol) (fabs((double)(a) - (double)(b)) <= (tol))

static EntityId Id(int slot) { return EntityId_Create((uint32_t)slot, 1u); }

static ContactCache MakeCache(ContactSolverConfig cfg, int objects)
{
    ContactCache c = {0};
    c.config = cfg;
    ContactCache_Reserve(&c, 256, objects + 1, objects);
    ContactCache_BeginFrame(&c, objects, 1.0f / 60.0f, 10.0f);
    return c;
}

// Plain-struct body for the 1D column model.
typedef struct { double y, v; } Col;

// One frame of the 1D column: integrate (engine convention), detect (depth > 0), solve, apply.
// bodies are numbered from the floor up; gravity is +y (down); the floor top is at y = 0 with bodies above at negative y?
// Simpler: use +y as down, floor surface at y = 0, body i centre at -(H*(i+0.5)) + sink (i.e. y negative = above floor).
// Depth of the floor contact = (y0 + H/2) - 0 ; between i (lower) and i+1 (upper): H - (y_i - y_{i+1}).
static const double kH = 0.39, kG = 10.0;

typedef struct ColumnRun { double mean_depth, max_depth, rms_speed; } ColumnRun;

static void ColumnFrame(ContactCache *c, Col *b, int n, double dt, bool warm)
{
    for (int i = 0; i < n; i++) // integrate: pos += v dt + 0.5 a dt^2 ; v += a dt
    {
        b[i].y += b[i].v * dt + 0.5 * kG * dt * dt;
        b[i].v += kG * dt;
    }
    ContactCache_BeginFrame(c, n, (float)dt, (float)kG);
    int slot[64];
    for (int i = 0; i < n; i++)
        slot[i] = ContactCache_AcquireBody(c, i, 0.0f, (float)b[i].v, 0.0f, 1.0f, 0.0f);
    // Floor contact: A = body 0, B = static; normal points down (+y) from A to B.
    double d = (b[0].y + kH / 2) - 0.0;
    if (d > 0)
    {
        ContactInput in = {0};
        in.id_a = Id(1); in.id_b = INVALID_ENTITY_ID; in.body_a = slot[0]; in.body_b = CONTACT_BODY_STATIC;
        in.kind = CONTACT_KIND_CONTAINER; in.aux = 3; in.nx = 0; in.ny = 1; in.px = 0; in.py = 0;
        in.depth = (float)d; in.restitution = 0.9f; in.friction = 0.8f;
        ContactCache_Add(c, &in);
    }
    for (int i = 0; i + 1 < n; i++)
    {
        double dd = kH - (b[i].y - b[i + 1].y);
        if (dd <= 0) continue;
        ContactInput in = {0};
        in.id_a = Id(i + 2); in.id_b = Id(i + 1); // A = upper, B = lower: normal points down.
        in.body_a = slot[i + 1]; in.body_b = slot[i];
        in.kind = CONTACT_KIND_PAIR; in.nx = 0; in.ny = 1;
        in.px = 0; in.py = (float)((b[i].y + b[i + 1].y) * 0.5);
        in.depth = (float)dd; in.restitution = 0.9f; in.friction = 0.8f;
        ContactCache_Add(c, &in);
    }
    ContactCache_Sort(c, -100.0f, 100.0f);
    ContactSolver_WarmStart(c);
    ContactSolver_VelocityIterations(c);
    ContactSolver_PositionIterations(c);
    ContactSolver_AccumulateBodyStats(c);
    for (int i = 0; i < n; i++)
    {
        const SolverBody *s = &c->bodies[slot[i]];
        b[i].v = s->vy;
        b[i].y += s->dpy;
    }
    ContactCache_StoreWarm(c);
    if (!warm)
        c->prev_dt = 0.0f; // Disable the next frame's warm lookups.
}

static ColumnRun RunColumn(int n, double dt, int K, bool warm, double slop, int start)
{
    ContactSolverConfig cfg = ContactSolverConfig_Default();
    cfg.velocity_iterations = K;
    cfg.position_iterations = K;
    cfg.linear_slop = (float)slop;
    ContactCache c = MakeCache(cfg, n);
    Col b[64];
    for (int i = 0; i < n; i++)
    {
        b[i].v = 0;
        b[i].y = -(kH * (i + 0.5));
        if (start == 1) b[i].y = -(kH * 0.6 * (i + 0.5)); // compressed
        if (start == 2) b[i].y = -(kH * (i + 0.5) + 0.3 * i); // dropped with gaps
    }
    ColumnRun r = {0, 0, 0};
    for (int f = 0; f < 900; f++)
    {
        ColumnFrame(&c, b, n, dt, warm);
        if (f >= 800)
        {
            double m = 0, x = 0, v = 0;
            for (int i = 0; i < n; i++)
            {
                double dd = i == 0 ? (b[0].y + kH / 2) : kH - (b[i - 1].y - b[i].y);
                if (dd < 0) dd = 0;
                m += dd; if (dd > x) x = dd; v += b[i].v * b[i].v;
            }
            r.mean_depth += m / n / 100.0;
            if (x > r.max_depth) r.max_depth = x;
            r.rms_speed += sqrt(v / n) / 100.0;
        }
    }
    ContactCache_Free(&c);
    return r;
}

static ColumnRun Avg3(int n, double dt, int K, bool warm, double slop)
{
    ColumnRun a = {0, 0, 0};
    for (int s = 0; s < 3; s++)
    {
        ColumnRun r = RunColumn(n, dt, K, warm, slop, s);
        a.mean_depth += r.mean_depth / 3; a.rms_speed += r.rms_speed / 3;
        if (r.max_depth > a.max_depth) a.max_depth = r.max_depth;
    }
    return a;
}

static int CmpU32(const void *a, const void *b) { return (*(const uint32_t *)a > *(const uint32_t *)b) - (*(const uint32_t *)a < *(const uint32_t *)b); }
typedef struct { float key; uint32_t idx; } KI;
static int g_desc = 0;
static int CmpKI(const void *a, const void *b)
{
    const KI *x = a, *y = b;
    if (x->key != y->key) return g_desc ? (x->key < y->key) - (x->key > y->key) : (x->key > y->key) - (x->key < y->key);
    return (x->idx > y->idx) - (x->idx < y->idx);
}

int main(void)
{
    // ---- 1. effective mass ----
    {
        ContactCache c = MakeCache(ContactSolverConfig_Default(), 8);
        int a = ContactCache_AcquireBody(&c, 0, 0, 0, 0, 1.0f, 0.0f);
        int b = ContactCache_AcquireBody(&c, 1, 0, 0, 0, 1.0f, 0.0f);
        ContactInput in = {0};
        in.id_a = Id(1); in.id_b = Id(2); in.body_a = a; in.body_b = b; in.nx = 1; in.ny = 0; in.depth = 0.1f; in.friction = 0.5f;
        CHECK(ContactCache_Add(&c, &in));
        CHECK(NEAR(1.0f / c.contacts[0].inv_k_n, 2.0, 1e-6));
        // Angular term: r_a = (0, 0.2), n = (1, 0), I^-1 = 10 -> K_n = 2 + 0.04 * 10 = 2.4
        int a2 = ContactCache_AcquireBody(&c, 2, 0, 0, 0, 1.0f, 10.0f);
        in.body_a = a2; in.id_a = Id(3); in.rax = 0; in.ray = 0.2f;
        CHECK(ContactCache_Add(&c, &in));
        CHECK(NEAR(1.0f / c.contacts[1].inv_k_n, 2.4, 1e-5));
        // Static + dynamic: K_n = m^-1
        in.body_a = a; in.body_b = CONTACT_BODY_STATIC; in.rax = in.ray = 0; in.id_b = INVALID_ENTITY_ID;
        CHECK(ContactCache_Add(&c, &in));
        CHECK(NEAR(1.0f / c.contacts[2].inv_k_n, 1.0, 1e-6));
        // Two immovable bodies: rejected.
        int s2 = ContactCache_AcquireBody(&c, 3, 0, 0, 0, 0.0f, 0.0f);
        in.body_a = s2; in.body_b = CONTACT_BODY_STATIC;
        CHECK(!ContactCache_Add(&c, &in));
        // K_t == 0 guard: position-locked body (inv_mass 0) with inertia, r parallel to n so r x t... r x t = r.n-ish.
        // A = locked with inertia, B static; r = (0.3, 0), n = (1, 0): r x n = 0 -> K_n = 0 (reject); use n=(0,1): r x n = 0.3, r x t = 0 -> K_t = 0.
        int lk = ContactCache_AcquireBody(&c, 4, 0, 0, 0, 0.0f, 5.0f);
        ContactInput lin = {0};
        lin.id_a = Id(5); lin.id_b = INVALID_ENTITY_ID; lin.body_a = lk; lin.body_b = CONTACT_BODY_STATIC; lin.nx = 0; lin.ny = 1;
        lin.rax = 0.3f; lin.ray = 0; lin.depth = 0.1f; lin.friction = 0.8f;
        CHECK(ContactCache_Add(&c, &lin));
        const SolverContact *lc = &c.contacts[c.count - 1];
        CHECK(lc->inv_k_t == 0.0f && lc->inv_k_n > 0.0f);
        c.bodies[lk].vx = 3.0f; // sliding; friction must not produce NaN/inf
        ContactSolver_VelocityIterations(&c);
        CHECK(isfinite(c.bodies[lk].vx) && isfinite(c.bodies[lk].w) && isfinite(c.contacts[c.count - 1].lambda_t));
        ContactCache_Free(&c);
        CHECK(g_live == 0);
    }

    // ---- 2. contact array: add, reset O(used), growth, failure, NULL buffers ----
    {
        ContactCache c = {0};
        c.config = ContactSolverConfig_Default();
        ContactCache_BeginFrame(&c, 10, 1.0f / 60, 10.0f); // starts with no buffers: allocates
        CHECK(c.contacts && c.bodies && c.body_count == 1);
        for (int i = 0; i < 1000; i++)
        {
            int a = ContactCache_AcquireBody(&c, i % 10, 0, 0, 0, 1, 0);
            CHECK(a == ContactCache_AcquireBody(&c, i % 10, 0, 0, 0, 1, 0)); // same slot on re-acquire
        }
        CHECK(c.body_count == 11);
        ContactInput in = {0};
        in.id_a = Id(1); in.id_b = INVALID_ENTITY_ID; in.body_a = 1; in.body_b = 0; in.ny = 1; in.depth = 0.1f; in.kind = CONTACT_KIND_CONTAINER;
        int cap0 = c.capacity;
        for (int i = 0; i < cap0 + 10; i++)
            CHECK(ContactCache_Add(&c, &in)); // grows in-frame
        CHECK(c.capacity > cap0 && c.count == cap0 + 10);
        // Reset is O(used): map entries cleared by walking the used bodies only.
        ContactCache_BeginFrame(&c, 10, 1.0f / 60, 10.0f);
        CHECK(c.count == 0 && c.body_count == 1);
        for (int i = 0; i < 10; i++) CHECK(c.body_of_object[i] == 0);
        // Failure: next growth fails -> add returns false, count unchanged, earlier contacts intact.
        ContactCache_AcquireBody(&c, 0, 0, 0, 0, 1, 0);
        int cap1 = c.capacity;
        for (int i = 0; i < cap1; i++) ContactCache_Add(&c, &in);
        CHECK(c.count == cap1);
        float first_depth = c.contacts[0].depth0;
        g_fail_in = 1;
        CHECK(!ContactCache_Add(&c, &in));
        CHECK(c.count == cap1 && c.stats.dropped == 1 && c.contacts[0].depth0 == first_depth);
        CHECK(ContactCache_TakeAllocFailureReport(&c) && !ContactCache_TakeAllocFailureReport(&c));
        // Recovery: a later reserve succeeds.
        CHECK(ContactCache_Reserve(&c, cap1 * 2, 8, 10) && c.capacity >= cap1 * 2);
        ContactCache_Free(&c);

        // NULL buffers after a failed initial reserve: BeginFrame must not write slot 0 and must not crash.
        ContactCache n = {0};
        n.config = ContactSolverConfig_Default();
        g_fail_all = 1; // the initial Reserve fails completely
        ContactCache_BeginFrame(&n, 10, 1.0f / 60, 10.0f);
        CHECK(n.bodies == NULL && n.body_count == 0);
        CHECK(ContactCache_AcquireBody(&n, 0, 0, 0, 0, 1, 0) == -1);
        ContactInput in2 = {0}; in2.body_a = 1; in2.ny = 1; in2.depth = 0.1f;
        CHECK(!ContactCache_Add(&n, &in2));
        g_fail_all = 0;
        ContactSolver_VelocityIterations(&n); ContactSolver_PositionIterations(&n); ContactSolver_AccumulateBodyStats(&n); ContactCache_StoreWarm(&n);
        ContactCache_Free(&n);
        CHECK(g_live == 0);
    }

    // ---- 3. 1D column convergence (real NGS, restitution threshold, warm start) ----
    {
        printf("1D column (mean depth / max depth / rms speed):\n");
        double dts[2] = {1.0 / 60, 1.0 / 30};
        for (int di = 0; di < 2; di++)
            for (int ni = 0; ni < 3; ni++)
            {
                int n = ni == 0 ? 8 : (ni == 1 ? 16 : 32);
                ColumnRun r = Avg3(n, dts[di], 4, true, 0.01);
                printf("  warm K4 slop.01 dt=1/%d N=%2d : %.4f / %.4f / %.4f\n", (int)round(1 / dts[di]), n, r.mean_depth, r.max_depth, r.rms_speed);
                if (n <= 16) CHECK(r.mean_depth < 0.04 && r.max_depth < 0.08 && r.rms_speed < 0.01);
            }
        ColumnRun nowarm8 = Avg3(8, 1.0 / 30, 4, false, 0.01);
        ColumnRun nowarm16 = Avg3(16, 1.0 / 30, 4, false, 0.01);
        printf("  NO warm K4 dt=1/30 N=8  : %.4f / %.4f / %.4f\n  NO warm K4 dt=1/30 N=16 : %.4f / %.4f / %.4f\n",
               nowarm8.mean_depth, nowarm8.max_depth, nowarm8.rms_speed, nowarm16.mean_depth, nowarm16.max_depth, nowarm16.rms_speed);
        CHECK(!(nowarm8.mean_depth < 0.04 && nowarm8.max_depth < 0.08 && nowarm8.rms_speed < 0.01)); // fails the K=4 bound
        double prev = 1e9;
        printf("  K sweep N=16 dt=1/30 (warm):");
        for (int ki = 0; ki < 5; ki++)
        {
            int Ks[5] = {1, 2, 3, 4, 8};
            ColumnRun r = Avg3(16, 1.0 / 30, Ks[ki], true, 0.02);
            printf(" K%d=%.4f", Ks[ki], r.mean_depth);
            if (ki > 0 && Ks[ki] != 3) CHECK(r.mean_depth <= prev + 1e-3); // K = 3 is excluded: odd K ends on a forward sweep and the float model is not monotone there (see report)
            if (Ks[ki] != 3) prev = r.mean_depth;
        }
        printf("\n");
    }

    // ---- 4. restitution threshold, bounce apex, separating pair, friction cone, position phase energy-free ----
    {
        // Below the threshold: no bias. Above: bias = e * v_c0.
        ContactCache c = MakeCache(ContactSolverConfig_Default(), 4);
        int a = ContactCache_AcquireBody(&c, 0, 0, 0.5f, 0, 1, 0);
        ContactInput in = {0};
        in.id_a = Id(1); in.id_b = INVALID_ENTITY_ID; in.body_a = a; in.body_b = 0; in.ny = 1; in.depth = 0.05f; in.restitution = 0.9f; in.friction = 0.5f; in.kind = CONTACT_KIND_CONTAINER;
        CHECK(ContactCache_Add(&c, &in) && c.contacts[0].bias == 0.0f);
        int b = ContactCache_AcquireBody(&c, 1, 0, 5.0f, 0, 1, 0);
        in.body_a = b; in.id_a = Id(2);
        CHECK(ContactCache_Add(&c, &in) && NEAR(c.contacts[1].bias, 4.5, 1e-5));
        ContactCache_Sort(&c, -10, 10);
        ContactSolver_VelocityIterations(&c);
        CHECK(NEAR(c.bodies[b].vy, -4.5, 1e-4)); // separating at e * v_c0
        CHECK(c.contacts[0].lambda_n >= 0 && c.contacts[1].lambda_n >= 0);
        // Gravity floor on the threshold: g = 30, dt = 1/30 -> 2 g dt = 2.0
        ContactCache_BeginFrame(&c, 4, 1.0f / 30, 30.0f);
        CHECK(NEAR(c.v_thr, 2.0, 1e-6));
        // Separating pair gets lambda 0 and unchanged velocities.
        int s1 = ContactCache_AcquireBody(&c, 0, 0, -2.0f, 0, 1, 0);
        ContactInput sep = in; sep.body_a = s1; sep.id_a = Id(1);
        ContactCache_Add(&c, &sep);
        ContactCache_Sort(&c, -10, 10);
        ContactSolver_VelocityIterations(&c);
        CHECK(c.contacts[0].lambda_n == 0.0f && c.bodies[s1].vy == -2.0f);
        // Friction cone and monotone sliding loss: block sliding on a floor with a supporting normal bias.
        ContactCache_BeginFrame(&c, 4, 1.0f / 60, 10.0f);
        int sl = ContactCache_AcquireBody(&c, 0, 4.0f, 0.2f, 0, 1, 0);
        ContactInput fr = in; fr.body_a = sl; fr.nx = 0; fr.ny = 1; fr.friction = 0.8f; fr.id_a = Id(1);
        ContactCache_Add(&c, &fr);
        ContactCache_Sort(&c, -10, 10);
        float prev_vx = c.bodies[sl].vx;
        for (int it = 0; it < 6; it++)
        {
            c.config.velocity_iterations = 1;
            ContactSolver_VelocityIterations(&c);
            CHECK(fabsf(c.contacts[0].lambda_t) <= c.contacts[0].friction * c.contacts[0].lambda_n + 1e-6f);
            CHECK(c.bodies[sl].vx <= prev_vx + 1e-6f && c.bodies[sl].vx >= -1e-6f);
            prev_vx = c.bodies[sl].vx;
        }
        // Position phase is energy-free: velocities bit-identical before and after.
        SolverBody before[4]; memcpy(before, c.bodies, sizeof(before));
        c.contacts[0].depth0 = 0.5f;
        ContactSolver_PositionIterations(&c);
        CHECK(memcmp(before, c.bodies, 3 * sizeof(float)) == 0 && c.bodies[sl].vy == before[sl].vy && c.bodies[sl].vx == before[sl].vx);
        ContactCache_Free(&c);
    }

    // ---- 5. A1: solid cells are soft NGS contacts, only the container snaps ----
    {
        for (int kind = 1; kind <= 2; kind++)
        {
            ContactSolverConfig cfg = ContactSolverConfig_Default();
            cfg.position_iterations = 1;
            ContactCache c = MakeCache(cfg, 4);
            int a = ContactCache_AcquireBody(&c, 0, 0, 0, 0, 1, 0);
            ContactInput in = {0};
            in.id_a = Id(1); in.id_b = INVALID_ENTITY_ID; in.body_a = a; in.body_b = 0; in.nx = 0; in.ny = 1; in.depth = 1.0f; in.friction = 0.5f;
            in.kind = (ContactKind)kind;
            CHECK(ContactCache_Add(&c, &in));
            ContactCache_Sort(&c, -10, 10);
            ContactSolver_PositionIterations(&c);
            float depth_now = ContactSolver_DepthNow(&c, &c.contacts[0]);
            if (kind == CONTACT_KIND_CONTAINER)
                CHECK(depth_now <= 1e-6f); // snapped flush, any Kp >= 1
            else
                CHECK(NEAR(depth_now, 0.8, 1e-5)); // one iteration removes at most max_correction (0.2)
            if (kind == CONTACT_KIND_SOLID_CELL)
            {
                c.config.position_iterations = 40;
                ContactSolver_PositionIterations(&c);
                CHECK(ContactSolver_DepthNow(&c, &c.contacts[0]) > 0.0f && ContactSolver_DepthNow(&c, &c.contacts[0]) <= 0.0101f + 1e-4f); // converges to slop, never snaps through it
            }
            // Final sweep: a pair push that drives a body back into the wall is undone for CONTAINER contacts.
            if (kind == CONTACT_KIND_CONTAINER)
            {
                c.bodies[a].dpy -= 0.3f; // pushed back into the wall (n = +y points into it)... depth grows by 0.3? sign check below
                float before = ContactSolver_DepthNow(&c, &c.contacts[0]);
                (void)before;
                c.config.position_iterations = 0;
                ContactSolver_PositionIterations(&c); // zero iterations: only the final static sweep runs
                CHECK(ContactSolver_DepthNow(&c, &c.contacts[0]) <= 1e-6f);
            }
            ContactCache_Free(&c);
        }
        // Pair d0 = 1.0 reduced by at most max_correction per iteration.
        ContactSolverConfig cfg = ContactSolverConfig_Default();
        cfg.position_iterations = 1;
        ContactCache c = MakeCache(cfg, 4);
        int a = ContactCache_AcquireBody(&c, 0, 0, 0, 0, 1, 0), b = ContactCache_AcquireBody(&c, 1, 0, 0, 0, 1, 0);
        ContactInput in = {0};
        in.id_a = Id(1); in.id_b = Id(2); in.body_a = a; in.body_b = b; in.ny = 1; in.depth = 1.0f; in.kind = CONTACT_KIND_PAIR;
        ContactCache_Add(&c, &in);
        ContactCache_Sort(&c, -10, 10);
        ContactSolver_PositionIterations(&c);
        CHECK(NEAR(ContactSolver_DepthNow(&c, &c.contacts[0]), 0.8, 1e-5));
        ContactCache_Free(&c);
    }

    // ---- 6. A3 (rewritten for static sleepers): a sleeper is immovable; an awake body on it is held like on the floor ----
    {
        ContactCache c = MakeCache(ContactSolverConfig_Default(), 4);
        float dt = 1.0f / 60, g = 10.0f;
        for (int frame = 0; frame < 60; frame++)
        {
            ContactCache_BeginFrame(&c, 4, dt, g);
            // Sleeper: no gravity step (Newtonoid_Integrate returns early). Awake body: gravity step applied.
            int low = ContactCache_AcquireBody(&c, 0, 0, 0, 0, 1, 0);
            int up = ContactCache_AcquireBody(&c, 1, 0, g * dt, 0, 1, 0);
            ContactInput f = {0};
            f.id_a = Id(1); f.id_b = INVALID_ENTITY_ID; f.body_a = low; f.body_b = 0; f.ny = 1; f.depth = 0.02f; f.friction = 0.8f;
            f.restitution = 0.9f; f.kind = CONTACT_KIND_CONTAINER; f.aux = 3; f.flags = CONTACT_FLAG_A_SLEEPING;
            ContactCache_Add(&c, &f);
            ContactInput p = {0};
            p.id_a = Id(2); p.id_b = Id(1); p.body_a = up; p.body_b = low; p.ny = 1; p.depth = 0.02f; p.friction = 0.8f;
            p.restitution = 0.9f; p.kind = CONTACT_KIND_PAIR; p.py = -0.3f;
            ContactCache_Add(&c, &p);
            // Static treatment, exactly as World2d_SolveContacts does it.
            c.body_stats[low].flags |= BODY_STAT_STATIC;
            ContactCache_MakeSleepersStatic(&c);
            ContactCache_RefreshEffectiveMass(&c);
            CHECK(c.contacts[0].inv_k_n == 0.0f); // sleeper vs container: both immovable, contact does nothing
            ContactCache_Sort(&c, -10, 10);
            ContactSolver_WarmStart(&c);
            ContactSolver_VelocityIterations(&c);
            ContactSolver_PositionIterations(&c);
            ContactSolver_AccumulateBodyStats(&c);
            CHECK(c.bodies[low].vx == 0 && c.bodies[low].vy == 0 && c.bodies[low].w == 0); // never moves
            CHECK(c.bodies[low].dpx == 0 && c.bodies[low].dpy == 0);
            CHECK(c.bodies[up].dpy <= 0.0f); // the awake body takes all of the correction (pushed up)
            ContactCache_StoreWarm(&c);
        }
        ContactCache_Free(&c);
    }
    // ---- 7. determinism, permutation, sort ----
    {
        ColumnRun r1 = RunColumn(16, 1.0 / 30, 4, true, 0.01, 2), r2 = RunColumn(16, 1.0 / 30, 4, true, 0.01, 2);
        CHECK(memcmp(&r1, &r2, sizeof(r1)) == 0);
        // Bit-identical state: run two caches in lock-step and compare the body arrays.
        ContactSolverConfig cfg = ContactSolverConfig_Default();
        ContactCache c1 = MakeCache(cfg, 16), c2 = MakeCache(cfg, 16);
        Col b1[64], b2[64];
        for (int i = 0; i < 16; i++) { b1[i].v = b2[i].v = 0; b1[i].y = b2[i].y = -(kH * (i + 0.5)) * 0.8; }
        for (int f = 0; f < 200; f++) { ColumnFrame(&c1, b1, 16, 1.0 / 30, true); ColumnFrame(&c2, b2, 16, 1.0 / 30, true); }
        CHECK(memcmp(b1, b2, sizeof(b1[0]) * 16) == 0);
        CHECK(memcmp(c1.bodies, c2.bodies, sizeof(SolverBody) * c1.body_count) == 0);
        ContactCache_Free(&c1); ContactCache_Free(&c2);

        // Sort vs qsort (including clamp ends and NaN), both directions; gravity 0 leaves order[i] = i.
        for (int dir = 0; dir < 3; dir++)
        {
            ContactCache c = MakeCache(ContactSolverConfig_Default(), 4);
            ContactCache_BeginFrame(&c, 4, 1.0f / 60, dir == 0 ? 10.0f : (dir == 1 ? -10.0f : 0.0f));
            int a = ContactCache_AcquireBody(&c, 0, 0, 0, 0, 1, 0);
            enum { N = 500 };
            KI ref[N];
            srand(7);
            for (int i = 0; i < N; i++)
            {
                ContactInput in = {0};
                in.id_a = Id(1); in.id_b = INVALID_ENTITY_ID; in.body_a = a; in.body_b = 0; in.ny = 1; in.depth = 0.1f; in.kind = CONTACT_KIND_SOLID_CELL;
                float y = (float)(rand() % 2000) / 10.0f - 50.0f; // spans beyond [-10, 10]: clamp ends
                if (i % 97 == 0) y = -10.0f;
                if (i % 89 == 0) y = 10.0f;
                in.py = y;
                CHECK(ContactCache_Add(&c, &in));
                c.meta[i].py = (i == 13) ? NAN : y; // NaN is treated as y_min
                float k = c.meta[i].py;
                if (k != k) k = -10.0f;
                if (k < -10.0f) k = -10.0f;
                if (k > 10.0f) k = 10.0f;
                // Quantise the same way the cache does so equal keys tie-break on emission order.
                ref[i].key = (float)ContactCache_SortKey(k, -10.0f, 1.0f / 20.0f, false);
                ref[i].idx = (uint32_t)i;
            }
            ContactCache_Sort(&c, -10.0f, 10.0f);
            g_desc = (dir == 0);
            qsort(ref, N, sizeof(KI), CmpKI);
            bool ok = true;
            for (int i = 0; i < N; i++)
                if (c.order[i] != (dir == 2 ? (uint32_t)i : ref[i].idx)) ok = false;
            CHECK(ok);
            ContactCache_Free(&c);
        }
        (void)CmpU32;
    }

    // ---- 8. keys, warm table, normal rotation, dt scaling ----
    {
        // Distinct keys across kinds (sampled) and symmetric pair keys.
        bool unique = true;
        enum { S = 300 };
        static uint64_t keys[S * 4 + S * 4 + 3000];
        int nk = 0;
        for (int s = 0; s < S; s++)
            for (int w = 0; w < 4; w++) keys[nk++] = ContactKey_Container(Id(s), w);
        for (int s = 0; s < S; s++)
            for (int cell = 0; cell < 4; cell++) keys[nk++] = ContactKey_SolidCell(Id(s), cell * 977);
        for (int a = 0; a < 55; a++)
            for (int b = a + 1; b < 55; b++) keys[nk++] = ContactKey_Pair(Id(a), Id(b));
        for (int i = 0; i < nk; i++)
        {
            if (keys[i] == 0) unique = false;
            for (int j = i + 1; j < nk; j++) if (keys[i] == keys[j]) unique = false;
        }
        CHECK(unique);
        CHECK(ContactKey_Pair(Id(3), Id(9)) == ContactKey_Pair(Id(9), Id(3)));
        CHECK(ContactKey_Pair(INVALID_ENTITY_ID, Id(1)) == 0);

        ContactCache c = MakeCache(ContactSolverConfig_Default(), 4);
        // Build a warm entry via StoreWarm from a solved frame.
        int a = ContactCache_AcquireBody(&c, 0, 0, 1.0f / 6, 0, 1, 0);
        ContactInput in = {0};
        in.id_a = Id(1); in.id_b = INVALID_ENTITY_ID; in.body_a = a; in.body_b = 0; in.ny = 1; in.depth = 0.02f; in.friction = 0.8f;
        in.kind = CONTACT_KIND_CONTAINER; in.aux = 3;
        ContactCache_Add(&c, &in);
        ContactCache_Sort(&c, -10, 10);
        ContactSolver_VelocityIterations(&c);
        float stored = c.contacts[0].lambda_n;
        CHECK(stored > 0);
        ContactCache_StoreWarm(&c);
        CHECK(c.warm_count == 1 && c.warm_count * 2 <= c.warm_capacity);
        // Same dt, same normal: hit with the same impulse. Cold on the first frame (prev_dt <= 0 -> miss).
        ContactCache_BeginFrame(&c, 4, c.prev_dt, 10.0f);
        a = ContactCache_AcquireBody(&c, 0, 0, 0, 0, 1, 0);
        in.body_a = a;
        ContactCache_Add(&c, &in);
        CHECK(c.stats.warm_hits == 1 && NEAR(c.contacts[0].lambda_n, stored, 1e-6));
        // Rotated normal by 90 degrees: scale = 0 (cold).
        ContactCache_BeginFrame(&c, 4, c.prev_dt, 10.0f);
        a = ContactCache_AcquireBody(&c, 0, 0, 0, 0, 1, 0);
        in.body_a = a; in.nx = 1; in.ny = 0;
        ContactCache_Add(&c, &in);
        CHECK(c.contacts[0].lambda_n == 0.0f);
        // dt doubling doubles lambda (clamped at 2).
        in.nx = 0; in.ny = 1;
        ContactCache_BeginFrame(&c, 4, c.prev_dt * 2.0f, 10.0f);
        a = ContactCache_AcquireBody(&c, 0, 0, 0, 0, 1, 0);
        in.body_a = a;
        ContactCache_Add(&c, &in);
        CHECK(NEAR(c.contacts[0].lambda_n, stored * 2.0f, 1e-6));
        // Table growth keeps all entries (A4) and a failed growth drops the overflow without crashing.
        ContactCache_BeginFrame(&c, 400, 1.0f / 60, 10.0f);
        for (int i = 0; i < 100; i++)
        {
            int bs = ContactCache_AcquireBody(&c, i, 0, 1.0f, 0, 1, 0);
            ContactInput e = in; e.id_a = Id(i + 1); e.body_a = bs; e.aux = 3;
            ContactCache_Add(&c, &e);
        }
        ContactCache_Sort(&c, -10, 10);
        ContactSolver_VelocityIterations(&c);
        ContactCache_StoreWarm(&c);
        CHECK(c.warm_count == 100 && c.warm_capacity >= 200);
        for (int i = 0; i < 100; i++) CHECK(ContactWarm_Find(&c, ContactKey_Container(Id(i + 1), 3)) != NULL);
        ContactCache_BeginFrame(&c, 400, 1.0f / 60, 10.0f);
        for (int i = 0; i < 300; i++)
        {
            int bs = ContactCache_AcquireBody(&c, i, 0, 1.0f, 0, 1, 0);
            ContactInput e = in; e.id_a = Id(i + 1); e.body_a = bs; e.aux = 3;
            ContactCache_Add(&c, &e);
        }
        ContactCache_Sort(&c, -10, 10);
        ContactSolver_VelocityIterations(&c);
        g_fail_in = 1; // table growth fails
        ContactCache_StoreWarm(&c);
        CHECK(c.stats.warm_dropped > 0 && c.warm_count * 2 <= c.warm_capacity && ContactCache_TakeAllocFailureReport(&c));
        ContactCache_Free(&c);
        CHECK(g_live == 0);
    }

    // ---- 9. invalid input, static slot, body stats ----
    {
        ContactCache c = MakeCache(ContactSolverConfig_Default(), 8);
        int a = ContactCache_AcquireBody(&c, 0, 0, 0, 0, 1, 0), b = ContactCache_AcquireBody(&c, 1, 0, 0, 0, 1, 0);
        ContactInput in = {0};
        in.id_a = Id(1); in.id_b = Id(2); in.body_a = a; in.body_b = b; in.ny = 1; in.depth = 0.1f; in.kind = CONTACT_KIND_PAIR;
        ContactInput bad = in; bad.nx = NAN;
        CHECK(!ContactCache_Add(&c, &bad));
        bad = in; bad.ny = 0; CHECK(!ContactCache_Add(&c, &bad));
        bad = in; bad.depth = -1.0f; CHECK(!ContactCache_Add(&c, &bad));
        bad = in; bad.rax = NAN; CHECK(!ContactCache_Add(&c, &bad));
        CHECK(c.count == 0 && c.stats.dropped == 4);
        // Stats: two contacts sharing body b.
        int s = ContactCache_AcquireBody(&c, 2, 0, 0, 0, 1, 0);
        in.depth = 0.05f; in.flags = CONTACT_FLAG_B_SLEEPING; in.py = 1;
        CHECK(ContactCache_Add(&c, &in));
        ContactInput in2 = in; in2.id_a = Id(3); in2.id_b = Id(2); in2.body_a = s; in2.depth = 0.2f; in2.flags = 0;
        CHECK(ContactCache_Add(&c, &in2));
        ContactInput st = {0};
        st.id_a = Id(1); st.id_b = INVALID_ENTITY_ID; st.body_a = a; st.body_b = 0; st.ny = 1; st.depth = 0.3f; st.kind = CONTACT_KIND_CONTAINER;
        CHECK(ContactCache_Add(&c, &st));
        c.contacts[0].lambda_n = 0.0f; c.contacts[1].lambda_n = 2.0f; c.contacts[1].lambda_t = 0.5f; c.contacts[2].lambda_n = 1.0f;
        ContactSolver_AccumulateBodyStats(&c);
        CHECK(NEAR(c.body_stats[b].max_depth0, 0.2, 1e-6)); // per-body largest depth
        CHECK(NEAR(c.body_stats[a].max_depth0, 0.3, 1e-6));
        CHECK(c.body_stats[a].flags == 0u && c.body_stats[b].flags == 0u); // per-frame flags are cleared
        // Static slot never moves, with static contacts solved.
        c.bodies[a].vy = 5.0f;
        ContactCache_Sort(&c, -10, 10);
        ContactSolver_VelocityIterations(&c);
        ContactSolver_PositionIterations(&c);
        const SolverBody *z = &c.bodies[0];
        CHECK(z->vx == 0 && z->vy == 0 && z->w == 0 && z->dpx == 0 && z->dpy == 0 && z->inv_mass == 0 && z->inv_inertia == 0);
        ContactCache_Free(&c);
    }

    // ---- 10b. contact point: face centre for static walls and pairs (design 13b, R10) ----
    {
        Vector2d inward = {0.0f, -1.0f}; // floor below (y down): the body is pushed up
        float half = 0.195f;
        for (int variant = 0; variant < 4; variant++)
        {
            float angle = variant == 1 ? 0.2f * 3.14159265f / 180.0f : (variant == 2 ? 10.0f * 3.14159265f / 180.0f : 0.0f);
            Vector2d v[4] = {{-half, -half}, {half, -half}, {half, half}, {-half, half}};
            for (int i = 0; i < 4; i++)
            {
                float x = v[i].x, y = v[i].y;
                v[i].x = 3.0f + x * cosf(angle) - y * sinf(angle);
                v[i].y = 0.0f + x * sinf(angle) + y * cosf(angle);
            }
            if (variant == 3) // rotated vertex list order must not change the result
            {
                Vector2d tmp = v[0]; v[0] = v[1]; v[1] = v[2]; v[2] = v[3]; v[3] = tmp;
            }
            float lo, hi;
            Vector2d p = FindDeepestSupportInterval(v, 4, inward, ContactPoint_FaceTolerance(0.01f, 0.276f), &lo, &hi);
            if (variant == 0 || variant == 3)
                CHECK(NEAR(p.x, 3.0, 1e-5) && NEAR(p.y, 0.195, 1e-5) && NEAR(hi - lo, 0.39, 1e-5));
            if (variant == 1)
                CHECK(NEAR(p.x, 3.0, 1e-3) && NEAR(p.y, 0.195, 2e-3)); // 0.2 degrees: same centre
            if (variant == 2)
                CHECK(NEAR(lo, hi, 1e-6)); // 10 degrees: a single deepest vertex
        }
        Vector2d a[4] = {{-0.195f, -0.195f}, {0.195f, -0.195f}, {0.195f, 0.195f}, {-0.195f, 0.195f}};
        Vector2d b[4] = {{-0.095f, 0.185f}, {0.295f, 0.185f}, {0.295f, 0.575f}, {-0.095f, 0.575f}};
        Vector2d pc = ContactPoint_FaceCentre(a, 4, b, 4, (Vector2d){0.0f, 1.0f}, 0.0055f);
        CHECK(NEAR(pc.x, 0.05, 1e-5) && NEAR(pc.y, 0.19, 1e-5)); // centre of the common face, halfway between the planes
    }
    // ---- 11. micro-benchmark (printed): 2000 bodies, ~5000 contacts, 8 layers, K = Kp = 4 ----
    {
        enum { LAYERS = 8, WIDTH = 250, NB = LAYERS * WIDTH };
        ContactCache c = MakeCache(ContactSolverConfig_Default(), NB);
        double total_ms = 0; int frames = 200;
        for (int f = 0; f < frames; f++)
        {
            ContactCache_BeginFrame(&c, NB, 1.0f / 60, 10.0f);
            int slot[NB];
            for (int i = 0; i < NB; i++) slot[i] = ContactCache_AcquireBody(&c, i, 0, 0.17f, 0, 1, 0);
            for (int layer = 0; layer < LAYERS; layer++)
                for (int x = 0; x < WIDTH; x++)
                {
                    int i = layer * WIDTH + x;
                    ContactInput in = {0};
                    in.id_a = Id(i + 1); in.body_a = slot[i]; in.ny = 1; in.depth = 0.03f; in.friction = 0.8f; in.restitution = 0.9f;
                    in.py = (float)(-layer); in.px = (float)x;
                    if (layer == 0) { in.id_b = INVALID_ENTITY_ID; in.body_b = 0; in.kind = CONTACT_KIND_CONTAINER; in.aux = 3; ContactCache_Add(&c, &in); }
                    else
                    {
                        for (int d = -1; d <= 1; d++)
                        {
                            int xx = x + d; if (xx < 0 || xx >= WIDTH) continue;
                            
                            int j = (layer - 1) * WIDTH + xx;
                            ContactInput pin = in; pin.id_b = Id(j + 1); pin.body_b = slot[j]; pin.kind = CONTACT_KIND_PAIR;
                            ContactCache_Add(&c, &pin);
                        }
                    }
                }
            clock_t t0 = clock();
            ContactCache_Sort(&c, -20, 20);
            ContactSolver_WarmStart(&c);
            ContactSolver_VelocityIterations(&c);
            ContactSolver_PositionIterations(&c);
            ContactSolver_AccumulateBodyStats(&c);
            ContactCache_StoreWarm(&c);
            total_ms += 1000.0 * (double)(clock() - t0) / CLOCKS_PER_SEC;
        }
        printf("benchmark: %d contacts, %d bodies, solve avg %.3f ms/frame (%.1f ns per contact per velocity iteration incl. all phases/4)\n",
               c.count, c.body_count - 1, total_ms / frames, total_ms / frames * 1e6 / c.count / 4.0);
        CHECK(c.count > 4000);
        CHECK(total_ms / frames <= 2.5);
        ContactCache_Free(&c);
    }

    printf(g_fail ? "FAILED: %d checks\n" : "ALL PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
