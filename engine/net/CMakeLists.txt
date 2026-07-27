# engine/net — online play (DESIGN.md 3.7).
#
# Links the simulation and nothing presentational, for the same reason the headless
# runner does: the netcode is exercised by an in-process harness with no window, no
# GL and no real sockets, and the moment it needs a renderer that stops being true.
#
# The transport is deliberately not in here yet. Rollback is testable — and is worth
# testing — long before a packet exists, and building it against a virtual clock
# first means a desync found later is a transport bug rather than a rollback one.

add_library(footie_net STATIC
    src/input_ring.cpp
    src/rollback_driver.cpp
)

target_include_directories(footie_net PUBLIC include)

target_link_libraries(footie_net
    PUBLIC  footie_sim footie_core
    PRIVATE footie_common_flags
)

add_library(footie::net ALIAS footie_net)
