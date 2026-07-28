// The session layer, over a virtual network (DESIGN.md 3.7, 7.4).
//
// The rollback tests next door drive the driver directly. These drive the *real*
// session code — handshake, slot assignment, redundant input packets, the desync
// tripwire, disconnect handling — over an in-memory transport with latency, jitter,
// reordering and loss. Nothing here opens a socket, and nothing here is a mock: the
// bytes are the bytes that would go on the wire.

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <memory>

#include "footie/core/rng.h"
#include "footie/net/loopback_transport.h"
#include "footie/net/session.h"
#include "footie/sim/scenario.h"

using namespace fb;

namespace {

InputFrame scriptedInput(int slot, Tick tick) {
    Pcg32 rng(static_cast<std::uint64_t>(slot) * 104729u + tick / 9u);
    InputFrame frame;
    frame.move = Vec2{rng.rangeFloat(-1.0f, 1.0f), rng.rangeFloat(-1.0f, 1.0f)};
    if (lengthSq(frame.move) > 1.0f) frame.move = normalized(frame.move);
    if (rng.chance(0.12f)) frame.held |= bit(Button::Sprint);
    if (rng.chance(0.05f)) frame.held |= bit(Button::Pass);
    if (rng.chance(0.03f)) frame.held |= bit(Button::Shoot);
    if (rng.chance(0.02f)) frame.held |= bit(Button::Tackle);
    if (rng.chance(0.02f)) frame.held |= bit(Button::Slide);
    return frame;
}

SessionIdentity identityFor(const char* name) {
    SessionIdentity identity;
    identity.buildId = 0xB011DULL;
    identity.contentHash = 0xC0117E27ULL;
    identity.tuningHash = 0x7115U;
    identity.displayName = name;
    identity.localPlayers = 1;
    return identity;
}

SessionMatch matchSettings() {
    SessionMatch match;
    match.seed = 0xC0FFEE;
    match.aiDifficulty = 2;
    match.halfLengthTicks = 10800;
    return match;
}

SessionConfig configFor() {
    SessionConfig config;
    config.rollback.inputDelayTicks = 2;
    config.rollback.maxRollbackTicks = 8;
    config.rollback.historyTicks = 24;
    config.hashIntervalTicks = 60;
    config.hashLagTicks = 16;
    return config;
}

// One machine: its transport endpoint, its session, and the world it plays in.
struct Machine {
    LoopbackTransport* transport = nullptr;
    Session session;
    std::unique_ptr<Simulation> sim;

    void startMatch() {
        sim = std::make_unique<Simulation>(session.match().seed);
        spawnMatchScene(sim->world(), 2);
        session.beginMatch(*sim);
    }

    // Feeds this machine's own player and steps the network forward one tick.
    TickOutcome play(Tick tick) {
        std::array<InputFrame, 1> local{scriptedInput(session.firstSlot(), tick)};
        const TickOutcome outcome = session.advance(local);
        sim->world().bus.clearFrameEvents();
        return outcome;
    }
};

// Brings a two-peer session all the way up: connect, handshake, agree, spawn.
struct TwoPeerSession {
    LoopbackNetwork network;
    Machine host;
    Machine guest;

    explicit TwoPeerSession(const LinkQuality& quality = {}) {
        network.setQuality(quality);
        host.transport = &network.addEndpoint();
        guest.transport = &network.addEndpoint();
    }

    void bringUp() {
        REQUIRE(host.session.host(*host.transport, 7777, identityFor("host"), matchSettings(),
                                  configFor()));
        REQUIRE(guest.session.join(*guest.transport, "127.0.0.1", 7777, identityFor("guest"),
                                   configFor()));
        network.connect(0, 1);

        // The handshake is two reliable messages over a laggy link, so it takes a
        // few frames — which is the point of pumping it rather than assuming it.
        for (int i = 0; i < 60 && guest.session.state() != SessionState::Lobby; ++i) {
            host.session.pump();
            guest.session.pump();
            network.advance();
        }
    }
};

}  // namespace

TEST_CASE("a joiner is told who it is and what match it is joining") {
    TwoPeerSession session;
    session.bringUp();

    CHECK(session.guest.session.state() == SessionState::Lobby);
    CHECK(session.guest.session.localIndex() == 1);
    CHECK(session.guest.session.firstSlot() == 1);   // the host took slot 0
    CHECK(session.guest.session.match().seed == matchSettings().seed);
    CHECK(session.guest.session.match().aiDifficulty == matchSettings().aiDifficulty);

    // Bookkeeping only, but somebody has to do it, and it must be the same somebody
    // on both machines.
    CHECK(session.host.session.isArbiter());
    CHECK_FALSE(session.guest.session.isArbiter());
}

