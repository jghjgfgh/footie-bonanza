# engine/net — online play (DESIGN.md 3.7).
#
# Links the simulation and nothing presentational, for the same reason the headless
# runner does: the netcode is exercised by an in-process harness with no window, no
# GL and no real sockets, and the moment it needs a renderer that stops being true.
#
# ENet reaches exactly two translation units — enet_transport.cpp and
# discovery.cpp, which share one init refcount (enet_shared.h) — and is linked
# PRIVATE so nothing above the transport interface can accidentally start including
# <enet/enet.h>. Rollback was built and tested against a virtual clock long before a
# packet existed, which is why a desync found now is a transport bug rather than a
# rollback one.

add_library(footie_net STATIC
    src/input_ring.cpp
    src/rollback_driver.cpp
    src/protocol.cpp
    src/loopback_transport.cpp
    src/session.cpp
    src/enet_transport.cpp
    src/discovery.cpp
)

target_include_directories(footie_net PUBLIC include)

target_link_libraries(footie_net
    PUBLIC  footie_sim footie_core
    PRIVATE footie_common_flags footie::enet
)

add_library(footie::net ALIAS footie_net)
