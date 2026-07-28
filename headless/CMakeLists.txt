# The headless simulation runner.
#
# Links core + sim only. Its existence in the default build is the mechanical
# enforcement of the layering rule in DESIGN.md 7.2.

add_executable(footie_headless main.cpp match_stats.cpp)
target_include_directories(footie_headless PRIVATE include)

target_link_libraries(footie_headless
    PRIVATE footie_sim footie_script footie_common_flags
)

set_target_properties(footie_headless PROPERTIES OUTPUT_NAME footie-headless)

target_compile_definitions(footie_headless PRIVATE FOOTIE_TUNING_DIR="${CMAKE_SOURCE_DIR}/tuning")

target_compile_definitions(footie_headless PRIVATE FOOTIE_MODS_DIR="${CMAKE_SOURCE_DIR}/mods")
