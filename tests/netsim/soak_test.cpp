// The disconnect/rejoin soak (DESIGN.md 7.4, Phase 8).
//
// Every netcode bug in this project so far has had the same shape: somebody stops
// producing input and everybody waits for them, forever. Seven of those were found
// by hand, over Docker, one round trip at a time — which is a slow way to find a
// class of bug that a machine can hunt while nobody is watching.
//
// So this is the machine doing it. A long session over a bad link, with players
// dropping out and coming back on a schedule, and three properties asserted the
// whole way through:
//
//   - the match never stops. Not "rarely stops": a single stall that never ends is
//     the failure, and the longest run of frames without a tick is what catches it.
//   - nobody desyncs.
//   - a peer that comes back ends up in the same match as everyone else.
//
// Deterministic: the schedule, the inputs and the link all come from seeds, so a
// failure is a failure every time and not a story about one unlucky afternoon.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <memory>
#include <string>

#include "footie/core/rng.h"
#include "footie/net/loopback_transport.h"
#include "footie/net/session.h"
#include "footie/sim/scenario.h"

using namespace fb;

namespace {

InputFrame soakInput(int slot, Tick tick) {
    Pcg32 rng(static_cast<std::uint64_t>(slot) * 7919u + tick / 7u);
    InputFrame frame;
    frame.move = Vec2{rng.rangeFloat(-1.0f, 1.0f), rng.rangeFloat(-1.0f, 1.0f)};
    if (lengthSq(frame.move) > 1.0f) frame.move = normalized(frame.move);
    if (rng.chance(0.15f)) frame.held |= bit(Button::Sprint);
    if (rng.chance(0.06f)) frame.held |= bit(Button::Pass);
    if (rng.chance(0.04f)) frame.held |= bit(Button::Shoot);
    if (rng.chance(0.03f)) frame.held |= bit(Button::Tackle);
    return frame;
}

SessionIdentity soakIdentity(const char* name) {
    SessionIdentity identity;
    identity.buildId = 0xB011DULL;
    identity.buildLabel = "soak";
    identity.contentHash = 0xC0117E27ULL;
    identity.tuningHash = 0x7115U;
    identity.displayName = name;
    identity.localPlayers = 1;
    return identity;
}

SessionConfig soakConfig() {
    SessionConfig config;
    config.rollback.inputDelayTicks = 2;
    config.rollback.maxRollbackTicks = 8;
    config.rollback.historyTicks = 24;
    config.hashIntervalTicks = 60;
    config.hashLagTicks = 16;
    return config;
}

// One machine in the soak. Unlike the fixed pair in the other tests, these come and
// go: a player who reconnects is a new object, as a relaunched client would be.
struct Peer {
    LoopbackTransport* transport = nullptr;
    std::unique_ptr<Session> session = std::make_unique<Session>();
    std::unique_ptr<Simulation> sim;
    bool matchStarted = false;

    void startMatch() {
        sim = std::make_unique<Simulation>(session->match().seed);
        spawnMatchScene(sim->world(), 2);
        session->beginMatch(*sim);
        matchStarted = true;
    }

    TickOutcome play() {
        if (!matchStarted) return TickOutcome::Paced;
        std::array<InputFrame, 1> local{soakInput(session->firstSlot(), sim->currentTick())};
        const TickOutcome outcome = session->advance(local);
        sim->world().bus.clearFrameEvents();
        return outcome;
    }
};

}  // namespace

