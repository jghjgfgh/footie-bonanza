// The one file that touches a socket (DESIGN.md 3.7).
//
// Everything else in the netcode is tested against a virtual clock, which is what
// makes a desync reproducible. That leaves exactly one thing untested by all of it:
// whether the ENet backend really does deliver what the interface promises. This is
// the seam between the two, and it is small on purpose.
//
// It binds a real loopback port, so it skips rather than fails when it cannot —
// a sandbox with no loopback networking is a reason to learn nothing here, not a
// reason to fail a build.

#include <doctest/doctest.h>

#include <chrono>
#include <thread>
#include <vector>

#include "footie/net/enet_transport.h"
#include "footie/net/protocol.h"

using namespace fb;

namespace {

// Pumps both ends for a while, collecting what arrives. Real sockets need real
// time, but a handshake over loopback is a millisecond affair, so this is a
// hundredth of a second of patience rather than a sleep of hope.
void pumpBoth(EnetTransport& a, EnetTransport& b, std::vector<NetEvent>& aOut,
              std::vector<NetEvent>& bOut, int rounds = 100) {
    for (int i = 0; i < rounds; ++i) {
        a.poll(aOut);
        b.poll(bOut);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

}  // namespace

TEST_CASE("the ENet backend connects, delivers and disconnects") {
    EnetTransport server;
    std::uint16_t port = 0;
    for (std::uint16_t candidate = 47800; candidate < 47820; ++candidate) {
        if (server.listen(candidate, 4)) {
            port = candidate;
            break;
        }
    }
    if (port == 0) {
        WARN("no loopback port available — skipping the real-socket test");
        return;
    }

    EnetTransport client;
    REQUIRE(client.connect("127.0.0.1", port));

    std::vector<NetEvent> serverEvents;
    std::vector<NetEvent> clientEvents;
    pumpBoth(server, client, serverEvents, clientEvents);

    // Both ends learn about the connection, each in its own numbering.
    REQUIRE_FALSE(clientEvents.empty());
    CHECK(clientEvents.front().kind == NetEvent::Kind::Connected);
    REQUIRE_FALSE(serverEvents.empty());
    CHECK(serverEvents.front().kind == NetEvent::Kind::Connected);
    const PeerHandle clientPeer = clientEvents.front().peer;
    const PeerHandle serverPeer = serverEvents.front().peer;

    // A real message, encoded by the real codec, over the reliable channel.
    HelloMessage hello;
    hello.buildId = 0xABCDEF;
    hello.displayName = "over a socket";
    std::vector<std::uint8_t> bytes;
    encodeHello(hello, bytes);
    client.send(clientPeer, bytes, Channel::Control);

    serverEvents.clear();
    clientEvents.clear();
    pumpBoth(server, client, serverEvents, clientEvents);

    bool received = false;
    for (const NetEvent& event : serverEvents) {
        if (event.kind != NetEvent::Kind::Message) continue;
        HelloMessage got;
        REQUIRE(decodeHello(event.payload, got));
        CHECK(got.buildId == hello.buildId);
        CHECK(got.displayName == hello.displayName);
        CHECK(event.channel == Channel::Control);
        received = true;
    }
    CHECK(received);

    // Unreliable traffic goes through the same seam and comes out the other
    // channel, which is what the session relies on to tell inputs from control.
    InputsMessage inputs;
    inputs.slot = 1;
    inputs.baseTick = 42;
    inputs.frames.resize(4);
    encodeInputs(inputs, bytes);
    client.send(clientPeer, bytes, Channel::Input);

    serverEvents.clear();
    clientEvents.clear();
    pumpBoth(server, client, serverEvents, clientEvents);

    bool gotInputs = false;
    for (const NetEvent& event : serverEvents) {
        if (event.kind != NetEvent::Kind::Message) continue;
        InputsMessage got;
        if (!decodeInputs(event.payload, got)) continue;
        CHECK(event.channel == Channel::Input);
        CHECK(got.baseTick == inputs.baseTick);
        CHECK(got.frames.size() == inputs.frames.size());
        gotInputs = true;
    }
    CHECK(gotInputs);

    // And a disconnect is reported rather than silently leaving a dead handle,
    // because that report is what starts the AI takeover.
    server.disconnect(serverPeer);
    serverEvents.clear();
    clientEvents.clear();
    pumpBoth(server, client, serverEvents, clientEvents);

    bool sawDisconnect = false;
    for (const NetEvent& event : clientEvents) {
        if (event.kind == NetEvent::Kind::Disconnected) sawDisconnect = true;
    }
    CHECK(sawDisconnect);
}
