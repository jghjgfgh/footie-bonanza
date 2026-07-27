// Save/restore invariance (DESIGN.md 7.4 test 4).
//
// The property: snapshot at tick k, keep simulating, restore, re-simulate the
// same inputs, and the state hash must match the uninterrupted run exactly.
//
// This is the Phase 8 rollback prerequisite, tested from Phase 2 so that it is
// exercised by CI throughout development rather than trusted on first use. It
// is also a sharper determinism check than the replay-hash suite on its own: it
// catches simulation state that lives somewhere saveSimState does not look,
// which a plain replay would never reveal.

#include <doctest/doctest.h>

#include <vector>

#include "footie/core/rng.h"

#include "footie/sim/scenario.h"
#include "footie/sim/sim_saveload.h"
#include "footie/sim/simulation.h"

using namespace fb;

namespace {

// Deterministic pseudo-input that exercises movement, passing and shooting.
InputFrame scriptedInput(Tick tick) {
    InputFrame frame;
    const float phase = static_cast<float>(tick % 90) / 90.0f;
    frame.move = Vec2{std::sin(phase * 6.2831853f), std::cos(phase * 6.2831853f)};
    if (tick % 37 == 0) frame.held |= bit(Button::Pass);
    if (tick % 61 == 0) frame.held |= bit(Button::Shoot);
    if (tick % 23 == 0) frame.held |= bit(Button::Sprint);
    if (tick % 71 == 0) frame.held |= bit(Button::Dodge);
    return frame;
}

void step(Simulation& sim) {
    sim.world().humanInput[0] = scriptedInput(sim.currentTick());
    sim.tick();
    sim.world().bus.clearFrameEvents();
}

}  // namespace

TEST_CASE("a saved state restores to an identical hash") {
    Simulation sim(0x120FBACCULL);
    spawnBallScene(sim.world(), 1);

    for (int i = 0; i < 120; ++i) step(sim);

    SimSnapshotState saved;
    saveSimState(sim.world(), saved);
    const std::uint64_t hashAtSave = sim.world().stateHash();
    CHECK_FALSE(saved.empty());

    // Diverge.
    for (int i = 0; i < 60; ++i) step(sim);
    REQUIRE(sim.world().stateHash() != hashAtSave);

    REQUIRE(restoreSimState(sim.world(), saved));
    CHECK(sim.world().stateHash() == hashAtSave);
    CHECK(sim.currentTick() == saved.tick);
}

TEST_CASE("re-simulating after a restore reproduces the original future") {
    // The actual rollback operation: rewind, replay the same inputs, arrive at
    // the same place. Without this, a mispredicted input could never be
    // corrected.
    const auto runTo = [](Tick ticks) {
        Simulation sim(0xBEEF1234ULL);
        spawnBallScene(sim.world(), 1);
        for (Tick i = 0; i < ticks; ++i) step(sim);
        return sim.world().stateHash();
    };
    const std::uint64_t uninterrupted = runTo(300);

    Simulation sim(0xBEEF1234ULL);
    spawnBallScene(sim.world(), 1);
    for (int i = 0; i < 150; ++i) step(sim);

    SimSnapshotState saved;
    saveSimState(sim.world(), saved);

    // Simulate ahead on wrong inputs, as a client does while predicting.
    for (int i = 0; i < 40; ++i) {
        sim.world().humanInput[0] = InputFrame{};
        sim.tick();
        sim.world().bus.clearFrameEvents();
    }

    // Roll back and replay with the correct inputs.
    REQUIRE(restoreSimState(sim.world(), saved));
    while (sim.currentTick() < 300) step(sim);

    CHECK(sim.world().stateHash() == uninterrupted);
}

TEST_CASE("repeated rollbacks do not accumulate drift") {
    // Phase 8 rolls back many times a second; error that accrues per restore
    // would surface as a slow desync rather than an obvious break.
    Simulation reference(0xA5A5ULL);
    spawnBallScene(reference.world(), 1);
    for (int i = 0; i < 400; ++i) step(reference);
    const std::uint64_t expected = reference.world().stateHash();

    Simulation sim(0xA5A5ULL);
    spawnBallScene(sim.world(), 1);

    SimSnapshotState saved;
    for (int block = 0; block < 40; ++block) {
        saveSimState(sim.world(), saved);
        // Predict eight ticks, throw them away, replay them. This is exactly
        // the shape of a rollback at the design's maximum window.
        for (int i = 0; i < 8; ++i) step(sim);
        REQUIRE(restoreSimState(sim.world(), saved));
        for (int i = 0; i < 10; ++i) step(sim);
    }

    CHECK(sim.currentTick() == 400);
    CHECK(sim.world().stateHash() == expected);
}

