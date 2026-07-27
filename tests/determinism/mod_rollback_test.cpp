// Rollback with mods loaded (DESIGN.md 7.4 test 2, 6.10).
//
// The base game's content *is* mods, so "does rollback survive mods" is not a
// question about third-party content — it is a question about whether online play
// works at all. Mods hold simulation state: a counter, a table, a timer that has
// not fired yet. None of it is in the registry, none of it is in the physics
// world, and a snapshot that skipped it would restore a match that has forgotten
// something its mods still remember.
//
// The sweep is the same shape as the one next door that found the physics bugs:
// at every tick, simulate it, simulate one more, restore, simulate it again, and
// require the two to be identical.

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>

#include "footie/core/rng.h"
#include "footie/script/mod_host.h"
#include "footie/sim/scenario.h"
#include "footie/sim/sim_saveload.h"
#include "footie/sim/simulation.h"

using namespace fb;

namespace {

namespace fs = std::filesystem;

// A mod that keeps every kind of state the contract allows, so the sweep has
// something to lose if the snapshot misses any of it.
constexpr const char* kBusybody = R"LUA(
strikers.state.ticks = 0
strikers.state.log = {}
strikers.state.flags = { armed = false }

strikers.timer.every(1, function()
    local n = strikers.state.ticks + 1
    strikers.state.ticks = n
    strikers.state.log[(n % 8) + 1] = { at = n, name = "entry " .. n }
    strikers.state.flags = { armed = (n % 3) == 0, count = n }
end)

-- A one-shot armed from inside a repeating timer: the case where a rollback has
-- to put back a timer that had already fired, and un-arm one that had not.
strikers.timer.every(17, function()
    strikers.timer.after(5, function()
        strikers.state.late = (strikers.state.late or 0) + 1
    end)
end)

strikers.events.subscribe("OnGoal", function(e)
    strikers.state.goals = (strikers.state.goals or 0) + 1
end)
)LUA";

struct TempMod {
    fs::path root;

    TempMod() {
        static int counter = 0;
        root = fs::temp_directory_path() /
               ("footie_modroll_" + std::to_string(counter++) + "_" +
                std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        const fs::path dir = root / "busybody";
        fs::create_directories(dir / "scripts");

        std::ofstream manifest(dir / "mod.lua");
        manifest << "return {\n  id = \"busybody\",\n  name = \"busybody\",\n"
                 << "  version = \"1.0.0\",\n  api_version = 1,\n"
                 << "  entry = \"scripts/init.lua\",\n}\n";
        manifest.close();

        std::ofstream script(dir / "scripts" / "init.lua");
        script << kBusybody;
    }

    ~TempMod() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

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

}  // namespace

TEST_CASE("every tick of a modded match survives being rolled back over") {
    TempMod mod;

    Simulation sim(0xB0FFEEULL);
    ModHost host;
    host.attach(sim.world());

    ModHostOptions options;
    options.modsDirectory = mod.root.string();
    options.seed = 0x5EEDULL;
    REQUIRE(host.loadAll(options) == 1);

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
    for (Tick t = 0; t < 1500; ++t) {
        SimSnapshotState before;
        saveSimState(sim.world(), before);

        play();
        const std::uint64_t expected = sim.world().stateHash();
        SimSnapshotState reference;
        saveSimState(sim.world(), reference);

        play();                                  // overshoot, as a mispredicting peer does
        REQUIRE(restoreSimState(sim.world(), before));
        play();                                  // and replay the same tick

        if (sim.world().stateHash() != expected) {
            if (failures == 0) firstFailure = t;
            ++failures;
            REQUIRE(restoreSimState(sim.world(), reference));
        }
    }

    CAPTURE(firstFailure);
    CHECK(failures == 0);

    // And the mod was actually doing something for all of that, rather than the
    // sweep passing because there was nothing to get wrong.
    double ticks = 0.0;
    REQUIRE(host.stateNumber("busybody", "ticks", ticks));
    CHECK(ticks > 1000.0);
    double late = 0.0;
    REQUIRE(host.stateNumber("busybody", "late", late));
    CHECK(late > 50.0);

    host.unloadAll();
}

TEST_CASE("a mod that misses a rollback is caught by the state hash") {
    // The failure this all exists to prevent, produced deliberately: mod state that
    // does not rewind. If the hash did not cover mod state, this would pass while a
    // real match quietly desynced.
    TempMod mod;

    Simulation sim(0xB0FFEEULL);
    ModHost host;
    host.attach(sim.world());

    ModHostOptions options;
    options.modsDirectory = mod.root.string();
    REQUIRE(host.loadAll(options) == 1);
    spawnMatchScene(sim.world(), 1);

    for (int i = 0; i < 40; ++i) {
        sim.tick();
        sim.world().bus.clearFrameEvents();
    }

    SimSnapshotState saved;
    saveSimState(sim.world(), saved);
    const std::uint64_t before = sim.world().stateHash();

    for (int i = 0; i < 10; ++i) {
        sim.tick();
        sim.world().bus.clearFrameEvents();
    }
    CHECK(sim.world().stateHash() != before);

    REQUIRE(restoreSimState(sim.world(), saved));
    CHECK(sim.world().stateHash() == before);

    host.unloadAll();
}
