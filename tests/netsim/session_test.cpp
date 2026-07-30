// The session layer, over a virtual network (DESIGN.md 3.7, 7.4).
//
// The rollback tests next door drive the driver directly. These drive the *real*
// session code — handshake, slot assignment, redundant input packets, the desync
// tripwire, disconnect handling — over an in-memory transport with latency, jitter,
// reordering and loss. Nothing here opens a socket, and nothing here is a mock: the
// bytes are the bytes that would go on the wire.

#include <doctest/doctest.h>

#include <cstdio>
#include <fstream>
#include <sstream>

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
    identity.buildLabel = "sess-test";
    identity.contentHash = 0xC0117E27ULL;
    identity.tuningHash = 0x7115U;
    identity.displayName = name;
    identity.localPlayers = 1;
    identity.content = {{"base-items", "1.0.0", 0xA11ULL},
                        {"base-roster", "1.0.0", 0xB22ULL}};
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
    // Set before bringUp to change what both peers are configured with.
    SessionConfig config = configFor();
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
                                  config));
        REQUIRE(guest.session.join(*guest.transport, "127.0.0.1", 7777, identityFor("guest"),
                                   config));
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

TEST_CASE("each side can see what the other is running") {
    // The lobby draws this, so it has to actually arrive: the joiner's list crosses
    // in the Hello, the host's comes back in the Welcome. Before the Welcome
    // carried it, each machine knew only about itself, and the lobby would have
    // shown the joiner an empty card for the host it had just agreed with.
    TwoPeerSession session;
    session.bringUp();

    const SessionIdentity reference = identityFor("either");

    const std::vector<SessionPeerView> hostSees = session.host.session.peers();
    REQUIRE(hostSees.size() == 1);
    REQUIRE(hostSees[0].content.size() == reference.content.size());
    CHECK(hostSees[0].content[0].id == reference.content[0].id);
    CHECK(hostSees[0].content[0].sourceHash == reference.content[0].sourceHash);

    const std::vector<SessionPeerView> guestSees = session.guest.session.peers();
    REQUIRE(guestSees.size() == 1);
    CHECK(guestSees[0].buildLabel == "sess-test");
    REQUIRE(guestSees[0].content.size() == reference.content.size());
    CHECK(guestSees[0].content[1].id == reference.content[1].id);
    CHECK(guestSees[0].content[1].version == reference.content[1].version);
}

TEST_CASE("a peer with different mods is refused, and told why") {
    LoopbackNetwork network;
    Machine host;
    Machine guest;
    host.transport = &network.addEndpoint();
    guest.transport = &network.addEndpoint();

    SessionIdentity theirs = identityFor("guest");
    theirs.contentHash ^= 0xBADC0DEULL;   // one different mod is enough
    theirs.content.push_back({"crazy-bombs", "1.2.0", 0xC33ULL});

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
    // sees "desynced" learns nothing they can act on — and neither does one who is
    // handed two 64-bit hashes. The refusal has to name the mod.
    const std::string why = guest.session.failureText();
    CAPTURE(why);
    CHECK(why.find("crazy-bombs") != std::string::npos);
}