TEST_CASE("entity handles survive a restore") {
    // Rollback must not renumber entities: the ball handle, and any handle a
    // mod is holding (Phase 6), have to mean the same thing afterwards.
    Simulation sim(0x1234ULL);
    const BallScene scene = spawnBallScene(sim.world(), 1);
    for (int i = 0; i < 60; ++i) step(sim);

    SimSnapshotState saved;
    saveSimState(sim.world(), saved);
    const EntityId ballId = World::toId(scene.ball);
    const EntityId playerId = World::toId(scene.player);

    for (int i = 0; i < 30; ++i) step(sim);
    REQUIRE(restoreSimState(sim.world(), saved));

    CHECK(World::toId(sim.world().ball) == ballId);
    CHECK(sim.world().valid(ballId));
    CHECK(sim.world().valid(playerId));
    CHECK(sim.world().registry.all_of<CBall>(World::fromId(ballId)));
    CHECK(sim.world().registry.all_of<CCharState>(World::fromId(playerId)));
}

TEST_CASE("ball possession state survives a restore") {
    Simulation sim(0x77ULL);
    const BallScene scene = spawnBallScene(sim.world(), 1);

    // Run until the ball has been picked up at least once.
    for (int i = 0; i < 400; ++i) {
        step(sim);
        if (sim.world().registry.get<CBall>(scene.ball).mode == BallMode::Carried) break;
    }

    SimSnapshotState saved;
    saveSimState(sim.world(), saved);
    const CBall before = sim.world().registry.get<CBall>(scene.ball);

    for (int i = 0; i < 45; ++i) step(sim);
    REQUIRE(restoreSimState(sim.world(), saved));

    const CBall after = sim.world().registry.get<CBall>(World::fromId(World::toId(scene.ball)));
    CHECK(after.mode == before.mode);
    CHECK(after.carrier == before.carrier);
    CHECK(after.trajTick == before.trajTick);
    CHECK(after.perfect == before.perfect);
}

TEST_CASE("physics state survives a restore") {
    // The ball's position lives inside Jolt while it is free, so this is the
    // half of the state that our components do not hold.
    Simulation sim(0x99ULL);
    const BallScene scene = spawnBallScene(sim.world(), 1);
    for (int i = 0; i < 200; ++i) step(sim);

    SimSnapshotState saved;
    saveSimState(sim.world(), saved);
    const Vec3 ballPos = sim.world().registry.get<CTransform>(scene.ball).pos;

    for (int i = 0; i < 60; ++i) step(sim);
    REQUIRE(restoreSimState(sim.world(), saved));

    // One more tick reads the position back out of Jolt; if physics had not
    // been restored, it would diverge here.
    step(sim);
    const Vec3 restored = sim.world().registry.get<CTransform>(scene.ball).pos;
    CHECK(distance(restored, ballPos) < 1.0f);
}

TEST_CASE("a snapshot fits the rollback budget") {
    // DESIGN.md 3.7 budgets a full snapshot at well under a millisecond, which
    // requires it to stay small. This is a canary, not a benchmark: a sudden
    // jump means something non-trivial crept into a component.
    Simulation sim(0x2024ULL);
    spawnBallScene(sim.world(), 4);
    for (int i = 0; i < 60; ++i) step(sim);

    SimSnapshotState saved;
    saveSimState(sim.world(), saved);

    CAPTURE(saved.sizeBytes());
    CHECK(saved.sizeBytes() > 0);
    CHECK(saved.sizeBytes() < 256u * 1024u);
}

TEST_CASE("restoring rubbish fails instead of corrupting the world") {
    // Snapshots cross the wire in Phase 8, so a malformed one has to be rejected
    // cheaply. Truncation used to let EnTT read an element count out of the
    // middle of some float and try to allocate a billion components — this test
    // peaked at three gigabytes before the framing and checksums went in.
    Simulation sim(0x5ULL);
    spawnBallScene(sim.world(), 1);
    for (int i = 0; i < 30; ++i) step(sim);

    const std::uint64_t healthy = sim.world().stateHash();

    SimSnapshotState empty;
    CHECK_FALSE(restoreSimState(sim.world(), empty));

    SimSnapshotState good;
    saveSimState(sim.world(), good);

    // Truncated at every scale, including partway through each framed section.
    for (const double fraction : {0.05, 0.2, 0.33, 0.5, 0.75, 0.95, 0.999}) {
        SimSnapshotState truncated = good;
        truncated.bytes.resize(static_cast<std::size_t>(
            static_cast<double>(truncated.bytes.size()) * fraction));
        CAPTURE(fraction);
        CHECK_FALSE(restoreSimState(sim.world(), truncated));
    }

    // Corrupted rather than short: the checksum has to catch it.
    for (const double at : {0.3, 0.6, 0.9}) {
        SimSnapshotState corrupted = good;
        const auto index =
            static_cast<std::size_t>(static_cast<double>(corrupted.bytes.size()) * at);
        corrupted.bytes[index] = static_cast<std::uint8_t>(corrupted.bytes[index] ^ 0xFFu);
        CAPTURE(at);
        CHECK_FALSE(restoreSimState(sim.world(), corrupted));
    }

    // Not a snapshot at all.
    SimSnapshotState garbage;
    garbage.bytes.assign(4096, 0xABu);
    CHECK_FALSE(restoreSimState(sim.world(), garbage));

    // A rejected restore must leave the world untouched, and a good one must
    // still work afterwards.
    CHECK(sim.world().stateHash() == healthy);
    CHECK(restoreSimState(sim.world(), good));
    CHECK(sim.world().stateHash() == healthy);
}

