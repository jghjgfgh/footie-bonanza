// The modding layer (DESIGN.md 6).
//
// Three things are being tested here, and only one of them is "does the API
// work". The sandbox has to hold against a mod that is actively trying to escape
// it, and the budget machinery has to keep a broken mod from taking the match
// down with it — both of which are properties you cannot bolt on later, because
// by then content exists that depends on the hole.

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "footie/script/mod_host.h"
#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

using namespace fb;

namespace {

namespace fs = std::filesystem;

// Builds a mods/ tree on disk. Mods are discovered from the filesystem and their
// folder names are part of their identity, so there is no meaningful way to test
// this against an in-memory fake.
class TempMods {
public:
    TempMods() {
        static int counter = 0;
        root_ = fs::temp_directory_path() /
                ("footie_mods_" + std::to_string(counter++) + "_" +
                 std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(root_);
    }

    ~TempMods() {
        std::error_code ec;
        fs::remove_all(root_, ec);
    }

    // Writes a mod with a generated manifest. `manifestExtra` is spliced into the
    // manifest table for the cases that need dependencies or priorities.
    void add(const std::string& id, const std::string& script,
             const std::string& manifestExtra = {}) {
        const fs::path dir = root_ / id;
        fs::create_directories(dir / "scripts");

        std::ofstream manifest(dir / "mod.lua");
        manifest << "return {\n  id = \"" << id << "\",\n  name = \"" << id
                 << "\",\n  version = \"1.0.0\",\n  api_version = 1,\n"
                 << "  entry = \"scripts/init.lua\",\n"
                 << manifestExtra << "}\n";
        manifest.close();

        writeScript(id, script);
    }

    // Raw manifest text, for the validation cases.
    void addRaw(const std::string& folder, const std::string& manifestText,
                const std::string& script = "") {
        const fs::path dir = root_ / folder;
        fs::create_directories(dir / "scripts");
        std::ofstream manifest(dir / "mod.lua");
        manifest << manifestText;
        manifest.close();
        std::ofstream file(dir / "scripts" / "init.lua");
        file << script;
    }

    void writeScript(const std::string& id, const std::string& script) {
        const fs::path path = root_ / id / "scripts" / "init.lua";
        std::ofstream file(path, std::ios::trunc);
        file << script;
        file.close();

        // Filesystem stamps are coarse enough that two writes inside one test can
        // land on the same value, which would make a real edit look like no edit
        // to the hot-reload watcher.
        std::error_code ec;
        fs::last_write_time(path, fs::file_time_type::clock::now() + std::chrono::seconds(++writes_), ec);
    }

    std::string path() const { return root_.string(); }

private:
    fs::path root_;
    int writes_ = 0;
};

// A world with a host attached, which is how mods are always used.
struct ModdedWorld {
    Simulation sim{0x0DDBA11ULL};
    ModHost host;

    ModdedWorld() { host.attach(sim.world()); }
    ~ModdedWorld() { host.unloadAll(); }

    World& world() { return sim.world(); }

    int load(const TempMods& mods, ModHostOptions options = {}) {
        options.modsDirectory = mods.path();
        return host.loadAll(options);
    }