TEST_CASE("a peer with different mods is refused, and told why") {
    LoopbackNetwork network;
    Machine host;
    Machine guest;
    host.transport = &network.addEndpoint();
    guest.transport = &network.addEndpoint();

    SessionIdentity theirs = identityFor("guest");
    theirs.contentHash ^= 0xBADC0DEULL;   // one different mod is enough

    REQUIRE(host.session.host(*host.transport, 7777, identityFor("host"), matchSettings(),
                              configFor()));
    REQUIRE(guest.session.join(*guest.transport, "127.0.0.1", 7777, theirs, configFor()));
    network.connect(0, 1);

    for (int i = 0; i < 60 && guest.session.state() != SessionState::Failed; ++i) {
        host.session.pump();
        guest.session.pump();
        network.advance();
    }

    CHECK(guest.session.state() == SessionState::Failed);
    // Refusing is easy; refusing legibly is the part worth testing. A player who
    // sees "desynced" learns nothing they can act on.
    CHECK(guest.session.failureText().find("mods") != std::string::npos);
}

TEST_CASE("two peers play a minute of football over a bad link") {
    TwoPeerSession session(LinkQuality{/*latency=*/5, /*jitter=*/4, /*loss=*/0.03f});
    session.bringUp();
    REQUIRE(session.guest.session.state() == SessionState::Lobby);

    session.host.startMatch();
    session.guest.startMatch();

    constexpr int kSteps = 3600;   // one minute
    int hostStalls = 0;
    int guestStalls = 0;
    for (int step = 0; step < kSteps; ++step) {
        session.host.session.pump();
        session.guest.session.pump();

        // Stalls only. A tick given back to stay level with the other machine is
        // the pacing working, and counting it here would be measuring health as
        // sickness.
        if (session.host.play(session.host.sim->currentTick()) == TickOutcome::Stalled) {
            ++hostStalls;
        }
        if (session.guest.play(session.guest.sim->currentTick()) == TickOutcome::Stalled) {
            ++guestStalls;
        }

        session.network.advance();
    }

    // The desync tripwire runs itself: the peers have been exchanging state hashes
    // every 60 ticks for the whole match, and either of them noticing would have
    // ended the session.
    CHECK(session.host.session.state() == SessionState::Playing);
    CHECK(session.guest.session.state() == SessionState::Playing);
    CHECK_FALSE(session.host.session.desync().detected);
    CHECK_FALSE(session.guest.session.desync().detected);

    // And they really did play the same match, checked directly rather than only
    // through the hashes they sent each other.
    CAPTURE(session.host.sim->currentTick());
    CAPTURE(session.guest.sim->currentTick());
    CAPTURE(session.host.session.clock().ticksGivenBack);
    CAPTURE(session.guest.session.clock().ticksGivenBack);
    const Tick settled = std::min(session.host.sim->currentTick(),
                                  session.guest.sim->currentTick()) - 20;
    std::uint64_t hostHash = 0;
    std::uint64_t guestHash = 0;
    REQUIRE(session.host.session.driver()->snapshotHash(settled, hostHash));
    REQUIRE(session.guest.session.driver()->snapshotHash(settled, guestHash));
    CHECK(hostHash == guestHash);

    CHECK(session.host.session.driver()->stats().rollbacks > 0);
    CHECK(session.network.dropped() > 0);
    CHECK(hostStalls < kSteps / 20);
    CHECK(guestStalls < kSteps / 20);

    // And the clocks stayed together without either peer sprinting into the
    // rollback window: the skew measure has the flight time cancelled out of it, so
    // two peers stepping in lockstep should read close to zero and hand back
    // almost nothing.
    CAPTURE(session.host.session.clock().frameAdvantage);
    CHECK(std::abs(session.host.session.clock().frameAdvantage) <= 2);
    CHECK(session.host.session.clock().ticksGivenBack < kSteps / 10);
}

