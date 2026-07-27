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
    src/input_devices.cpp
)

target_include_directories(footie_render PUBLIC include)

target_link_libraries(footie_render
    PUBLIC  footie_sim footie_anim raylib
    PRIVATE footie_common_flags
)

add_library(footie::render ALIAS footie_render)
