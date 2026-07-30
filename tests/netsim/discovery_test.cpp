// LAN discovery (DESIGN.md 3.7, Phase 8).
//
// Two layers, tested separately. The wire format is pure functions, hammered the
// way the session protocol is — truncated at every length, fed junk, never
// trusted about its own sizes — because these datagrams arrive from anything on
// the local network that feels like sending one. The sockets are real UDP over
// loopback: one round trip, the list updating rather than duplicating, and a
// host that stops answering falling off the list.

#include <doctest/doctest.h>

#include <cstring>

#include "footie/core/rng.h"
#include "footie/net/discovery.h"

using namespace fb;

namespace {

DiscoveryInfo hostInfo() {
    DiscoveryInfo info;
    info.gamePort = 7777;
    info.name = "wesley's match";
    info.buildLabel = "c1fc1f9";
    info.contentHash = 0xFEEDFACECAFEBEEFULL;
    return info;
}

// A port up in the registered range, so a test machine running a real game (or
// another copy of this test binary) does not collide with it.
constexpr std::uint16_t kTestPort = 47761;

}  // namespace

TEST_CASE("a discovery reply round trips exactly") {
    std::uint8_t bytes[192];
    const std::size_t length = encodeDiscoveryReply(hostInfo(), bytes, sizeof(bytes));
    REQUIRE(length > 0);

    DiscoveredHost got;
    REQUIRE(decodeDiscoveryReply(bytes, length, got));
    CHECK(got.gamePort == 7777);
    CHECK(got.name == "wesley's match");
    CHECK(got.buildLabel == "c1fc1f9");
    CHECK(got.contentHash == 0xFEEDFACECAFEBEEFULL);

    // The probe is its own kind and must not decode as a reply, nor vice versa.
    std::uint8_t probe[16];
    const std::size_t probeLength = encodeDiscoveryProbe(probe, sizeof(probe));
    REQUIRE(probeLength > 0);
    CHECK(isDiscoveryProbe(probe, probeLength));
    CHECK_FALSE(isDiscoveryProbe(bytes, length));
    DiscoveredHost notAHost;
    CHECK_FALSE(decodeDiscoveryReply(probe, probeLength, notAHost));
}

TEST_CASE("names longer than the wire allows are truncated, not trusted") {
    DiscoveryInfo info = hostInfo();
    info.name.assign(200, 'n');
    info.buildLabel.assign(200, 'b');

    std::uint8_t bytes[192];
    const std::size_t length = encodeDiscoveryReply(info, bytes, sizeof(bytes));
    REQUIRE(length > 0);

    DiscoveredHost got;
    REQUIRE(decodeDiscoveryReply(bytes, length, got));
    CHECK(got.name.size() == 31);
    CHECK(got.buildLabel.size() == 63);

    // And a buffer too small for even the truncated form is refused outright.
    std::uint8_t tiny[8];
    CHECK(encodeDiscoveryReply(info, tiny, sizeof(tiny)) == 0);
}

TEST_CASE("truncation at every length is refused rather than survived") {
    std::uint8_t bytes[192];
    const std::size_t length = encodeDiscoveryReply(hostInfo(), bytes, sizeof(bytes));
    REQUIRE(length > 0);

    for (std::size_t cut = 0; cut < length; ++cut) {
        DiscoveredHost got;
        CAPTURE(cut);
        CHECK_FALSE(decodeDiscoveryReply(bytes, cut, got));
    }

    // A version this build does not speak is silence, not a guess.
    std::uint8_t wrongVersion[192];
    std::memcpy(wrongVersion, bytes, length);
    wrongVersion[4] ^= 0xFF;
    DiscoveredHost got;
    CHECK_FALSE(decodeDiscoveryReply(wrongVersion, length, got));
    CHECK_FALSE(isDiscoveryProbe(wrongVersion, length));

    // A length byte inflated beyond what the packet holds is refused, not read.
    std::uint8_t lyingName[192];
    std::memcpy(lyingName, bytes, length);
    lyingName[17] = 255;   // the name length byte: 7 header + 2 port + 8 hash
    CHECK_FALSE(decodeDiscoveryReply(lyingName, length, got));
}

TEST_CASE("random bytes never decode as a host") {
    Pcg32 rng(0xD15C0);
    for (int attempt = 0; attempt < 5000; ++attempt) {
        std::uint8_t junk[96];
        const std::size_t length = static_cast<std::size_t>(rng.range(1, 96));
        for (std::size_t i = 0; i < length; ++i) {
            junk[i] = static_cast<std::uint8_t>(rng.range(0, 255));
        }
        DiscoveredHost got;
        // Random bytes must never pass: unlike the session protocol, the magic and
        // version make a coincidental parse impossible rather than merely unlikely.
        CHECK_FALSE(decodeDiscoveryReply(junk, length, got));
    }
}

TEST_CASE("a browser finds a responder over real sockets") {
    DiscoveryResponder responder;
    REQUIRE(responder.open(hostInfo(), kTestPort));

    DiscoveryBrowser browser;
    REQUIRE(browser.open(kTestPort));

    // Loopback rather than broadcast: broadcast on 127.0.0.1 is platform
    // weather, and what is under test is the exchange, not the routing.
    bool found = false;
    for (int i = 0; i < 200 && !found; ++i) {
        browser.probeAddress("127.0.0.1");
        responder.poll();
        browser.poll();
        found = !browser.hosts().empty();
    }
    REQUIRE(found);

    const DiscoveredHost& host = browser.hosts().front();
    CHECK(host.address == "127.0.0.1");
    CHECK(host.gamePort == 7777);
    CHECK(host.name == "wesley's match");
    CHECK(host.buildLabel == "c1fc1f9");
    CHECK(host.contentHash == 0xFEEDFACECAFEBEEFULL);

    // Hearing the same host again updates the entry rather than growing the list.
    for (int i = 0; i < 50; ++i) {
        browser.probeAddress("127.0.0.1");
        responder.poll();
        browser.poll();
    }
    CHECK(browser.hosts().size() == 1);

    // A host that stops answering falls off the list within a few probes. The
    // aging rides probe(), which also broadcasts — harmless here, nobody listens.
    responder.close();
    for (int i = 0; i < 8; ++i) {
        browser.probe();
        browser.poll();
    }
    CHECK(browser.hosts().empty());
}
