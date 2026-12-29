# Headless engine regression tests. Opt in with -DBUILD_TESTS=ON (the "tests" presets do this), then build the
# `engine_tests` target and run `ctest`. See tools/run_tests.ps1. None of these open a window or touch the GPU.
set(ENGINE_ROOT "${CMAKE_SOURCE_DIR}")

# Engine sources that the 3D physics tests link (the split world3d files, the body and their small dependencies).
set(ENGINE_3D_CORE
    "${ENGINE_ROOT}/src/engine/world/world3d.c"
    "${ENGINE_ROOT}/src/engine/world/world3d_collide.c"
    "${ENGINE_ROOT}/src/engine/world/world3d_solver.c"
    "${ENGINE_ROOT}/src/engine/world/world3d_raycast.c"
    "${ENGINE_ROOT}/src/engine/world/world3d_seams.c"
    "${ENGINE_ROOT}/src/engine/world/world3d_volume.c" # The world volume (a matter grid)
    "${ENGINE_ROOT}/src/engine/world/fluid_spill.c"    # Spills in the volume (World3d_Destroy frees them)
    "${ENGINE_ROOT}/src/engine/physics/matter_grid.c"
    "${ENGINE_ROOT}/src/engine/physics/body3d.c"
    "${ENGINE_ROOT}/src/engine/physics/body3d_convex.c"
    "${ENGINE_ROOT}/src/common/math/geometry.c" # ConvexHull_2dWith / Polygon_Moments (body3d.c)
    "${ENGINE_ROOT}/src/common/math/helpers.c"  # GetRandomFloat (geometry.c)
    "${ENGINE_ROOT}/src/common/math/cvectors3d.c"
    "${ENGINE_ROOT}/src/common/math/cvectors2d.c"
    "${ENGINE_ROOT}/src/common/memory/cmemory.c"
    "${ENGINE_ROOT}/src/common/log.c"
    "${ENGINE_ROOT}/src/common/collections/linear_array.c"
    "${ENGINE_ROOT}/src/common/collections/dynamic_array.c" # ClearDArray (World3d_Destroy frees the grid cells)
    "${CMAKE_CURRENT_SOURCE_DIR}/world3d_matter_stubs.c")

set(ENGINE_TEST_TARGETS "")

