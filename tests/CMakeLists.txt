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
    unit/item_inventory_test.cpp
    unit/shared_button_test.cpp
    unit/tuning_test.cpp
    unit/trajectory_test.cpp
    unit/ball_control_test.cpp
    unit/player_switching_test.cpp
    unit/combat_test.cpp
    unit/rules_test.cpp
    unit/keeper_ai_test.cpp
    unit/scenario_test.cpp
    unit/super_strike_test.cpp
    modapi/mod_api_test.cpp
)

target_link_libraries(footie_tests
    PRIVATE footie_sim footie_script doctest::doctest footie_common_flags
)

# Lets the tuning test parse the tuning/ files this repository actually ships,
# so a typo in them fails a test rather than surfacing in play.
target_compile_definitions(footie_tests
    PRIVATE FOOTIE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)

add_executable(footie_determinism_tests
    unit/test_main.cpp
    determinism/replay_hash_test.cpp
    determinism/save_restore_test.cpp
    determinism/mod_rollback_test.cpp
    determinism/det_math_test.cpp
)

target_link_libraries(footie_determinism_tests
    PRIVATE footie_sim footie_script doctest::doctest footie_common_flags
)

# The mod determinism gate reads the repository's own mods/.
target_compile_definitions(footie_determinism_tests
    PRIVATE FOOTIE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)

# Presentation-side tests, built only with the client. They link raylib, and the
# suites above must never: running where there is no GL and no sound card is the
# whole point of them, and linking presentation in would quietly delete that.
if(FOOTIE_BUILD_CLIENT)
    add_executable(footie_client_tests
        unit/test_main.cpp
        client/audio_test.cpp
        client/gc_adapter_test.cpp
        client/lobby_screen_test.cpp
        client/gc_frame_test.cpp
    )
    target_link_libraries(footie_client_tests
        PRIVATE footie_audio footie_render footie_sim doctest::doctest footie_common_flags
    )
    add_test(NAME client COMMAND footie_client_tests)
endif()

# Netplay, against a virtual clock. Its own executable and its own CTest entry for
# the same reason determinism has one: a desync is a different kind of alarm from a
# logic failure, and it should be readable as such in CI.
add_executable(footie_netsim_tests
    unit/test_main.cpp
    netsim/netsim_test.cpp
    netsim/session_test.cpp
    netsim/protocol_test.cpp
    netsim/enet_test.cpp
    netsim/soak_test.cpp
    netsim/chaos_rollback_test.cpp
    netsim/discovery_test.cpp
)
target_link_libraries(footie_netsim_tests
    PRIVATE footie_net footie_sim footie_script doctest::doctest footie_common_flags
)
# The chaos-rollback test runs the real content, so it needs to find it.
target_compile_definitions(footie_netsim_tests PRIVATE
    FOOTIE_TUNING_DIR="${CMAKE_SOURCE_DIR}/tuning"
    FOOTIE_MODS_DIR="${CMAKE_SOURCE_DIR}/mods")
add_test(NAME netsim COMMAND footie_netsim_tests)
set_tests_properties(netsim PROPERTIES LABELS "determinism")

# The simulation must not reach the C library's transcendentals. Checked against
# the built libraries rather than the source, so it cannot be dodged by an alias
# or a helper (tools/check-no-libm.cmake explains why it matters).
find_program(FOOTIE_NM nm)
add_test(NAME no_libm COMMAND ${CMAKE_COMMAND}
    "-DLIBRARIES=$<TARGET_FILE:footie_sim>;$<TARGET_FILE:footie_core>"
    "-DNM=${FOOTIE_NM}"
    -P "${CMAKE_SOURCE_DIR}/tools/check-no-libm.cmake")
set_tests_properties(no_libm PROPERTIES LABELS "determinism")

# Shipped mods must live inside the sandbox (DESIGN.md 6.8, the vertical slice's
# "zero private hooks"). The VM refuses these at runtime; this refuses them at CI
# time, where the failure belongs.
add_test(NAME mod_purity COMMAND ${CMAKE_COMMAND}
    "-DMODS_DIR=${CMAKE_SOURCE_DIR}/mods"
    -P "${CMAKE_SOURCE_DIR}/tools/check-mod-purity.cmake")

add_test(NAME unit         COMMAND footie_tests)
add_test(NAME determinism  COMMAND footie_determinism_tests)

set_tests_properties(determinism PROPERTIES LABELS "determinism")
