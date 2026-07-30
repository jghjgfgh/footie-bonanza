// The lobby's arrangement (DESIGN.md 3.7, Phase 8).
//
// The drawing is a matter of taste and needs eyes on it; what can be pinned down
// here is the part that would mislead somebody if it went wrong — whose card is
// whose, whether the other machine's mods actually appear, and what "the content
// matches" is allowed to mean.

#include <doctest/doctest.h>

#include "footie/render/lobby_screen.h"

using namespace fb;

namespace {

SessionIdentity localIdentity() {
    SessionIdentity identity;
    identity.buildLabel = "c1fc1f9";
    identity.displayName = "wesley";
    identity.content = {{"base-items", "1.0.0", 0xAAAA}, {"base-roster", "1.0.0", 0xBBBB}};
    return identity;
}

SessionPeerView remotePeer() {
    SessionPeerView peer;
    peer.index = 1;
    peer.name = "guest";
    peer.buildLabel = "c1fc1f9";
    peer.content = {{"base-items", "1.0.0", 0xAAAA}, {"base-roster", "1.0.0", 0xBBBB}};
    peer.connected = true;
    peer.ready = true;
    peer.roundTripMs = 34;
    return peer;
}

}  // namespace

TEST_CASE("the local machine is always the first card") {
    const std::vector<LobbySide> sides = lobbySides(localIdentity(), {remotePeer()});

    REQUIRE(sides.size() == 2);
    CHECK(sides[0].local);
    CHECK(sides[0].name == "wesley");
    CHECK(sides[0].ready);           // this machine always knows its own content
    CHECK(sides[0].roundTripMs == -1);

    CHECK_FALSE(sides[1].local);
    CHECK(sides[1].name == "guest");
    CHECK(sides[1].roundTripMs == 34);
}

TEST_CASE("the other machine's mods are what appears on its card") {
    // The fact the lobby exists to show. Before it, this data crossed the wire,
    // decided the handshake, and was displayed nowhere.
    std::vector<SessionPeerView> peers{remotePeer()};
    peers[0].content = {{"crazy-bombs", "1.2.0", 0xDDDD}};

    const std::vector<LobbySide> sides = lobbySides(localIdentity(), peers);
    REQUIRE(sides[1].content.size() == 1);
    CHECK(sides[1].content[0].id == "crazy-bombs");
    CHECK(sides[1].content[0].version == "1.2.0");
}

TEST_CASE("agreement means the same mods, not the same order") {
    SessionPeerView peer = remotePeer();
    std::vector<LobbySide> sides = lobbySides(localIdentity(), {peer});
    CHECK(lobbyAgrees(sides));

    // Same list, opposite order: still agreement. Load order matters to the
    // simulation and the handshake hashes it; the lobby compares lists.
    peer.content = {{"base-roster", "1.0.0", 0xBBBB}, {"base-items", "1.0.0", 0xAAAA}};
    CHECK(lobbyAgrees(lobbySides(localIdentity(), {peer})));

    // A different script hash is disagreement, even with the id and version equal.
    peer.content = {{"base-items", "1.0.0", 0x9999}, {"base-roster", "1.0.0", 0xBBBB}};
    CHECK_FALSE(lobbyAgrees(lobbySides(localIdentity(), {peer})));

    // A machine mid-handshake has not answered yet, and an empty answer is not a
    // disagreement — the parity line waits for it instead.
    peer.content.clear();
    peer.ready = false;
    CHECK(lobbyAgrees(lobbySides(localIdentity(), {peer})));
}