TEST_CASE("a missing mod is named as missing, not merely as a mismatch") {
    // The other direction, which is the common one in practice: the host is running
    // something the joiner never downloaded.
    LoopbackNetwork network;
    Machine host;
    Machine guest;
    host.transport = &network.addEndpoint();
    guest.transport = &network.addEndpoint();

    SessionIdentity hostIdentity = identityFor("host");
    hostIdentity.content.push_back({"base-hazards", "1.0.0", 0xD44ULL});
    hostIdentity.contentHash ^= 0xFEEDULL;

    REQUIRE(host.session.host(*host.transport, 7777, hostIdentity, matchSettings(), configFor()));
    REQUIRE(guest.session.join(*guest.transport, "127.0.0.1", 7777, identityFor("guest"),
                               configFor()));
    network.connect(0, 1);

    for (int i = 0; i < 60 && guest.session.state() != SessionState::Failed; ++i) {
        host.session.pump();
        guest.session.pump();
        network.advance();
    }

    REQUIRE(guest.session.state() == SessionState::Failed);
    const std::string why = guest.session.failureText();
    CAPTURE(why);
    CHECK(why.find("base-hazards") != std::string::npos);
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

    // The character is still tagged with the slot it belongs to, and marked as
    // being played by the AI. Keeping the tag is what makes the player's return
    // possible: they get their own character back rather than whichever one the
    // engine would have guessed.
    bool found = false;
    for (auto [entity, human] : session.host.sim->world().registry.view<CHumanControlled>().each()) {
        if (human.slot != 1) continue;
        found = true;
        CHECK(human.aiDriven);
    }
    CHECK(found);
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

TEST_CASE("a player who drops out can rejoin the match in progress") {
    // The cable-pull demo from the plan. The slot stalls, flips to AI, and when the
    // player comes back they are handed their own character again in the same match
    // — not a new one, and not a match that has been quietly running two versions of
    // itself in the meantime.
    LoopbackNetwork network;
    network.setQuality(LinkQuality{/*latency=*/3, /*jitter=*/2, /*loss=*/0.0f});

    Machine host;
    Machine guest;
    host.transport = &network.addEndpoint();
    guest.transport = &network.addEndpoint();

    REQUIRE(host.session.host(*host.transport, 7777, identityFor("host"), matchSettings(),
                              configFor()));
    REQUIRE(guest.session.join(*guest.transport, "127.0.0.1", 7777, identityFor("guest"),
                               configFor()));
    network.connect(0, 1);
    for (int i = 0; i < 60 && guest.session.state() != SessionState::Lobby; ++i) {
        host.session.pump();
        guest.session.pump();
        network.advance();
    }
    REQUIRE(guest.session.state() == SessionState::Lobby);

    host.startMatch();
    guest.startMatch();

    const auto step = [&](Machine& a, Machine* b) {
        a.session.pump();
        if (b != nullptr) b->session.pump();
        a.play(a.sim->currentTick());
        if (b != nullptr) b->play(b->sim->currentTick());
        network.advance();
    };

    for (int i = 0; i < 200; ++i) step(host, &guest);
    REQUIRE(host.session.state() == SessionState::Playing);

    // The guest's connection dies and the host carries the match alone.
    guest.transport->disconnect(0);
    for (int i = 0; i < 200; ++i) step(host, nullptr);

    const Tick takeover = host.session.driver()->aiTakeoverTick(1);
    REQUIRE(takeover < std::numeric_limits<Tick>::max());
    const Tick tickWhileAway = host.sim->currentTick();
    CHECK(tickWhileAway > 380);

    // They come back: a fresh session object, as a relaunched client would be.
    Machine returning;
    returning.transport = &network.addEndpoint();
    REQUIRE(returning.session.join(*returning.transport, "127.0.0.1", 7777,
                                   identityFor("guest"), configFor()));
    network.connect(0, 2);

    for (int i = 0; i < 90 && returning.session.state() != SessionState::Lobby; ++i) {
        host.session.pump();
        returning.session.pump();
        network.advance();
    }
    REQUIRE(returning.session.state() == SessionState::Lobby);

    // They spawn the same match from the same seed — the wrong moment, which is
    // what the world transfer is for.
    returning.startMatch();
    CHECK(returning.session.transfer() == TransferState::Receiving);

    for (int i = 0; i < 600; ++i) step(host, &returning);

    // They have the match: caught up, playing, and nowhere near the host's tick by
    // accident — they were four hundred ticks behind when they arrived.
    CHECK(returning.session.transfer() == TransferState::Idle);
    CHECK(returning.session.state() == SessionState::Playing);
    CHECK_FALSE(returning.session.desync().detected);
    CHECK_FALSE(host.session.desync().detected);

    const int gap = std::abs(static_cast<int>(host.sim->currentTick()) -
                             static_cast<int>(returning.sim->currentTick()));
    CAPTURE(host.sim->currentTick());
    CAPTURE(returning.sim->currentTick());
    CHECK(gap <= 12);

    // And it is the *same* match: a state hash both peers agree on.
    const Tick settled = std::min(host.sim->currentTick(), returning.sim->currentTick()) - 20;
    std::uint64_t hostHash = 0;
    std::uint64_t backHash = 0;
    REQUIRE(host.session.driver()->snapshotHash(settled, hostHash));
    REQUIRE(returning.session.driver()->snapshotHash(settled, backHash));
    CHECK(hostHash == backHash);

    // Their character is theirs again, on both machines.
    const auto slotIsHuman = [](const Machine& machine) {
        for (auto [entity, human] :
             machine.sim->world().registry.view<CHumanControlled>().each()) {
            if (human.slot == 1) return !human.aiDriven;
        }
        return false;
    };
    CHECK(slotIsHuman(host));
    CHECK(slotIsHuman(returning));

    // And if they leave again, the match carries on without them a second time.
    // The first version of this could not: the takeover was refused because an
    // older one was still on the books, and the host sat stalling for input from
    // somebody who had gone.
    const Tick beforeSecondExit = host.sim->currentTick();
    returning.transport->disconnect(0);
    for (int i = 0; i < 400; ++i) step(host, nullptr);

    CAPTURE(beforeSecondExit);
    CAPTURE(host.sim->currentTick());
    CHECK(host.sim->currentTick() > beforeSecondExit + 250);
    CHECK_FALSE(slotIsHuman(host));
}

TEST_CASE("a desync gets one repair attempt before the match is called off") {
    // A divergence that rollback cannot explain, injected where rollback cannot undo
    // it: one extra draw from a peer's random stream, then long enough that the
    // moment is past the window and baked into every snapshot after it.
    //
    // The design gives this exactly one repair: the peer that noticed asks the
    // arbiter for its world and adopts it. Copying state fixes a one-off divergence
    // and cannot fix a systematic one, which is why the second time ends the match.
    TwoPeerSession session(LinkQuality{/*latency=*/3, /*jitter=*/1, /*loss=*/0.0f});
    // The detection this test forces should also leave something a person can
    // read: each peer dumps a journal of what it still holds around the tick.
    session.config.journalDirectory = ".";
    session.bringUp();
    session.host.startMatch();
    session.guest.startMatch();

    for (int i = 0; i < 100; ++i) {
        session.host.session.pump();
        session.guest.session.pump();
        session.host.play(session.host.sim->currentTick());
        session.guest.play(session.guest.sim->currentTick());
        session.network.advance();
    }

    (void)session.guest.sim->world().rng.stream(RngStream::Ai).next();

    for (int i = 0; i < 500; ++i) {
        session.host.session.pump();
        session.guest.session.pump();
        session.host.play(session.host.sim->currentTick());
        session.guest.play(session.guest.sim->currentTick());
        session.network.advance();
    }

    // Somebody noticed and asked for a world rather than ending the session...
    CHECK(session.guest.session.desync().resyncAttempts >= 1);
    CHECK(session.guest.session.state() == SessionState::Playing);
    CHECK(session.host.session.state() == SessionState::Playing);

    // ...and they are playing the same match again.
    CAPTURE(session.host.sim->currentTick());
    CAPTURE(session.guest.sim->currentTick());
    const Tick settled = std::min(session.host.sim->currentTick(),
                                  session.guest.sim->currentTick()) - 20;
    std::uint64_t hostHash = 0;
    std::uint64_t guestHash = 0;
    REQUIRE(session.host.session.driver()->snapshotHash(settled, hostHash));
    REQUIRE(session.guest.session.driver()->snapshotHash(settled, guestHash));
    CHECK(hostHash == guestHash);

    // And the journal exists, says which tick, and carries the material a
    // diagnosis actually needs — the hash table and the raw input bits.
    const Tick reported = session.guest.session.desync().tick;
    const std::string journalPath =
        "./footie-desync-tick" + std::to_string(reported) + "-peer1.txt";
    std::ifstream journal(journalPath);
    REQUIRE(journal.is_open());
    std::stringstream contents;
    contents << journal.rdbuf();
    const std::string text = contents.str();
    CHECK(text.find("tick " + std::to_string(reported)) != std::string::npos);
    CHECK(text.find("tick history") != std::string::npos);
    CHECK(text.find("inputs as simulated") != std::string::npos);
    CHECK(text.find("slot 0") != std::string::npos);
    journal.close();
    std::remove(journalPath.c_str());
    // The host is the arbiter and detects the same divergence from its side.
    std::remove(("./footie-desync-tick" + std::to_string(reported) + "-arbiter.txt").c_str());
}

TEST_CASE("pausing stops both machines on the same tick, and nobody gets taken over") {
    // Online there is no such thing as pausing your own simulation: doing that while
    // the other player carries on is just falling behind. A vote names a tick, both
    // stop on it, and the tick sequence has no gap — so a replay of a paused match
    // is identical to one that was never paused.
    TwoPeerSession session(LinkQuality{/*latency=*/4, /*jitter=*/2, /*loss=*/0.0f});
    session.bringUp();
    session.host.startMatch();
    session.guest.startMatch();

    const auto step = [&] {
        session.host.session.pump();
        session.guest.session.pump();
        session.host.play(session.host.sim->currentTick());
        session.guest.play(session.guest.sim->currentTick());
        session.network.advance();
    };

    for (int i = 0; i < 120; ++i) step();
    REQUIRE(session.host.sim->currentTick() > 100);

    // The guest — not the arbiter — asks for the pause, so the vote has to travel.
    session.guest.session.votePause(true);
    for (int i = 0; i < 60; ++i) step();

    CHECK(session.host.session.isPaused());
    CHECK(session.guest.session.isPaused());

    // Stopped on the same tick, which is the whole point.
    const Tick hostAt = session.host.sim->currentTick();
    const Tick guestAt = session.guest.sim->currentTick();
    CHECK(hostAt == guestAt);

    // Held there, and — the part that is easy to get wrong — the player who is
    // merely paused is not mistaken for one who has gone. The silence timer would
    // have handed their slot to the AI twice over in this many frames.
    for (int i = 0; i < 400; ++i) step();
    CHECK(session.host.sim->currentTick() == hostAt);
    CHECK(session.guest.sim->currentTick() == guestAt);
    CHECK(session.host.session.driver()->aiTakeoverTick(1) == std::numeric_limits<Tick>::max());

    bool anyAi = false;
    for (auto [entity, human] : session.host.sim->world().registry.view<CHumanControlled>().each()) {
        if (human.aiDriven) anyAi = true;
    }
    CHECK_FALSE(anyAi);

    // And back to it.
    session.host.session.votePause(false);
    for (int i = 0; i < 200; ++i) step();

    CHECK_FALSE(session.host.session.isPaused());
    CHECK_FALSE(session.guest.session.isPaused());
    CHECK(session.host.sim->currentTick() > hostAt + 100);
    CHECK_FALSE(session.host.session.desync().detected);
    CHECK_FALSE(session.guest.session.desync().detected);

    // Same match on both sides afterwards.
    const Tick settled = std::min(session.host.sim->currentTick(),
                                  session.guest.sim->currentTick()) - 20;
    std::uint64_t hostHash = 0;
    std::uint64_t guestHash = 0;
    REQUIRE(session.host.session.driver()->snapshotHash(settled, hostHash));
    REQUIRE(session.guest.session.driver()->snapshotHash(settled, guestHash));
    CHECK(hostHash == guestHash);

    // And the journal exists, says which tick, and carries the material a
    // diagnosis actually needs — the hash table and the raw input bits.
    const Tick reported = session.guest.session.desync().tick;
    const std::string journalPath =
        "./footie-desync-tick" + std::to_string(reported) + "-peer1.txt";
    std::ifstream journal(journalPath);
    REQUIRE(journal.is_open());
    std::stringstream contents;
    contents << journal.rdbuf();
    const std::string text = contents.str();
    CHECK(text.find("tick " + std::to_string(reported)) != std::string::npos);
    CHECK(text.find("tick history") != std::string::npos);
    CHECK(text.find("inputs as simulated") != std::string::npos);
    CHECK(text.find("slot 0") != std::string::npos);
    journal.close();
    std::remove(journalPath.c_str());
    // The host is the arbiter and detects the same divergence from its side.
    std::remove(("./footie-desync-tick" + std::to_string(reported) + "-arbiter.txt").c_str());
}
