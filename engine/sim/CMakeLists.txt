# engine/sim — the simulation.
#
# This target MUST NOT link raylib, or any other presentation dependency
# (DESIGN.md 7.2). The headless executable and the determinism tests link it
# without a GL stack present, which is what keeps that boundary honest: if
# somebody includes raylib.h here, the headless build stops compiling.
#
# footie_determinism is PUBLIC because the floating-point constraints must apply
# to every translation unit that participates in a tick, not just to this one.

add_library(footie_sim STATIC
    src/world.cpp
    src/simulation.cpp
    src/systems.cpp
    src/scenario.cpp
    src/jolt_world.cpp
    src/ball_trajectory.cpp
    src/sys_char_state.cpp
    src/sys_ball_control.cpp
    src/sim_saveload.cpp
    src/sys_player_switching.cpp
    src/sys_combat.cpp
    src/sys_rules.cpp
    src/sys_keeper.cpp
    src/sys_ai.cpp
    src/sys_items.cpp
)

target_include_directories(footie_sim PUBLIC include)

target_link_libraries(footie_sim
    PUBLIC  footie_core EnTT::EnTT footie_determinism
    PRIVATE Jolt
    PRIVATE footie_common_flags
)

add_library(footie::sim ALIAS footie_sim)

# Guard against a system having two definitions.
#
# When a system graduates from its placeholder in systems.cpp to its own
# translation unit, the stub has to be deleted. Leaving both is an ODR violation
# that links without complaint — the linker simply picks one, and if it picks the
# stub the entire system becomes dead code that still appears to run. That
# happened to sysCombat, and only a behavioural test caught it.
add_custom_target(footie_sim_check_systems ALL
    COMMAND ${CMAKE_COMMAND}
        -DSIM_SRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}/src
        -P ${CMAKE_SOURCE_DIR}/cmake/FootieCheckSystems.cmake
    COMMENT "Checking each simulation system is defined exactly once"
    VERBATIM
)
add_dependencies(footie_sim footie_sim_check_systems)