// Two-slot input, so the sweep below drives a match that actually looks like one:
// tackles, pickups, goals and kickoffs, rather than one player running in circles.
InputFrame matchInput(int slot, Tick tick) {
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

TEST_CASE("every tick of a match survives being rolled back over") {
    // The strongest determinism test in the suite, and the one that found the
    // netcode's real bugs. At every tick of a full match: simulate it, simulate
    // one more, restore the snapshot, and simulate it again. The two results have
    // to be bit-identical, because that is precisely what rollback does thousands
    // of times a match — and what it did in Phase 8 when the peers desynced.
    //
    // Sweeping every tick rather than sampling matters. Both failures it caught
    // were a single tick in several thousand: the tick the ball was released from
    // a carry (restoring left Jolt's motion type behind, so the ball stopped being
    // integrated at all) and the tick it fell asleep on the centre spot (waking it
    // on restore cost the resting contact its warm-start impulse). Neither is
    // reachable by checking every hundredth tick, and both desynced a real match.
    //
    // Overshooting by two before restoring is deliberate: a one-tick overshoot
    // leaves too much of the physics world coincidentally correct to expose
    // anything, which is how the first version of this passed while the netsim
    // gate failed.
    Simulation sim(0xC0FFEEULL);
    spawnMatchScene(sim.world(), 2);

    const auto play = [&sim]() {
        const Tick t = sim.currentTick();
        sim.world().humanInput[0] = matchInput(0, t);
        sim.world().humanInput[1] = matchInput(1, t);
        sim.tick();
        sim.world().bus.clearFrameEvents();
    };

    int failures = 0;
    Tick firstFailure = 0;
    for (Tick t = 0; t < 4500; ++t) {
        SimSnapshotState before;
        saveSimState(sim.world(), before);

        play();
        const std::uint64_t expected = sim.world().stateHash();
        SimSnapshotState reference;
        saveSimState(sim.world(), reference);

        play();                                    // overshoot, as a mispredicting peer does
        REQUIRE(restoreSimState(sim.world(), before));
        play();                                    // and replay the same tick

        if (sim.world().stateHash() != expected) {
            if (failures == 0) firstFailure = t;
            ++failures;
            // Return to the reference timeline so one bad tick reports once
            // rather than poisoning every tick after it.
            REQUIRE(restoreSimState(sim.world(), reference));
        }
    }

    CAPTURE(firstFailure);
    CHECK(failures == 0);
}

TEST_CASE("a full match survives repeated rollbacks") {
    // The scenes above are a ball and one player. A match is ten characters, an
    // AI per side, item spawns, hazards and a match clock — and every one of
    // those is a place for state to live outside the snapshot. The netsim gate
    // desynced at tick 516 of a match while all the ball-scene tests passed,
    // which is exactly the hole this closes.
    const auto runTo = [](Tick ticks) {
        Simulation sim(0x5CE7EULL);
        spawnMatchScene(sim.world(), 2);
        for (Tick i = 0; i < ticks; ++i) step(sim);
        return sim.world().stateHash();
    };
    const std::uint64_t uninterrupted = runTo(900);

    Simulation sim(0x5CE7EULL);
    spawnMatchScene(sim.world(), 2);

    SimSnapshotState saved;
    Tick firstBad = 0;
    for (int block = 0; block < 90; ++block) {
        const Tick base = sim.currentTick();
        saveSimState(sim.world(), saved);
        const std::uint64_t before = sim.world().stateHash();

        for (int i = 0; i < 8; ++i) step(sim);
        REQUIRE(restoreSimState(sim.world(), saved));

        // A restore that does not reproduce the hash it was taken at is a
        // snapshot hole, and names the tick it opened on.
        if (sim.world().stateHash() != before && firstBad == 0) firstBad = base;
        for (int i = 0; i < 10; ++i) step(sim);
    }

    CAPTURE(firstBad);
    CHECK(firstBad == 0);
    CHECK(sim.world().stateHash() == uninterrupted);
}
