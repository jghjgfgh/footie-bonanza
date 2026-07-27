# engine/anim — skeletal animation, presentation-side only (DESIGN.md 5.3).
#
# Links raylib and ozz, so like render and audio it is absent from the headless
# build. The simulation never reads a pose: characters are placed by the tick and
# animated a frame later from the snapshot, which is what keeps ozz entirely out of
# anything that has to be deterministic.

add_library(footie_anim STATIC
    src/skinned_model.cpp
)

target_include_directories(footie_anim PUBLIC include)

target_link_libraries(footie_anim
    PUBLIC  footie_core
    PRIVATE raylib ozz_animation ozz_base
    PRIVATE footie_common_flags
)

add_library(footie::anim ALIAS footie_anim)
