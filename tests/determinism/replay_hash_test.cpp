// The replay-hash suite (DESIGN.md 7.4).
//
// This is the test that makes the determinism charter enforceable rather than
// aspirational. Everything downstream depends on it: replays, and in Phase 8
// rollback netplay, are only possible if identical inputs from an identical seed
// produce a bit-identical simulation.
//
// If this suite fails, the correct response is never to relax the assertion.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <vector>

#include "footie/core/fixed_timestep.h"
#include "footie/core/rng.h"
#include "footie/script/mod_host.h"
#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

using namespace fb;

namespace {

// Deterministic pseudo-input, standing in for a recorded human replay until
// there is a real input recorder. Depends only on (slot, tick).
InputFrame scriptedInput(int slot, Tick tick) {
    Pcg32 rng(static_cast<std::uint64_t>(slot) * 7919u + tick / 12u);

    InputFrame frame;
    frame.move = Vec2{rng.rangeFloat(-1.0f, 1.0f), rng.rangeFloat(-1.0f, 1.0f)};
    if (lengthSq(frame.move) > 1.0f) frame.move = normalized(frame.move);

    if (rng.chance(0.10f)) frame.held |= bit(Button::Sprint);
    if (rng.chance(0.04f)) frame.held |= bit(Button::Pass);
    if (rng.chance(0.03f)) frame.held |= bit(Button::Shoot);
    if (rng.chance(0.02f)) frame.held |= bit(Button::Tackle);
    return frame;
}

struct RunResult {
    std::uint64_t finalHash = 0;
    std::vector<std::uint64_t> checkpoints;  // hash every 60 ticks
};

RunResult runMatch(std::uint64_t seed, TickCount ticks, int humanSlots = 2) {
    Simulation sim(seed);
    spawnDebugScene(sim.world(), humanSlots, /*driftingCapsules=*/6);

    RunResult result;
    for (TickCount i = 0; i < ticks; ++i) {
        for (int slot = 0; slot < humanSlots; ++slot) {
            sim.world().humanInput[static_cast<std::size_t>(slot)] =
                scriptedInput(slot, sim.currentTick());
        }

        sim.tick();
        sim.world().bus.clearFrameEvents();

        if ((i + 1) % 60 == 0) result.checkpoints.push_back(sim.world().stateHash());
    }

    result.finalHash = sim.world().stateHash();
    return result;
}

}  // namespace

TEST_CASE("two runs of the same seed and inputs are bit-identical") {
    constexpr TickCount kTicks = 1800;  // 30 seconds

    const RunResult a = runMatch(0xF007BA11ULL, kTicks);
    const RunResult b = runMatch(0xF007BA11ULL, kTicks);

    REQUIRE(a.checkpoints.size() == b.checkpoints.size());
    for (std::size_t i = 0; i < a.checkpoints.size(); ++i) {
        CAPTURE(i);  // reports the first second at which the runs diverged
        REQUIRE(a.checkpoints[i] == b.checkpoints[i]);
    }
    CHECK(a.finalHash == b.finalHash);
}

TEST_CASE("a full three-minute match stays identical") {
    // The length of a real match half, per DESIGN.md assumption 3. Drift that
    // only shows up over time (accumulating float error, a counter wrapping)
    // would hide in a shorter run.
    constexpr TickCount kTicks = 10800;

    const RunResult a = runMatch(0x5EED1234ULL, kTicks);
    const RunResult b = runMatch(0x5EED1234ULL, kTicks);

    REQUIRE(a.checkpoints.size() == b.checkpoints.size());
    for (std::size_t i = 0; i < a.checkpoints.size(); ++i) {
        CAPTURE(i);
        REQUIRE(a.checkpoints[i] == b.checkpoints[i]);
    }
    CHECK(a.finalHash == b.finalHash);
}

TEST_CASE("different seeds produce different simulations") {
    // Guards the opposite failure: a hash that is stable because it is not
    // actually reading simulation state would pass every test above.
    const RunResult a = runMatch(1, 600);
    const RunResult b = runMatch(2, 600);
    CHECK(a.finalHash != b.finalHash);
}

