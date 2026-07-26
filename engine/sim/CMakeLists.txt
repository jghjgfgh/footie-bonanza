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
)

target_include_directories(footie_sim PUBLIC include)

target_link_libraries(footie_sim
    PUBLIC  footie_core EnTT::EnTT footie_determinism
    PRIVATE Jolt
    PRIVATE footie_common_flags
)

add_library(footie::sim ALIAS footie_sim)