    void run(TickCount ticks) {
        for (TickCount i = 0; i < ticks; ++i) {
            sim.tick();
            world().bus.clearFrameEvents();
        }
    }
};

}  // namespace

// --- the sandbox ----------------------------------------------------------------
// Written as a mod that is trying to get out, because that is the only version of
// this test that means anything.

TEST_CASE("a mod cannot reach the filesystem, the OS, or arbitrary bytecode") {
    TempMods mods;
    mods.add("escapee", R"LUA(
        local found = {}
        for _, name in ipairs({"io", "os", "debug", "package", "require", "dofile",
                               "loadfile", "load", "loadstring", "arg"}) do
            if name == "os" then
                -- os survives as a single shimmed function; anything else on it is
                -- what we care about.
                if os.execute or os.remove or os.getenv or os.exit or os.time then
                    found[#found + 1] = "os." .. name
                end
            elseif _G[name] ~= nil then
                found[#found + 1] = name
            end
        end
        if string.dump then found[#found + 1] = "string.dump" end
        if math.random then found[#found + 1] = "math.random" end
        if math.randomseed then found[#found + 1] = "math.randomseed" end

        strikers.state.escapes = #found
        strikers.state.checked = 1
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 1);

    double escapes = -1.0;
    double checked = 0.0;
    REQUIRE(world.host.stateNumber("escapee", "checked", checked));
    REQUIRE(world.host.stateNumber("escapee", "escapes", escapes));
    CHECK(escapes == 0.0);
}

TEST_CASE("os.clock reports simulation time, not wall time") {
    // Left in place because mods legitimately time their own work, but pointed at
    // the tick clock: wall time inside a tick is a desync waiting to happen.
    TempMods mods;
    mods.add("clockwatcher", R"LUA(
        strikers.state.at_load = os.clock()
        strikers.timer.after(120, function() strikers.state.later = os.clock() end)
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 1);
    world.run(130);

    double atLoad = -1.0;
    double later = -1.0;
    REQUIRE(world.host.stateNumber("clockwatcher", "at_load", atLoad));
    REQUIRE(world.host.stateNumber("clockwatcher", "later", later));
    CHECK(atLoad == doctest::Approx(0.0));
    CHECK(later == doctest::Approx(2.0).epsilon(0.05));  // 120 ticks at 60 Hz
}

TEST_CASE("a mod that exhausts its memory quota fails alone") {
    TempMods mods;
    mods.add("hog", R"LUA(
        local blocks = {}
        local ok = pcall(function()
            for i = 1, 1000000 do blocks[i] = string.rep("x", 4096) end
        end)
        strikers.state.survived_denial = ok and 0 or 1
    )LUA");

    ModdedWorld world;
    ModHostOptions options;
    options.limits.memoryBytes = 2u * 1024u * 1024u;
    options.limits.instructionBudget = 0;  // isolate the memory limit
    REQUIRE(world.load(mods, options) == 1);

    // The allocation was refused as an ordinary Lua error rather than taking the
    // process with it, and the mod is still there to be asked about it.
    double denied = 0.0;
    REQUIRE(world.host.stateNumber("hog", "survived_denial", denied));
    CHECK(denied == 1.0);
}

// --- budgets and isolation ------------------------------------------------------

TEST_CASE("a mod stuck in a loop is suspended and the match carries on") {
    TempMods mods;
    mods.add("spinner", R"LUA(
        strikers.state.ticks = 0
        strikers.timer.every(1, function()
            strikers.state.ticks = (strikers.state.ticks or 0) + 1
            local x = 0
            while true do x = x + 1 end
        end)
    )LUA");
    mods.add("healthy", R"LUA(
        strikers.state.ticks = 0
        strikers.timer.every(1, function()
            strikers.state.ticks = (strikers.state.ticks or 0) + 1
        end)
    )LUA");

    ModdedWorld world;
    ModHostOptions options;
    options.limits.instructionBudget = 20000;
    options.suspensionTicks = 30;
    options.strikesBeforeDisable = 100;  // keep it suspending rather than disabling
    REQUIRE(world.load(mods, options) == 2);

    world.run(90);

    // The healthy mod ran every tick it was given.
    double healthyTicks = 0.0;
    REQUIRE(world.host.stateNumber("healthy", "ticks", healthyTicks));
    CHECK(healthyTicks > 60.0);

    // The spinner got a handful of attempts, not ninety: each overrun costs it a
    // suspension.
    double spinnerTicks = 0.0;
    REQUIRE(world.host.stateNumber("spinner", "ticks", spinnerTicks));
    CHECK(spinnerTicks < 10.0);
    CHECK(spinnerTicks > 0.0);

    bool sawSuspension = false;
    for (const ModStatus& status : world.host.status()) {
        if (status.id == "spinner") sawSuspension = status.strikes > 0;
    }
    CHECK(sawSuspension);
}

TEST_CASE("repeated failures disable a mod instead of letting it flap forever") {
    TempMods mods;
    mods.add("flapper", R"LUA(
        strikers.timer.every(1, function() error("this mod is broken") end)
    )LUA");

    ModdedWorld world;
    ModHostOptions options;
    options.strikesBeforeDisable = 3;
    options.suspensionTicks = 1;
    REQUIRE(world.load(mods, options) == 1);

    world.run(30);

    const std::vector<ModStatus> status = world.host.status();
    REQUIRE(status.size() == 1);
    CHECK(status[0].disabled);
    CHECK(status[0].strikes >= 3);
    CHECK(status[0].lastError.find("this mod is broken") != std::string::npos);
}

TEST_CASE("one mod's error never reaches another") {
    TempMods mods;
    mods.add("rogue", R"LUA(
        strikers.events.subscribe("OnKickoff", function() error("boom") end)
    )LUA");
    mods.add("bystander", R"LUA(
        strikers.state.kickoffs = 0
        strikers.events.subscribe("OnKickoff", function()
            strikers.state.kickoffs = (strikers.state.kickoffs or 0) + 1
        end)
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 2);

    spawnMatchScene(world.world(), 0);
    world.run(300);

    double kickoffs = 0.0;
    REQUIRE(world.host.stateNumber("bystander", "kickoffs", kickoffs));
    CHECK(kickoffs >= 1.0);
}

// --- events ---------------------------------------------------------------------

TEST_CASE("a mod sees catalog events with their payloads") {
    TempMods mods;
    mods.add("watcher", R"LUA(
        strikers.state.tackles = 0
        strikers.state.slides = 0
        strikers.events.subscribe("OnTackle", function(e)
            strikers.state.tackles = (strikers.state.tackles or 0) + 1
            if e.kind == "slide" then
                strikers.state.slides = (strikers.state.slides or 0) + 1
            end
            if e.tackler ~= nil then strikers.state.saw_handle = 1 end
        end)
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 1);

    spawnMatchScene(world.world(), 0);
    world.run(60 * 60);

    double tackles = 0.0;
    REQUIRE(world.host.stateNumber("watcher", "tackles", tackles));
    CHECK(tackles > 0.0);

    double handles = 0.0;
    CHECK(world.host.stateNumber("watcher", "saw_handle", handles));
    CHECK(handles == 1.0);
}

TEST_CASE("subscribing to an event that does not exist is an error at the call") {
    // Rather than silently never firing, which is the kind of bug a modder cannot
    // debug from inside Lua.
    TempMods mods;
    mods.add("typo", R"LUA(
        local ok, err = pcall(function()
            strikers.events.subscribe("OnGoalie", function() end)
        end)
        strikers.state.rejected = ok and 0 or 1
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 1);

    double rejected = 0.0;
    REQUIRE(world.host.stateNumber("typo", "rejected", rejected));
    CHECK(rejected == 1.0);
}

TEST_CASE("unsubscribing stops the callbacks") {
    TempMods mods;
    mods.add("unsub", R"LUA(
        strikers.state.count = 0
        local id
        id = strikers.events.subscribe("OnKickoff", function()
            strikers.state.count = (strikers.state.count or 0) + 1
            strikers.events.unsubscribe(id)
        end)
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 1);
    spawnMatchScene(world.world(), 0);
    world.run(60 * 60);

    double count = 0.0;
    REQUIRE(world.host.stateNumber("unsub", "count", count));
    CHECK(count == 1.0);
}

// --- timers ---------------------------------------------------------------------

TEST_CASE("timers fire on simulation ticks") {
    TempMods mods;
    mods.add("clocks", R"LUA(
        strikers.state.once = 0
        strikers.state.repeats = 0
        strikers.timer.after(10, function() strikers.state.once = strikers.time.tick() end)
        strikers.timer.every(5, function()
            strikers.state.repeats = (strikers.state.repeats or 0) + 1
        end)
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 1);
    world.run(52);

    double once = 0.0;
    double repeats = 0.0;
    REQUIRE(world.host.stateNumber("clocks", "once", once));
    REQUIRE(world.host.stateNumber("clocks", "repeats", repeats));
    CHECK(once == doctest::Approx(10.0));
    CHECK(repeats == doctest::Approx(10.0));
}

TEST_CASE("a cancelled timer does not fire") {
    TempMods mods;
    mods.add("cancel", R"LUA(
        strikers.state.fired = 0
        local id = strikers.timer.after(20, function() strikers.state.fired = 1 end)
        strikers.timer.cancel(id)
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 1);
    world.run(40);

    double fired = -1.0;
    REQUIRE(world.host.stateNumber("cancel", "fired", fired));
    CHECK(fired == 0.0);
}

// --- deterministic randomness ----------------------------------------------------

TEST_CASE("a mod's RNG is seeded per mod and unaffected by other mods") {
    const auto firstDraw = [](bool withNeighbour) {
        TempMods mods;
        mods.add("drawer", R"LUA(
            strikers.state.roll = strikers.rng.range(1, 1000000)
        )LUA");
        if (withNeighbour) {
            mods.add("aardvark", "strikers.rng.range(1, 1000000)");
            mods.add("zebra", "strikers.rng.range(1, 1000000)");
        }

        ModdedWorld world;
        ModHostOptions options;
        options.seed = 0xABCDEF;
        REQUIRE(world.load(mods, options) == (withNeighbour ? 3 : 1));

        double roll = 0.0;
        REQUIRE(world.host.stateNumber("drawer", "roll", roll));
        return roll;
    };

    // Installing an unrelated mod must not shift the numbers this one draws, or a
    // replay would only reproduce with the same mod set installed.
    CHECK(firstDraw(false) == firstDraw(true));
}

TEST_CASE("the same seed gives the same numbers, a different seed does not") {
    const auto drawWithSeed = [](std::uint64_t seed) {
        TempMods mods;
        mods.add("dice", "strikers.state.roll = strikers.rng.range(1, 1000000)");
        ModdedWorld world;
        ModHostOptions options;
        options.seed = seed;
        REQUIRE(world.load(mods, options) == 1);
        double roll = 0.0;
        REQUIRE(world.host.stateNumber("dice", "roll", roll));
        return roll;
    };

    CHECK(drawWithSeed(1234) == drawWithSeed(1234));
    CHECK(drawWithSeed(1234) != drawWithSeed(5678));
}

// --- strikers.state ---------------------------------------------------------------

TEST_CASE("the state store refuses anything that could not be snapshotted") {
    // The rollback contract in one test (DESIGN.md 6.10). A function stored here
    // would survive locally and desync the moment the sim re-simulated a tick.
    TempMods mods;
    mods.add("hoarder", R"LUA(
        strikers.state.number = 42
        strikers.state.nested = { a = 1, b = { "x", "y" } }

        strikers.state.rejected = 0
        local function reject(fn)
            local ok = pcall(fn)
            if not ok then strikers.state.rejected = strikers.state.rejected + 1 end
        end
        reject(function() strikers.state.fn = function() end end)
        reject(function() strikers.state.co = coroutine.create(function() end) end)
        -- Nesting is bounded so a self-referential table cannot make validation
        -- recurse forever; the exact depth is not the contract, being finite is.
        local deep = { 1 }
        for _ = 1, 20 do deep = { deep } end
        reject(function() strikers.state.deep = deep end)
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 1);

    double number = 0.0;
    double rejected = 0.0;
    REQUIRE(world.host.stateNumber("hoarder", "number", number));
    REQUIRE(world.host.stateNumber("hoarder", "rejected", rejected));
    CHECK(number == 42.0);
    CHECK(rejected == 3.0);
}

TEST_CASE("the state store is budgeted") {
    TempMods mods;
    mods.add("filler", R"LUA(
        strikers.state.refused = 0
        local ok = pcall(function()
            for i = 1, 200 do
                strikers.state["block" .. i] = string.rep("x", 1024)
            end
        end)
        strikers.state.refused = ok and 0 or 1
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 1);

    double refused = 0.0;
    REQUIRE(world.host.stateNumber("filler", "refused", refused));
    CHECK(refused == 1.0);
}
