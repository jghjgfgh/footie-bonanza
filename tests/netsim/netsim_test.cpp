// Rollback netplay, against a virtual network (DESIGN.md 3.7, 7.4).
//
// Two peers, each running a full simulation, exchanging only inputs through a link
// that delays, jitters, reorders and drops them. No sockets: the clock is a loop
// counter, so a three-minute match at 150 ms RTT runs in a second and fails
// identically every time it fails.
//
// The property under test is the one the whole netcode rests on — both peers end
// on the same state hash — and it is worth being precise about why that is the
// right assertion. Rollback does not try to make two machines agree by exchanging
// state; it makes them agree by construction, because the simulation is
// deterministic and they see the same inputs. If the hashes diverge, either the
// determinism charter has been broken somewhere or the driver applied an input to
// the wrong tick. Both are the same size of bug.

#include <doctest/doctest.h>

#include <algorithm>
#include <map>
#include <vector>

#include "footie/core/rng.h"
#include "footie/net/rollback_driver.h"
#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

using namespace fb;

namespace {

// A packet in flight. Deliberately carries the last eight frames, exactly as the
// real transport will: a lost packet then costs nothing unless eight in a row drop,
// which is what makes an unreliable channel acceptable for the most important data
// in the game.
struct Packet {
    int fromSlot = 0;
    Tick arriveStep = 0;
    std::array<std::pair<Tick, InputFrame>, 8> frames{};
    int count = 0;
};

// The virtual link. Latency, jitter and loss are all deterministic functions of a
// seed, so a failure is reproducible rather than a story about a bad afternoon.
class Link {
public:
    Link(std::uint64_t seed, int latencySteps, int jitterSteps, float lossChance)
        : rng_(seed), latency_(latencySteps), jitter_(jitterSteps), loss_(lossChance) {}

    void send(int step, const Packet& packet) {
        if (rng_.chance(loss_)) {
            ++dropped_;
            return;
        }
        Packet copy = packet;
        copy.arriveStep = static_cast<Tick>(step + latency_ + rng_.range(0, jitter_));
        inFlight_.push_back(copy);
        ++sent_;
    }

    // Everything that has arrived by now, in arrival order. Reordering is left in
    // on purpose: it is what a jittered link does, and the receiver has to cope.
    std::vector<Packet> receive(int step) {
        std::vector<Packet> arrived;
        for (auto it = inFlight_.begin(); it != inFlight_.end();) {
            if (static_cast<int>(it->arriveStep) <= step) {
                arrived.push_back(*it);
                it = inFlight_.erase(it);
            } else {
                ++it;
            }
        }
        return arrived;
    }

    int dropped() const { return dropped_; }
    int sent() const { return sent_; }

private:
    Pcg32 rng_;
    int latency_ = 0;
    int jitter_ = 0;
    float loss_ = 0.0f;
    int dropped_ = 0;
    int sent_ = 0;
    std::vector<Packet> inFlight_;
};

// Deterministic pseudo-input for a slot, standing in for a human. Depends only on
// (slot, tick), so both peers can agree on what player one *would* have pressed
// without either of them being told.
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

// One machine: a world, a driver, and the slot whose inputs it owns.
struct Peer {
    Simulation sim;
    RollbackDriver driver;
    int localSlot = 0;

    Peer(std::uint64_t seed, int slot, const RollbackConfig& config) : sim(seed), localSlot(slot) {
        spawnMatchScene(sim.world(), 2);
        driver.attach(sim, config);
    }
};

struct SessionResult {
    RollbackStats statsA;
    RollbackStats statsB;
    int dropped = 0;

    // Ticks where both peers had a stored state and it matched, and where it did
    // not. A single mismatch is a desync: the peers have permanently different
    // matches from that tick on, and nothing downstream will heal it.
    int comparedTicks = 0;
    int mismatchedTicks = 0;
    Tick firstMismatch = 0;

