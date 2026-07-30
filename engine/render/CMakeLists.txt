# engine/render — presentation.
#
# Depends on footie_sim for the read-only World/snapshot types, and on raylib.
# The dependency direction is strictly one-way: nothing in engine/sim may
# include anything from here (DESIGN.md 7.2).

add_library(footie_render STATIC
    src/renderer.cpp
    src/typography.cpp
    src/menu.cpp
    src/particles.cpp
    src/setup_screen.cpp
    src/lobby_screen.cpp
    src/input_devices.cpp
    src/gc_adapter.cpp
)

target_include_directories(footie_render PUBLIC include)

# dl, for opening libusb by name at runtime. The GameCube adapter is optional
# hardware and libusb is not linked: a machine without it runs the game unchanged
# rather than refusing to start over a controller nobody has plugged in.
if(UNIX AND NOT APPLE)
    target_link_libraries(footie_render PRIVATE ${CMAKE_DL_LIBS})
endif()

# footie_net appears here for the lobby, which draws what the session knows about
# its peers. The dependency points the safe way — net knows nothing about render —
# and the lobby takes the session's plain view structs rather than the session, so
# it stays testable without a transport.
target_link_libraries(footie_render
    PUBLIC  footie_sim footie_anim footie_net raylib
    PRIVATE footie_common_flags
)

add_library(footie::render ALIAS footie_render)
