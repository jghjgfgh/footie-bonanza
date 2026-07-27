# engine/script — the modding layer (DESIGN.md 6).
#
# Depends on the simulation, never the other way round: the tick reaches mods
# through the IModHost interface in engine/sim, and everything else a mod does
# arrives through the event bus. That direction is what keeps a build with no
# mods — and every determinism test — free of Lua entirely.
#
# Links no presentation dependency, for the same reason engine/sim does not: mods
# affect the simulation, so the headless build has to be able to run them.

add_library(footie_script STATIC
    src/lua_vm.cpp
    src/mod_manifest.cpp
    src/api_common.cpp
    src/mod_host.cpp
)

target_include_directories(footie_script PUBLIC include)

target_link_libraries(footie_script
    PUBLIC  footie_sim footie_core
    PRIVATE sol2::sol2
    PRIVATE footie_common_flags
)

add_library(footie::script ALIAS footie_script)