TEST_CASE("the tripwire catches a peer that is playing a different match") {
    // The guest starts its world from a different seed. That stands in for the whole
    // class of bug this exists to catch — a mod, a system or a physics engine that is
    // not as deterministic as it claims — and it is the honest way to inject one:
    // reaching into a live world and nudging it does nothing, because the very next
    // rollback restores a snapshot taken before the nudge and quietly undoes it.
    TwoPeerSession session;
    session.bringUp();
    session.host.startMatch();

    session.guest.sim = std::make_unique<Simulation>(session.guest.session.match().seed ^ 1u);
    spawnMatchScene(session.guest.sim->world(), 2);
    session.guest.session.beginMatch(*session.guest.sim);

    // Hashes go out every 60 ticks, so play until a couple have crossed.
    for (int step = 0; step < 200; ++step) {
        session.host.session.pump();
        session.guest.session.pump();
        session.host.play(session.host.sim->currentTick());
        session.guest.play(session.guest.sim->currentTick());
        session.network.advance();
    }

    const bool caught = session.host.session.desync().detected ||
                        session.guest.session.desync().detected;
    REQUIRE(caught);

    // Stopping is the point. Two people playing two different matches and neither
    // being told is strictly worse than being told the session is over.
    const bool ended = session.host.session.state() == SessionState::Failed ||
                       session.guest.session.state() == SessionState::Failed;
    CHECK(ended);
}

TEST_CASE("a disconnected player's characters are handed to the AI on an agreed tick") {
    TwoPeerSession session(LinkQuality{/*latency=*/3, /*jitter=*/2, /*loss=*/0.0f});
    session.bringUp();
    session.host.startMatch();
    session.guest.startMatch();

    for (int step = 0; step < 120; ++step) {
        session.host.session.pump();
        session.guest.session.pump();
        session.host.play(session.host.sim->currentTick());
        session.guest.play(session.guest.sim->currentTick());
        session.network.advance();
    }

    // The guest's connection dies. The host is the arbiter, so it decides the tick.
    session.guest.transport->disconnect(0);

    const Tick beforeTakeover = session.host.sim->currentTick();
    for (int step = 0; step < 240; ++step) {
        session.host.session.pump();
        session.host.play(session.host.sim->currentTick());
        session.network.advance();
    }

    // The takeover tick is the one after the last input that really arrived — which
    // can be slightly ahead of the arbiter's own tick, because input is submitted
    // two ticks in advance. What matters is that it is anchored to the last real
    // frame rather than to some far-off future.
    const Tick takeover = session.host.session.driver()->aiTakeoverTick(1);
    CHECK(takeover < std::numeric_limits<Tick>::max());
    CHECK(takeover <= beforeTakeover + 8);

    // The match keeps running rather than stalling on input that is never coming,
    // and the abandoned slot is no longer anybody's.
    CHECK(session.host.sim->currentTick() > beforeTakeover + 200);
    CHECK(session.host.session.state() == SessionState::Playing);

    bool stillHuman = false;
    for (auto [entity, human] : session.host.sim->world().registry.view<CHumanControlled>().each()) {
        if (human.slot == 1) stillHuman = true;
    }
    CHECK_FALSE(stillHuman);
}

TEST_CASE("a peer whose clock runs fast gives ticks back instead of sprinting") {
    // Two machines never tick at exactly the same rate. Here the host runs an extra
    // tick every eighth frame — about 12% fast, which is far worse than a real pair
    // of machines but makes the mechanism visible in a short test.
    //
    // What should happen is that the host notices it is ahead and holds back, so the
    // two stay together. What used to happen is that it ran until it hit the edge of
    // the rollback window and hard-stalled there, repeatedly, which is the hitching
    // that frame-advantage exchange exists to remove.
    TwoPeerSession session(LinkQuality{/*latency=*/5, /*jitter=*/2, /*loss=*/0.0f});
    session.bringUp();
    session.host.startMatch();
    session.guest.startMatch();

    int hostStalls = 0;
    for (int step = 0; step < 1800; ++step) {
        session.host.session.pump();
        session.guest.session.pump();

        if (session.host.play(session.host.sim->currentTick()) == TickOutcome::Stalled) {
            ++hostStalls;
        }
        if (step % 8 == 0) {
            if (session.host.play(session.host.sim->currentTick()) == TickOutcome::Stalled) {
                ++hostStalls;
            }
        }
        session.guest.play(session.guest.sim->currentTick());
        session.network.advance();
    }

    // The fast peer held itself back...
    CHECK(session.host.session.clock().ticksGivenBack > 0);

    // ...and the two are still playing the same match, close together, without the
    // host having spent the session stalled at the window edge.
    const int gap = std::abs(static_cast<int>(session.host.sim->currentTick()) -
                             static_cast<int>(session.guest.sim->currentTick()));
    CAPTURE(gap);
    CAPTURE(hostStalls);
    CHECK(gap <= 12);
    CHECK(hostStalls < 300);
    CHECK_FALSE(session.host.session.desync().detected);
    CHECK(session.host.session.state() == SessionState::Playing);
}
