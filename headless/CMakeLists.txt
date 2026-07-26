# The headless simulation runner.
#
# Links core + sim only. Its existence in the default build is the mechanical
# enforcement of the layering rule in DESIGN.md 7.2.

add_executable(footie_headless main.cpp)

target_link_libraries(footie_headless
    PRIVATE footie_sim footie_common_flags
)

set_target_properties(footie_headless PROPERTIES OUTPUT_NAME footie-headless)