namespace {

struct SoakPlan {
    const char* name;
    std::uint64_t seed;
    LinkQuality link;
    int meanStay;      // frames a guest stays before dropping out
    int meanAway;
};

void runSoak(const SoakPlan& plan) {
    constexpr int kSteps = 11000;

    LoopbackNetwork network;
    network.setQuality(plan.link);

    Peer host;
    host.transport = &network.addEndpoint();
    REQUIRE(host.session->host(*host.transport, 7777, soakIdentity("host"), SessionMatch{},
                               soakConfig()));

    std::unique_ptr<Peer> guest;
    int guestEndpoint = -1;

    // The schedule: how long a guest stays, and how long it is away.
    Pcg32 schedule(plan.seed);
    int nextEvent = 40;
    int joins = 0;
    int departures = 0;

    // What the soak is actually measuring.
    Tick lastHostTick = 0;
    int stalledFor = 0;
    int longestStall = 0;
    int desyncs = 0;

    for (int step = 0; step < kSteps; ++step) {
        host.session->pump();
        if (guest) guest->session->pump();

        // The host kicks off as soon as somebody has joined, and never again: from
        // then on it is a match in progress, and a returning player rejoins it
        // rather than being dealt a new slot.
        if (!host.matchStarted) {
            for (const SessionPeerView& peer : host.session->peers()) {
                if (peer.ready && peer.connected) {
                    host.startMatch();
                    break;
                }
            }
        }

        // A guest that has finished handshaking spawns its world. For a rejoin this
        // is where it discovers the match is already running and asks for it.
        if (guest && !guest->matchStarted && guest->session->state() == SessionState::Lobby) {
            guest->startMatch();
        }

        host.play();
        if (guest) guest->play();
        network.advance();

        if (host.session->desync().detected) ++desyncs;
        if (guest && guest->session->desync().detected) ++desyncs;

        // The property that matters most: the host's tick keeps moving. Everything
        // that has gone wrong in this netcode showed up here first, as a number that
        // stopped and never started again.
        if (host.matchStarted) {
            if (host.sim->currentTick() == lastHostTick) {
                ++stalledFor;
                longestStall = std::max(longestStall, stalledFor);
            } else {
                stalledFor = 0;
                lastHostTick = host.sim->currentTick();
            }
        }

        if (step < nextEvent) continue;

        if (guest) {
            // They drop out. Sometimes cleanly, sometimes the cable.
            if (schedule.chance(0.5f)) guest->session->leave();
            guest->transport->disconnect(0);
            guest.reset();
            ++departures;
            nextEvent = step + plan.meanAway / 2 + schedule.range(0, plan.meanAway);
        } else {
            guest = std::make_unique<Peer>();
            guest->transport = &network.addEndpoint();
            guestEndpoint = static_cast<int>(network.endpointCount()) - 1;
            REQUIRE(guest->session->join(*guest->transport, "127.0.0.1", 7777,
                                         soakIdentity("guest"), soakConfig()));
            network.connect(0, guestEndpoint);
            ++joins;
            nextEvent = step + plan.meanStay / 2 + schedule.range(0, plan.meanStay);
        }
    }

    // A soak that passes silently tells you nothing about whether it did anything,
    // so it says what happened either way.
    MESSAGE("soak " << std::string(plan.name) << ": " << joins << " joins, " << departures
                    << " departures, longest stall " << longestStall << " frames, reached tick "
                    << (host.sim ? host.sim->currentTick() : 0) << " of " << kSteps);
    CAPTURE(joins);
    CAPTURE(departures);
    CAPTURE(longestStall);

    // Somebody actually came and went several times, or the soak proved nothing.
    CHECK(joins >= 4);
    CHECK(departures >= 4);

    // No desync at any point.
    CHECK(desyncs == 0);
    CHECK(host.session->state() == SessionState::Playing);

    // The match never froze. A couple of seconds of waiting while a world is
    // transferred is expected; a stall measured in tens of seconds is the deadlock
    // this exists to catch.
    CHECK(longestStall < 300);

    // And it got somewhere: three minutes of stepping should be most of three
    // minutes of football, even with the interruptions.
    REQUIRE(host.sim != nullptr);
    CHECK(host.sim->currentTick() > kSteps * 3 / 4);
}

}  // namespace

TEST_CASE("a session survives players coming and going") {
    // Three schedules rather than one. A single seed exercises one arrangement of
    // arrivals and departures, and the interesting cases are the awkward ones — a
    // peer that drops out again while its world is still being transferred, or one
    // that returns before the arbiter has finished giving its slot away.
    runSoak({"steady", 0x50AC0DE, LinkQuality{5, 4, 0.03f}, /*stay=*/1000, /*away=*/600});
    runSoak({"churn", 0xC4055ED, LinkQuality{5, 4, 0.03f}, /*stay=*/220, /*away=*/160});
    runSoak({"bad link", 0xBAD11E, LinkQuality{9, 6, 0.10f}, /*stay=*/700, /*away=*/400});
}