TEST_CASE("different inputs produce different simulations") {
    const RunResult oneHuman = runMatch(42, 600, /*humanSlots=*/1);
    const RunResult twoHumans = runMatch(42, 600, /*humanSlots=*/2);
    CHECK(oneHuman.finalHash != twoHumans.finalHash);
}

TEST_CASE("the state hash actually moves as the simulation runs") {
    const RunResult run = runMatch(7, 600);
    REQUIRE(run.checkpoints.size() >= 2);
    CHECK(run.checkpoints.front() != run.checkpoints.back());
}

TEST_CASE("running in unequal tick batches does not change the outcome") {
    // Ticks must be independent of how the host loop groups them: a frame that
    // catches up three ticks must equal three frames of one tick. Without this,
    // frame rate would leak into gameplay.
    constexpr TickCount kTicks = 900;
    const int humanSlots = 2;

    Simulation single(0xABCDEFULL);
    spawnDebugScene(single.world(), humanSlots, 6);

    Simulation batched(0xABCDEFULL);
    spawnDebugScene(batched.world(), humanSlots, 6);

    const auto feed = [&](Simulation& sim) {
        for (int slot = 0; slot < humanSlots; ++slot) {
            sim.world().humanInput[static_cast<std::size_t>(slot)] =
                scriptedInput(slot, sim.currentTick());
        }
    };

    for (TickCount i = 0; i < kTicks; ++i) {
        feed(single);
        single.tick();
        single.world().bus.clearFrameEvents();
    }

    TickCount done = 0;
    int batchSize = 1;
    while (done < kTicks) {
        const TickCount thisBatch =
            std::min<TickCount>(static_cast<TickCount>(batchSize), kTicks - done);
        for (TickCount i = 0; i < thisBatch; ++i) {
            feed(batched);
            batched.tick();
        }
        batched.world().bus.clearFrameEvents();
        done += thisBatch;
        batchSize = (batchSize % 5) + 1;  // 1,2,3,4,5,1,... mimicking frame hitches
    }

    CHECK(single.world().stateHash() == batched.world().stateHash());
}

TEST_CASE("no NaN or infinity reaches an entity transform") {
    // A NaN transform is the classic silent determinism killer: it propagates,
    // compares unequal to itself, and desyncs a session without ever crashing.
    Simulation sim(0x0BADF00DULL);
    spawnDebugScene(sim.world(), 2, 6);

    for (TickCount i = 0; i < 1200; ++i) {
        for (int slot = 0; slot < 2; ++slot) {
            sim.world().humanInput[static_cast<std::size_t>(slot)] =
                scriptedInput(slot, sim.currentTick());
        }
        sim.tick();
        sim.world().bus.clearFrameEvents();
    }

    for (auto [entity, transform] : sim.world().registry.view<CTransform>().each()) {
        REQUIRE(std::isfinite(transform.pos.x));
        REQUIRE(std::isfinite(transform.pos.y));
        REQUIRE(std::isfinite(transform.pos.z));
        REQUIRE(std::isfinite(transform.rot.w));
    }
}

// --- with mods installed (DESIGN.md 6.10, 7.4) ----------------------------------
//
// The determinism charter has to survive content, or the modding layer is a
// desync generator with a nice API. This is the gate the plan asks for: the same
// inputs and the same seed, with the base mods loaded, must produce the same hash
// twice — including the mods' own RNG draws and the entities they spawn.

TEST_CASE("a match with mods installed is still deterministic") {
    const std::filesystem::path repoMods = std::filesystem::path(FOOTIE_SOURCE_DIR) / "mods";
    if (!std::filesystem::is_directory(repoMods)) return;

    const auto runWithMods = [&](std::uint64_t seed) {
        Simulation sim(seed);
        ModHost host;
        host.attach(sim.world());

        ModHostOptions options;
        options.modsDirectory = repoMods.string();
        options.seed = seed;
        REQUIRE(host.loadAll(options) >= 1);

        World& w = sim.world();
        spawnMatchScene(w, 2);
        // Award both teams items so the spawner, the pickups and the mods' own
        // callbacks are all part of what is being hashed.
        w.pendingItemAwards[0] = 3;
        w.pendingItemAwards[1] = 3;

        std::vector<std::uint64_t> checkpoints;
        for (Tick tick = 0; tick < 1800; ++tick) {
            for (int slot = 0; slot < 2; ++slot) {
                w.humanInput[static_cast<std::size_t>(slot)] = scriptedInput(slot, tick);
            }
            sim.tick();
            w.bus.clearFrameEvents();
            if ((tick + 1) % 60 == 0) checkpoints.push_back(w.stateHash());
        }
        host.unloadAll();
        return checkpoints;
    };

    const std::vector<std::uint64_t> first = runWithMods(0xC0FFEE);
    const std::vector<std::uint64_t> second = runWithMods(0xC0FFEE);
    REQUIRE(first.size() == second.size());
    CHECK(first == second);

    // And a different seed really does diverge, so the comparison above is not
    // passing because nothing is happening.
    const std::vector<std::uint64_t> other = runWithMods(0xBEEF);
    CHECK(first != other);
}

