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
)

target_include_directories(footie_core PUBLIC include)

target_link_libraries(footie_core
    PUBLIC  footie_determinism footie_xxhash
    PRIVATE footie_common_flags
)

add_library(footie::core ALIAS footie_core)
