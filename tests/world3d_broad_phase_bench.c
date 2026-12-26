// Broad-phase benchmark: N spheres (first argument, default 1000) falling into a 64 x 64 world, 120 frames of
// World3d_Update, timed, with a position checksum to compare runs. A benchmark, not a pass/fail test, so it is built by
// the bench_world3d_broad_phase target and is not registered with CTest. Reuses the solver test's stubs.
#define main solver_test_main
#include "world3d_solver_test.c"
#undef main

static Cell s_big_cells[64 * 64];

int main(int argc, char **argv)
{
    const int n = (argc > 1) ? atoi(argv[1]) : 1000;
    static World2d world;
    memset(&world, 0, sizeof world);
    for (int i = 0; i < 64 * 64; i++)
    {
        s_big_cells[i].flags = CELL_FLAG_PRESENT;
    }
    Space2d *space = &world.grid_space.space;
    space->columns = 64;
    space->rows = 64;
    space->cells.items = s_big_cells;
    space->cells.elem_bytes = sizeof(Cell);
    space->cells.count = 64 * 64;
    world.grid_space.object.restitution = 0.2f;
    world.grid_space.object.friction = 0.5f;
    world.height_gravity = 9.8f;
    World3d_AttachToWorld(&world);
    srand(7);
    for (int i = 0; i < n; i++)
    {
        Body3dParams p = {0};
        p.shape = BODY3D_SHAPE_SPHERE;
        p.half_extents = (Vector3d){0.3f, 0.3f, 0.3f};
        p.position = (Vector3d){1.0f + 62.0f * (float)rand() / RAND_MAX, 1.0f + 62.0f * (float)rand() / RAND_MAX,
                                0.5f + 4.0f * (float)rand() / RAND_MAX};
        p.orientation = IDENTITY_QUATERNION;
        p.mass = 1.0f;
        p.restitution = 0.2f;
        p.friction = 0.5f;
        Body3d body;
        if (Body3d_Make(&p, &body))
        {
            World3d_AddBody(world.world3d, &body);
        }
    }
    clock_t start = clock();
    for (int frame = 0; frame < 120; frame++)
    {
        World3d_Update(&world, WORLD3D_FIXED_STEP);
    }
    double ms = 1000.0 * (double)(clock() - start) / CLOCKS_PER_SEC;
    // A checksum of where the bodies ended up, so both builds can be compared for identical results.
    double sum = 0.0;
    for (int i = 0; i < World3d_BodyCount(world.world3d); i++)
    {
        const Body3d *b = &World3d_Bodies(world.world3d)[i];
        sum += b->position.x * 1.0 + b->position.y * 3.0 + b->position.z * 7.0;
    }
    printf("%d bodies: 120 frames in %.0f ms (%.2f ms per frame), checksum %.6f\n", n, ms, ms / 120.0, sum);
    return 0;
}