// --- time scaling cannot touch the simulation (DESIGN.md 3.1, 7.4) ---------------
//
// Slow-motion and pause scale how fast real time feeds the accumulator; the tick
// sequence itself is untouched. That is the argument for why F8's held slow-motion
// and the juice dips are presentation-safe, and it is worth a test rather than a
// paragraph — the day it stops being true, every recorded replay is invalid.

TEST_CASE("slow motion and pause leave the tick sequence identical") {
    // The same match driven two ways. One at a steady 60 Hz with no scaling; the
    // other through wildly varying frame times and time scales, including full
    // stops. Both are asked for the same number of ticks, and both must produce
    // the same hash at every one of them.
    const auto hashesForTicks = [](int totalTicks, bool scramble) {
        Simulation sim(0x715ECA1E);
        World& w = sim.world();
        spawnMatchScene(w, 2);

        FixedTimestep timestep;
        Pcg32 jitter(0xDECAF);
        std::vector<std::uint64_t> hashes;
        Tick simulated = 0;

        // A frame loop, not a tick loop: this is the layer the test is about.
        while (simulated < static_cast<Tick>(totalTicks)) {
            double frameDt = 1.0 / 60.0;
            if (scramble) {
                // Everything the outer loop can throw at it: a stutter, a fast
                // monitor, a hard pause, and a deep slow-motion dip.
                const int mode = static_cast<int>(jitter.nextBelow(4));
                if (mode == 0) frameDt = 1.0 / 144.0;
                if (mode == 1) frameDt = 1.0 / 30.0;
                if (mode == 2) frameDt = 0.007;
                timestep.setTimeScale(mode == 3 ? 0.0 : (mode == 2 ? 0.1 : 1.0));
            }

            const FixedTimestep::Step step = timestep.advance(frameDt);
            for (int i = 0; i < step.ticks && simulated < static_cast<Tick>(totalTicks); ++i) {
                for (int slot = 0; slot < 2; ++slot) {
                    w.humanInput[static_cast<std::size_t>(slot)] =
                        scriptedInput(slot, simulated);
                }
                sim.tick();
                w.bus.clearFrameEvents();
                ++simulated;
                hashes.push_back(w.stateHash());
            }
        }
        return hashes;
    };

    const std::vector<std::uint64_t> steady = hashesForTicks(900, /*scramble=*/false);
    const std::vector<std::uint64_t> scrambled = hashesForTicks(900, /*scramble=*/true);

    REQUIRE(steady.size() == 900);
    REQUIRE(scrambled.size() == steady.size());
    CHECK(steady == scrambled);
}

TEST_CASE("a paused world runs no ticks at all") {
    // The other half of the claim: pause is timeScale 0, and it has to mean zero
    // ticks rather than very slow ones. A single tick slipping through a pause is
    // a desync in a netplay lobby where one player has the menu open.
    FixedTimestep timestep;
    timestep.setTimeScale(0.0);

    int ticks = 0;
    for (int frame = 0; frame < 600; ++frame) ticks += timestep.advance(1.0 / 60.0).ticks;
    CHECK(ticks == 0);

    // And resuming picks up cleanly rather than paying back the whole pause.
    timestep.setTimeScale(1.0);
    int afterResume = 0;
    for (int frame = 0; frame < 60; ++frame) afterResume += timestep.advance(1.0 / 60.0).ticks;
    CHECK(afterResume == 60);
}
