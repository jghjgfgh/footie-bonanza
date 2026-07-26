add_executable(footie_game main.cpp)

target_link_libraries(footie_game
    PRIVATE footie_render footie_common_flags
)

set_target_properties(footie_game PROPERTIES OUTPUT_NAME footie)