    // Which kind of disagreement it was. Same inputs and different states means
    // the simulation is not deterministic; different inputs means the driver fed
    // one of them the wrong frame. They are unrelated bugs and the distinction is
    // most of the diagnosis, so the harness records it rather than leaving a
    // future failure to be bisected from scratch.
    bool firstMismatchHadSameInputs = false;
};

// Runs both peers for `steps` ticks over a link with the given characteristics.
SessionResult runSession(int steps, int latencySteps, int jitterSteps, float loss,
                         std::uint64_t seed = 0x5E55104) {
    RollbackConfig config;
    config.inputDelayTicks = 2;
    config.maxRollbackTicks = 8;
    config.historyTicks = 24;
    config.activeSlotMask = 0x3;   // two humans, one per peer

    // Same seed both sides: a session starts from an agreed seed, which is also what
    // makes a replay reproducible from (seed, inputs).
    Peer a(0xC0FFEE, 0, config);
    Peer b(0xC0FFEE, 1, config);

    Link aToB(seed, latencySteps, jitterSteps, loss);
    Link bToA(seed ^ 0x9E3779B9, latencySteps, jitterSteps, loss);

    // Each peer keeps its recent local frames so every packet can carry the last
    // eight, redundantly.
    std::vector<std::pair<Tick, InputFrame>> historyA;
    std::vector<std::pair<Tick, InputFrame>> historyB;

    int compared = 0;
    int mismatched = 0;
    Tick firstMismatch = 0;
    bool sameInputs = false;

    const auto packetFrom = [](const std::vector<std::pair<Tick, InputFrame>>& history,
                               int slot) {
        Packet packet;
        packet.fromSlot = slot;
        const int start = std::max(0, static_cast<int>(history.size()) - 8);
        for (int i = start; i < static_cast<int>(history.size()); ++i) {
            packet.frames[static_cast<std::size_t>(packet.count++)] =
                history[static_cast<std::size_t>(i)];
        }
        return packet;
    };

    for (int step = 0; step < steps; ++step) {
        // Local input, applied ahead by the configured delay on each peer.
        const Tick tickA = a.sim.currentTick();
        const Tick tickB = b.sim.currentTick();
        const InputFrame frameA = scriptedInput(0, tickA + 2);
        const InputFrame frameB = scriptedInput(1, tickB + 2);

        a.driver.submitLocal(0, frameA);
        b.driver.submitLocal(1, frameB);
        historyA.emplace_back(tickA + 2, frameA);
        historyB.emplace_back(tickB + 2, frameB);

        aToB.send(step, packetFrom(historyA, 0));
        bToA.send(step, packetFrom(historyB, 1));

        for (const Packet& packet : bToA.receive(step)) {
            for (int i = 0; i < packet.count; ++i) {
                a.driver.submitRemote(packet.fromSlot, packet.frames[static_cast<std::size_t>(i)].first,
                                      packet.frames[static_cast<std::size_t>(i)].second);
            }
        }
        for (const Packet& packet : aToB.receive(step)) {
            for (int i = 0; i < packet.count; ++i) {
                b.driver.submitRemote(packet.fromSlot, packet.frames[static_cast<std::size_t>(i)].first,
                                      packet.frames[static_cast<std::size_t>(i)].second);
            }
        }

        a.driver.advance();
        b.driver.advance();
        a.sim.world().bus.clearFrameEvents();
        b.sim.world().bus.clearFrameEvents();

        // Compare a tick far enough back that both peers have confirmed it and
        // corrected anything they got wrong, but recent enough that it is still in
        // the snapshot ring. Their *current* states are supposed to differ — each is
        // running ahead on a guess about the other.
        const Tick behind = std::min(a.sim.currentTick(), b.sim.currentTick());
        const Tick settled = behind > 14 ? behind - 14 : 0;
        std::uint64_t hashA = 0;
        std::uint64_t hashB = 0;
        if (settled > 0 && a.driver.snapshotHash(settled, hashA) &&
            b.driver.snapshotHash(settled, hashB)) {
            ++compared;
            if (hashA != hashB) {
                if (mismatched == 0) {
                    firstMismatch = settled;
                    std::uint64_t inputA = 0;
                    std::uint64_t inputB = 0;
                    sameInputs = a.driver.snapshotInputHash(settled, inputA) &&
                                 b.driver.snapshotInputHash(settled, inputB) && inputA == inputB;
                }
                ++mismatched;
            }
        }
    }

    SessionResult result;
    result.statsA = a.driver.stats();
    result.statsB = b.driver.stats();
    result.dropped = aToB.dropped() + bToA.dropped();
    result.comparedTicks = compared;
    result.mismatchedTicks = mismatched;
    result.firstMismatch = firstMismatch;
    result.firstMismatchHadSameInputs = sameInputs;
    return result;
}

}  // namespace

TEST_CASE("a perfect link needs no rollbacks at all") {
    // The control. With inputs arriving inside the input delay, nothing is ever
    // predicted wrongly, so a rollback here would mean the driver was correcting
    // things that were already right.
    const SessionResult result = runSession(600, /*latency=*/1, /*jitter=*/0, /*loss=*/0.0f);

    CHECK(result.mismatchedTicks == 0);
    CHECK(result.comparedTicks > 500);
    CHECK(result.statsA.rollbacks == 0);
    CHECK(result.statsB.rollbacks == 0);
}

