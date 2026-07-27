# engine/core — no raylib, no Jolt, no Lua.
#
# Everything here is usable from the headless simulation, the tests and the
# client alike: timing, math, RNG, hashing, the event bus and the snapshot
# handoff types.

add_library(footie_core STATIC
    src/log.cpp
    src/event_catalog.cpp
    src/event_bus.cpp
    src/snapshot.cpp
    src/tuning.cpp
    src/det_math.cpp
    src/paths.cpp
)

target_include_directories(footie_core PUBLIC include)

# Lua is PRIVATE: it is an implementation detail of loading tuning tables, and
# nothing above core should be able to reach the interpreter through us. Phase 6
# gives the modding host its own, separately sandboxed states.
target_link_libraries(footie_core
    PUBLIC  footie_determinism footie_xxhash
    PRIVATE footie_common_flags footie_lua
)

add_library(footie::core ALIAS footie_core)
