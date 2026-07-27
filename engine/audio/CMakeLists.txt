# engine/audio — sound, entirely presentation-side (DESIGN.md 5.2).
#
# Links raylib, so like engine/render it is excluded from the headless build. The
# simulation never reads anything from here: a missing device or a dropped stinger
# cannot change a match, which is what makes silence a survivable state rather than
# a divergence.

add_library(footie_audio STATIC
    src/audio.cpp
)

target_include_directories(footie_audio PUBLIC include)

target_link_libraries(footie_audio
    PUBLIC  footie_sim footie_core
    PRIVATE raylib
    PRIVATE footie_common_flags
)

add_library(footie::audio ALIAS footie_audio)
