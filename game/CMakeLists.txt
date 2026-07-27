add_executable(footie_game main.cpp)

target_link_libraries(footie_game
    PRIVATE footie_render footie_audio footie_script footie_net footie_common_flags
)

# Development builds read tuning straight from the source tree so edits are
# live. A packaged build will point this at the installed content directory.
target_compile_definitions(footie_game
    PRIVATE FOOTIE_TUNING_DIR="${CMAKE_SOURCE_DIR}/tuning"
    PRIVATE FOOTIE_MODS_DIR="${CMAKE_SOURCE_DIR}/mods"
    PRIVATE FOOTIE_ASSETS_DIR="${CMAKE_SOURCE_DIR}/assets"
)

set_target_properties(footie_game PROPERTIES OUTPUT_NAME footie)