TEST_CASE("peers agree across a link that delays, jitters and drops") {
    // 150 ms round trip is about nine ticks each way, well past the two-tick input
    // delay, so almost every tick is simulated on a guess and corrected afterwards.
    const SessionResult result = runSession(1800, /*latency=*/5, /*jitter=*/4, /*loss=*/0.03f);

    CAPTURE(result.firstMismatch);
    CAPTURE(result.firstMismatchHadSameInputs);
    CHECK(result.mismatchedTicks == 0);
    // The point of the test is that rollbacks happened and did not matter.
    CHECK(result.statsA.rollbacks > 0);
    CHECK(result.statsA.deepestRollback <= 8);
    CHECK(result.dropped > 0);
}

TEST_CASE("a three-minute match at 150 ms and 3% loss does not desync") {
    // The gate from the plan. 10,800 ticks is three minutes of football; if every
    // confirmed tick matched, the peers simulated the same match.
    constexpr int steps = 10800;
    const SessionResult result = runSession(steps, /*latency=*/5, /*jitter=*/4, /*loss=*/0.03f);

    CAPTURE(result.firstMismatch);
    CAPTURE(result.firstMismatchHadSameInputs);
    CHECK(result.mismatchedTicks == 0);
    CHECK(result.comparedTicks > 8000);

    // Stalls are allowed here and expected: worst-case arrival on this link is
    // nine ticks, and the rollback window is eight, so occasionally the peer has to
    // wait rather than predict deeper. What matters is that waiting is rare enough
    // to be a hitch rather than the experience.
    CHECK(result.statsA.stalls < steps / 20);
}

TEST_CASE("the same session run twice is the same session") {
    // Determinism of the harness itself. Without this, a passing desync test could
    // just mean the two runs never disagreed about anything interesting.
    const SessionResult first = runSession(900, 5, 4, 0.03f);
    const SessionResult second = runSession(900, 5, 4, 0.03f);

    CHECK(first.mismatchedTicks == second.mismatchedTicks);
    CHECK(first.statsA.rollbacks == second.statsA.rollbacks);
    CHECK(first.comparedTicks == second.comparedTicks);
}

TEST_CASE("a link worse than the rollback window stalls instead of guessing further") {
    // Past eight ticks there is no snapshot left to be right from. Stalling is the
    // honest failure; predicting further would produce a match that never happened.
    const SessionResult result = runSession(600, /*latency=*/20, /*jitter=*/6, /*loss=*/0.10f);

    CHECK(result.statsA.stalls > 0);
    CHECK(result.statsA.deepestRollback <= 8);
}

TEST_CASE("a rolled-back tick does not celebrate the same goal twice") {
    // Presentation is the one place rollback is allowed to be sloppy, but not this
    // sloppy: a re-simulated tick re-emits everything it emitted the first time, so
    // without dedupe the goal horn, the confetti and the screen shake all fire again
    // — several times a second on a link that corrects often.
    RollbackConfig config;
    config.inputDelayTicks = 2;
    config.maxRollbackTicks = 8;
    config.historyTicks = 24;
    config.activeSlotMask = 0x3;

    Simulation sim(0xC0FFEE);
    spawnMatchScene(sim.world(), 2);

    // Count what presentation is shown, by tick, so a repeat is visible as a count
    // above one rather than as a total that could be explained away.
    std::map<std::pair<Tick, std::uint32_t>, int> shown;
    sim.world().bus.subscribePresentationAll([&](const EventEnvelope& envelope) {
        ++shown[{envelope.tick, envelope.seq}];
    });

    RollbackDriver driver;
    driver.attach(sim, config);

    // Slot 1's input arrives late and wrong, so almost every tick is corrected.
    for (int step = 0; step < 600; ++step) {
        driver.submitLocal(0, scriptedInput(0, sim.currentTick() + 2));
        if (step >= 6) {
            const Tick knowable = static_cast<Tick>(step) - 6 + 2;
            driver.submitRemote(1, knowable, scriptedInput(1, knowable));
        }
        driver.advance();
        sim.world().bus.dispatchPresentation();
    }

    REQUIRE(driver.stats().rollbacks > 0);
    REQUIRE_FALSE(shown.empty());

    int repeated = 0;
    for (const auto& [pair, count] : shown) {
        if (count > 1) ++repeated;
    }
    CAPTURE(shown.size());
    CHECK(repeated == 0);
}