# engine_test(<name> <test source> [extra engine sources...]): builds tests/<test source> into the executable <name>
# and registers it with CTest. Headers come from include/ and raylib's headers (the engine's types use raylib's).
function(engine_test name source)
    add_executable(${name} "${CMAKE_CURRENT_SOURCE_DIR}/${source}" ${ARGN})
    target_include_directories(${name} PRIVATE
        "${ENGINE_ROOT}/include"
        "$<TARGET_PROPERTY:raylib,INTERFACE_INCLUDE_DIRECTORIES>")
    # Warnings on the test's own source only; the engine files it links build with the game's flags.
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/${source}" PROPERTIES COMPILE_OPTIONS "-Wall")
    if(NOT WIN32)
        target_link_libraries(${name} PRIVATE m)
    endif()
    set_target_properties(${name} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
    # Tests read sample files (models) by repo-relative path, so run from the source root.
    add_test(NAME ${name} COMMAND ${name} WORKING_DIRECTORY "${ENGINE_ROOT}")
    set(ENGINE_TEST_TARGETS ${ENGINE_TEST_TARGETS} ${name} PARENT_SCOPE)
endfunction()

# Pure header tests (no engine sources linked).
engine_test(test_cell_occupancy cell_occupancy_test.c)
engine_test(test_pair_key_container pair_key_container_test.c)
engine_test(test_cell_walls cell_walls_test.c)
engine_test(test_world_growth world_growth_test.c)
engine_test(test_world_trim world_trim_test.c)
# (contact_solver_test.c includes world2d_contact_solver.c itself to reach its static helpers.)
engine_test(test_contact_solver contact_solver_test.c
    "${ENGINE_ROOT}/src/engine/world/world2d_sleep_wake.c")
engine_test(test_static_sleepers static_sleepers_test.c
    "${ENGINE_ROOT}/src/engine/world/world2d_contact_solver.c"
    "${ENGINE_ROOT}/src/engine/world/world2d_sleep_wake.c")

# Small engine modules.
engine_test(test_line_raster line_raster_test.c "${ENGINE_ROOT}/src/common/math/line_raster.c")
# The play camera controller (tilt limits, spring arm, rig); the Camera module's three functions it calls are stubbed.
engine_test(test_light_cone light_cone_test.c "${ENGINE_ROOT}/src/engine/entities/light.c"
            "${ENGINE_ROOT}/src/common/math/cvectors3d.c")
engine_test(test_player_camera player_camera_controller_test.c
    "${ENGINE_ROOT}/src/engine/camera/player_camera_controller.c"
    "${ENGINE_ROOT}/src/common/math/cvectors3d.c"
    "${ENGINE_ROOT}/src/common/math/cvectors2d.c"
    "${ENGINE_ROOT}/src/common/math/helpers.c") # ClampFloat
engine_test(test_log_format log_format_test.c "${ENGINE_ROOT}/src/common/log.c")
engine_test(test_convex_store convex_store_test.c
    "${ENGINE_ROOT}/src/engine/physics/body3d.c"
    "${ENGINE_ROOT}/src/engine/physics/body3d_convex.c"
    "${ENGINE_ROOT}/src/common/math/geometry.c" # ConvexHull_2dWith / Polygon_Moments (body3d.c)
    "${ENGINE_ROOT}/src/common/math/helpers.c"  # GetRandomFloat (geometry.c)
    "${ENGINE_ROOT}/src/common/math/cvectors3d.c"
    "${ENGINE_ROOT}/src/common/math/cvectors2d.c"
    "${ENGINE_ROOT}/src/common/memory/cmemory.c"
    "${ENGINE_ROOT}/src/common/collections/linear_array.c" # geometry.c
    "${ENGINE_ROOT}/src/common/log.c")

# The 2D collider fit (Collider2d_FitToOutline): rotor blades, gear teeth, ordinary and concave outlines.
engine_test(test_collider2d_fit collider2d_fit_test.c
    "${ENGINE_ROOT}/src/engine/persistence/collider2d_json.c" # Save and load of the pieces (scene writer stubbed)
    "${ENGINE_ROOT}/src/engine/physics/collider2d.c"
    "${ENGINE_ROOT}/src/common/math/geometry.c"
    "${ENGINE_ROOT}/src/common/math/helpers.c"  # GetRandomFloat (geometry.c)
    "${ENGINE_ROOT}/src/common/math/cvectors2d.c"
    "${ENGINE_ROOT}/src/common/memory/cmemory.c"
    "${ENGINE_ROOT}/src/common/collections/linear_array.c"
    "${ENGINE_ROOT}/src/common/log.c")
target_link_libraries(test_collider2d_fit PRIVATE cjson)
# The 2D piece pick (PiecePick_Body2d / PiecePick_HitsPrism): pure matrix maths over a body's collider pieces.
engine_test(test_piece_pick piece_pick_test.c
    "${ENGINE_ROOT}/src/engine/world/piece_pick.c"
    "${ENGINE_ROOT}/src/engine/physics/collider2d.c"
    "${ENGINE_ROOT}/src/common/math/geometry.c"
    "${ENGINE_ROOT}/src/common/math/helpers.c"  # GetRandomFloat (geometry.c)
    "${ENGINE_ROOT}/src/common/math/cvectors2d.c"
    "${ENGINE_ROOT}/src/common/memory/cmemory.c"
    "${ENGINE_ROOT}/src/common/collections/linear_array.c"
    "${ENGINE_ROOT}/src/common/log.c")
# Gear meshing (GearSystem_Update, GearSystem_AreMeshed: the pair rule the 2D physics skips contact by), registry stubbed.
engine_test(test_gear_mesh gear_mesh_test.c
    "${ENGINE_ROOT}/src/engine/system/entities/gear_system.c"
    "${ENGINE_ROOT}/src/engine/entities/motor.c" # MotorComponent_IsActive (a gear's driver is one with an active motor)
    "${ENGINE_ROOT}/src/common/math/geometry.c"
    "${ENGINE_ROOT}/src/common/math/helpers.c"  # GetRandomFloat (geometry.c)
    "${ENGINE_ROOT}/src/common/math/cvectors2d.c"
    "${ENGINE_ROOT}/src/common/memory/cmemory.c"
    "${ENGINE_ROOT}/src/common/collections/linear_array.c"
    "${ENGINE_ROOT}/src/common/log.c")
# Motors (MotorComponent, MotorSystem_Update with the real Body2d_Integrate), registry stubbed.
engine_test(test_motor motor_test.c
    "${ENGINE_ROOT}/src/engine/entities/motor.c"
    "${ENGINE_ROOT}/src/engine/system/entities/motor_system.c"
    "${ENGINE_ROOT}/src/engine/physics/body2d.c"
    "${ENGINE_ROOT}/src/engine/physics/collider2d.c"
    "${ENGINE_ROOT}/src/common/math/geometry.c"
    "${ENGINE_ROOT}/src/common/math/helpers.c"  # GetRandomFloat (geometry.c)
    "${ENGINE_ROOT}/src/common/math/cvectors2d.c"
    "${ENGINE_ROOT}/src/common/math/affine_space_ops.c"
    "${ENGINE_ROOT}/src/common/math/coordinate_space.c" # CalcSnappedAABB_Vertices (Body2d_SnapExtent)
    "${ENGINE_ROOT}/src/common/collections/dynamic_array.c" # MakeDArray (coordinate_space.c)
    "${ENGINE_ROOT}/src/common/memory/cmemory.c"
    "${ENGINE_ROOT}/src/common/collections/linear_array.c"
    "${ENGINE_ROOT}/src/common/log.c")
# Scene migration (SceneMigrate, schema 5 -> 6: spin becomes a motor component).
engine_test(test_scene_migration scene_migration_test.c
    "${ENGINE_ROOT}/src/engine/persistence/scene_migrations.c"
    "${ENGINE_ROOT}/src/engine/entities/sun.c" # SunComponent_Initialise (the 2 -> 3 step)
    "${ENGINE_ROOT}/src/engine/entities/motor.c" # The motor's own validity rules
    "${ENGINE_ROOT}/src/common/math/helpers.c" # ClampFloat (the motor's rules)
    "${ENGINE_ROOT}/src/common/log.c")
target_link_libraries(test_scene_migration PRIVATE cjson)# 3D physics.
engine_test(test_world3d_solver world3d_solver_test.c ${ENGINE_3D_CORE})
engine_test(test_world3d_raypick world3d_raypick_test.c ${ENGINE_3D_CORE})
# A container's contents (FluidComponent): the ideal gas, the liquid's mass and the limits.
engine_test(test_fluid fluid_test.c "${ENGINE_ROOT}/src/engine/entities/fluid.c" "${ENGINE_ROOT}/src/common/math/helpers.c")
# The matter cell walk (MatterGrid_RayCast) against a brute-force reference.
engine_test(test_matter_grid_raycast matter_grid_raycast_test.c
    "${ENGINE_ROOT}/src/engine/physics/matter_grid.c"
    "${ENGINE_ROOT}/src/engine/physics/body3d.c"
    "${ENGINE_ROOT}/src/engine/physics/body3d_convex.c"
    "${ENGINE_ROOT}/src/common/math/geometry.c" # ConvexHull_2dWith / Polygon_Moments (body3d.c)
    "${ENGINE_ROOT}/src/common/math/helpers.c"  # GetRandomFloat (geometry.c)
    "${ENGINE_ROOT}/src/common/math/cvectors3d.c"
    "${ENGINE_ROOT}/src/common/math/cvectors2d.c"
    "${ENGINE_ROOT}/src/common/memory/cmemory.c"
    "${ENGINE_ROOT}/src/common/collections/linear_array.c" # geometry.c
    "${ENGINE_ROOT}/src/common/log.c")

# The broad-phase benchmark (not a test: it prints timings). Run build/Tests/tests/bench_world3d_broad_phase.exe [bodies].
add_executable(bench_world3d_broad_phase world3d_broad_phase_bench.c ${ENGINE_3D_CORE})
target_include_directories(bench_world3d_broad_phase PRIVATE
    "${ENGINE_ROOT}/include"
    "$<TARGET_PROPERTY:raylib,INTERFACE_INCLUDE_DIRECTORIES>")
set_target_properties(bench_world3d_broad_phase PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

add_custom_target(engine_tests DEPENDS ${ENGINE_TEST_TARGETS} bench_world3d_broad_phase)
