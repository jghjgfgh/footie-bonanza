# Test targets.
#
# footie_tests        — unit tests over core and sim logic.
# footie_determinism_tests — the replay-hash suite. Kept as its own executable and
#                     its own CTest entry so CI can report a determinism failure
#                     distinctly from an ordinary logic failure: a determinism
#                     regression means every recorded replay (and, from Phase 8,
#                     netplay) is invalid, which is a different kind of alarm.
#
# Neither links raylib: all of this must run on a headless CI box.

add_executable(footie_tests
    unit/test_main.cpp
    unit/rng_test.cpp
    unit/fixed_timestep_test.cpp
    unit/event_bus_test.cpp
    unit/snapshot_test.cpp
    unit/input_test.cpp
    unit/tuning_test.cpp
    unit/trajectory_test.cpp
    unit/ball_control_test.cpp
)

target_link_libraries(footie_tests
    PRIVATE footie_sim doctest::doctest footie_common_flags
)

# Lets the tuning test parse the tuning/ files this repository actually ships,
# so a typo in them fails a test rather than surfacing in play.
target_compile_definitions(footie_tests
    PRIVATE FOOTIE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)

# Phase 2 adds determinism/save_restore_test.cpp here, once the registry
# snapshot/restore machinery exists (that is the rollback prerequisite the plan
# front-loads so Phase 8 is an integration rather than a rewrite).
add_executable(footie_determinism_tests
    unit/test_main.cpp
    determinism/replay_hash_test.cpp
)

target_link_libraries(footie_determinism_tests
    PRIVATE footie_sim doctest::doctest footie_common_flags
)

add_test(NAME unit         COMMAND footie_tests)
add_test(NAME determinism  COMMAND footie_determinism_tests)

set_tests_properties(determinism PROPERTIES LABELS "determinism")
