add_executable(footie_game main.cpp)

target_link_libraries(footie_game
    PRIVATE footie_render footie_audio footie_script footie_net footie_common_flags
)

# Development builds read tuning, mods and assets straight from the source tree,
# so an edit is live in the running game — that loop is most of how this thing
# gets tuned.
#
# A packaged build must not. Baking an absolute path from the build machine into
# a binary somebody else runs is at best useless and at worst quietly wrong: it is
# tried first, so a developer's own copy would shadow the content shipped beside
# the executable, and the game would look perfectly fine on the one machine where
# it proves nothing. FOOTIE_PORTABLE leaves the compiled-in paths empty and lets
# the search start where a shipped build should start — next to the binary.
if(FOOTIE_PORTABLE)
    target_compile_definitions(footie_game
        PRIVATE FOOTIE_TUNING_DIR=""
        PRIVATE FOOTIE_MODS_DIR=""
        PRIVATE FOOTIE_ASSETS_DIR=""
    )
else()
    target_compile_definitions(footie_game
        PRIVATE FOOTIE_TUNING_DIR="${CMAKE_SOURCE_DIR}/tuning"
        PRIVATE FOOTIE_MODS_DIR="${CMAKE_SOURCE_DIR}/mods"
        PRIVATE FOOTIE_ASSETS_DIR="${CMAKE_SOURCE_DIR}/assets"
    )
endif()

target_compile_definitions(footie_game PRIVATE FOOTIE_BUILD_ID="${FOOTIE_BUILD_ID}")

set_target_properties(footie_game PROPERTIES OUTPUT_NAME footie)
