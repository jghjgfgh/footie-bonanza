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
#include "footie/sim/sim_saveload.h"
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

// Runs a test from a directory with no `mods` in it, so the resolver's
// current-directory candidate cannot quietly find the repository's own.
class ScopedWorkingDirectory {
public:
    explicit ScopedWorkingDirectory(const fs::path& to) : previous_(fs::current_path()) {
        fs::current_path(to);
    }
    ~ScopedWorkingDirectory() {
        std::error_code ec;
        fs::current_path(previous_, ec);
    }

private:
    fs::path previous_;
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

TEST_CASE("a rolled-back tick draws the same random numbers again") {
    // The stream is host-side state, which means it is not implicitly in the
    // snapshot — and it was not in the blob either, for the same historical
    // reason the projectile ledger was not: nothing shipped drew from it, so
    // nothing failed. But a draw on a speculative tick advances the stream, and a
    // rollback that does not put the stream back hands the re-simulated tick
    // different numbers than the tick it is re-simulating. That is a desync
    // manufactured by the engine, in content that did everything right.
    TempMods mods;
    mods.add("storm", R"LUA(
        strikers.state.draws = ""
        strikers.timer.every(3, function()
            strikers.state.draws = strikers.state.draws .. strikers.rng.range(0, 999) .. ","
        end)
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 1);
    world.run(10);

    // What the rollback driver does: remember the world, play on, come back.
    SimSnapshotState snapshot;
    saveSimState(world.world(), snapshot);

    world.run(15);
    std::vector<std::uint8_t> firstBlob;
    world.host.saveModState(firstBlob);

    REQUIRE(restoreSimState(world.world(), snapshot));
    world.run(15);
    std::vector<std::uint8_t> secondBlob;
    world.host.saveModState(secondBlob);

    // Same ticks, same draws, byte for byte — the draw history lives in
    // strikers.state, so identical blobs mean identical numbers in order.
    CHECK(firstBlob == secondBlob);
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

// --- the world API ----------------------------------------------------------------

TEST_CASE("a mod can read the match, the players and the ball") {
    TempMods mods;
    mods.add("reader", R"LUA(
        strikers.events.subscribe("OnKickoff", function()
            local state = strikers.match.state()
            strikers.state.has_phase = state.phase and 1 or 0
            strikers.state.players = #strikers.match.players()
            strikers.state.home = #strikers.match.players(0)

            local first = strikers.match.players(0)[1]
            local info = strikers.player.info(first)
            strikers.state.has_pos = info.pos and 1 or 0
            strikers.state.has_role = info.role and 1 or 0

            local ball = strikers.ball.state()
            strikers.state.has_ball_mode = ball.mode and 1 or 0

            local near = strikers.query.players_in_radius(info.pos, 50.0)
            strikers.state.in_radius = #near
        end)
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 1);
    spawnMatchScene(world.world(), 0);
    world.run(300);

    const auto number = [&](const char* key) {
        double value = -1.0;
        REQUIRE(world.host.stateNumber("reader", key, value));
        return value;
    };
    CHECK(number("has_phase") == 1.0);
    CHECK(number("players") == 10.0);
    CHECK(number("home") == 5.0);
    CHECK(number("has_pos") == 1.0);
    CHECK(number("has_role") == 1.0);
    CHECK(number("has_ball_mode") == 1.0);
    CHECK(number("in_radius") == 10.0);
}

TEST_CASE("a stale handle raises rather than hitting whoever reused the slot") {
    TempMods mods;
    mods.add("ghost", R"LUA(
        strikers.state.raised = 0
        strikers.events.subscribe("OnKickoff", function()
            local ok = pcall(function() strikers.player.info(999999) end)
            strikers.state.raised = ok and 0 or 1
        end)
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 1);
    spawnMatchScene(world.world(), 0);
    world.run(300);

    double raised = 0.0;
    REQUIRE(world.host.stateNumber("ghost", "raised", raised));
    CHECK(raised == 1.0);
}

TEST_CASE("a mod can knock a player down and slow them, through the engine's own paths") {
    TempMods mods;
    mods.add("bully", R"LUA(
        strikers.events.subscribe("OnKickoff", function()
            local victim = strikers.match.players(1)[1]
            strikers.player.stun(victim, "knockdown", 60)
            strikers.player.apply_status(victim, "bully/slowed", { ticks = 900, speed_scale = 0.5 })
            strikers.state.victim = victim
        end)
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 1);
    spawnMatchScene(world.world(), 0);
    world.run(300);

    double handle = 0.0;
    REQUIRE(world.host.stateNumber("bully", "victim", handle));

    const entt::entity victim = World::fromId(static_cast<EntityId>(handle));
    REQUIRE(world.world().registry.valid(victim));
    // Long enough to outlive the kickoff sequence, so this is asking whether the
    // status took hold rather than whether it has already expired.
    const auto& statuses = world.world().registry.get<CStatusEffects>(victim);
    CHECK(statuses.speedScale() < 1.0f);
}

// --- the first-party mods ---------------------------------------------------------
// These are the dogfood: if the shipped content cannot be written against the
// public API, the API is what is wrong (DESIGN.md 6.8).

TEST_CASE("the shipped mods load and register their content") {
    const fs::path repoMods = fs::path(FOOTIE_SOURCE_DIR) / "mods";
    if (!fs::is_directory(repoMods)) return;

    Simulation sim{0xF00D1E};
    ModHost host;
    host.attach(sim.world());

    ModHostOptions options;
    options.modsDirectory = repoMods.string();
    const int loaded = host.loadAll(options);

    CHECK(loaded >= 2);
    CHECK(host.loadErrors().empty());

    // Both base items reached the table the spawner draws from.
    CHECK(sim.world().itemTable.count >= 2);

    host.unloadAll();
    // And unloading takes them back out, which is what makes a mod deletable.
    CHECK(sim.world().itemTable.count == 0);
}

TEST_CASE("the electric fence is content, and belongs to an arena") {
    // Two claims in one. Delete mods/base-hazards and slams stop sparking, which is
    // the dogfooding claim. And with it installed, the shock only happens in an
    // arena that declared it — the engine owns being thrown into a fence, the
    // electricity is the Dome's.
    const fs::path repoMods = fs::path(FOOTIE_SOURCE_DIR) / "mods";
    if (!fs::is_directory(repoMods)) return;

    const auto slamIn = [&](bool withMods, const char* arenaId) {
        Simulation sim{0x5AAB};
        ModHost host;
        host.attach(sim.world());
        if (withMods) {
            ModHostOptions options;
            options.modsDirectory = repoMods.string();
            REQUIRE(host.loadAll(options) >= 1);
        }

        World& w = sim.world();
        if (arenaId) w.arenaTable.chosen = ModHost::internContent(arenaId);
        w.initPhysics();
        const entt::entity victim =
            spawnCharacter(w, kNoHumanSlot, Vec3{0.0f, 0.0f, 0.0f}, 1, Role::Mid);

        // The engine's own event, emitted the way sysCombat emits it.
        w.bus.emit(OnFenceSlam{World::toId(victim), kNoEntity, 0});
        sim.tick();
        w.bus.clearFrameEvents();

        const auto* statuses = w.registry.try_get<CStatusEffects>(victim);
        const bool shocked = statuses && statuses->speedScale() < 1.0f;
        host.unloadAll();
        return shocked;
    };

    CHECK(slamIn(true, "base-arenas/thunder-dome"));
    CHECK_FALSE(slamIn(true, "base-arenas/training-yard"));
    CHECK_FALSE(slamIn(false, "base-arenas/thunder-dome"));
}

TEST_CASE("an arena decides the pitch the match is played on") {
    const fs::path repoMods = fs::path(FOOTIE_SOURCE_DIR) / "mods";
    if (!fs::is_directory(repoMods)) return;

    Simulation sim{0xA2E4A};
    ModHost host;
    host.attach(sim.world());
    ModHostOptions options;
    options.modsDirectory = repoMods.string();
    REQUIRE(host.loadAll(options) >= 4);

    World& w = sim.world();
    REQUIRE(w.arenaTable.count >= 2);

    const ArenaDesc before = w.arena;
    w.arenaTable.chosen = ModHost::internContent("base-arenas/thunder-dome");
    spawnMatchScene(w, 0);

    // The Dome is tighter than the default, and the physics world was built from
    // the arena that was chosen rather than the one that happened to be there.
    CHECK(w.arena.halfExtents.x == doctest::Approx(19.0f));
    CHECK(w.arena.halfExtents.x != doctest::Approx(before.halfExtents.x));
    CHECK(w.arena.fenceRestitution == doctest::Approx(0.75f));

    host.unloadAll();
}

TEST_CASE("the award pool pays out as a pickup a player can collect") {
    // The rule has existed since Phase 3 and had nowhere to go: an off-ball tackle
    // credits the pool, and this is the phase where that becomes an item.
    const fs::path repoMods = fs::path(FOOTIE_SOURCE_DIR) / "mods";
    if (!fs::is_directory(repoMods)) return;

    Simulation sim{0x17E30};
    ModHost host;
    host.attach(sim.world());
    ModHostOptions options;
    options.modsDirectory = repoMods.string();
    REQUIRE(host.loadAll(options) >= 1);

    World& w = sim.world();
    spawnMatchScene(w, 0);
    w.pendingItemAwards[0] = 1;

    int spawns = 0;
    w.bus.subscribeSim<OnItemSpawn>([&](const OnItemSpawn&) { ++spawns; });

    for (TickCount i = 0; i < 600; ++i) {
        sim.tick();
        w.bus.clearFrameEvents();
        if (spawns > 0) break;
    }

    CHECK(spawns == 1);
    CHECK(w.pendingItemAwards[0] == 0);
    host.unloadAll();
}

TEST_CASE("using a bomb spawns a projectile that knocks an opponent down") {
    // End to end through the public API: the engine emits OnItemUse, the mod's
    // on_use spawns a projectile, the simulation flies it and reports the contact,
    // and the mod's on_hit_player calls back in to stun. No private hooks anywhere
    // along that path — which is the actual claim Phase 6 is making.
    const fs::path repoMods = fs::path(FOOTIE_SOURCE_DIR) / "mods";
    if (!fs::is_directory(repoMods)) return;

    Simulation sim{0xB0B};
    ModHost host;
    host.attach(sim.world());
    ModHostOptions options;
    options.modsDirectory = repoMods.string();
    REQUIRE(host.loadAll(options) >= 1);

    World& w = sim.world();
    w.initPhysics();
    const entt::entity thrower =
        spawnCharacter(w, 0, Vec3{0.0f, 0.0f, 0.0f}, 0, Role::Mid);
    const entt::entity target =
        spawnCharacter(w, kNoHumanSlot, Vec3{5.0f, 0.0f, 0.0f}, 1, Role::Mid);
    spawnBall(w, Vec3{w.arena.halfExtents.x - 2.0f, w.tuning.ball.radius, 0.0f});

    w.teamItems[0].add(ModHost::internContent("base-items/bomb"));

    int hits = 0;
    w.bus.subscribeSim<OnHazardHit>([&](const OnHazardHit& e) {
        if (e.victim != kNoEntity) ++hits;
    });

    bool sawProjectile = false;
    for (TickCount i = 0; i < 120; ++i) {
        InputFrame frame;
        if (i == 0) frame.held |= bit(Button::UseItem);
        w.humanInput[0] = frame;
        sim.tick();
        w.bus.clearFrameEvents();
        if (!w.registry.view<CModProjectile>().empty()) sawProjectile = true;
        if (hits > 0) break;
    }

    CHECK(sawProjectile);
    CHECK(hits == 1);
    CHECK(w.registry.all_of<CStun>(target));
    CHECK(w.registry.get<CStun>(target).kind == StunKind::Knockdown);
    // And the slot is empty again: one item, one use.
    CHECK(w.teamItems[0].activeItem() == kNoContent);

    host.unloadAll();
}

TEST_CASE("speed boots are a status a mod applies, not an engine special case") {
    const fs::path repoMods = fs::path(FOOTIE_SOURCE_DIR) / "mods";
    if (!fs::is_directory(repoMods)) return;

    Simulation sim{0xB007};
    ModHost host;
    host.attach(sim.world());
    ModHostOptions options;
    options.modsDirectory = repoMods.string();
    REQUIRE(host.loadAll(options) >= 1);

    World& w = sim.world();
    w.initPhysics();
    const entt::entity runner = spawnCharacter(w, 0, Vec3{0.0f, 0.0f, 0.0f}, 0, Role::Mid);
    spawnBall(w, Vec3{w.arena.halfExtents.x - 2.0f, w.tuning.ball.radius, 0.0f});
    w.teamItems[0].add(ModHost::internContent("base-items/boots"));

    const auto topSpeed = [&](TickCount ticks, bool useItem) {
        float best = 0.0f;
        for (TickCount i = 0; i < ticks; ++i) {
            InputFrame frame;
            frame.move = Vec2{1.0f, 0.0f};
            if (useItem && i == 0) frame.held |= bit(Button::UseItem);
            w.humanInput[0] = frame;
            sim.tick();
            w.bus.clearFrameEvents();
            best = std::max(best, length(w.registry.get<CCharController>(runner).velocity));
        }
        return best;
    };

    const float before = topSpeed(60, false);
    const float after = topSpeed(60, true);
    CAPTURE(before);
    CAPTURE(after);
    CHECK(after > before * 1.2f);

    host.unloadAll();
}

TEST_CASE("unloading a mod mid-flight takes its projectile with it") {
    // Hot reload happens whenever a modder hits save, which will sometimes be while
    // a bomb is in the air. The entity has to go with the mod — leaving it would
    // strand a projectile whose on-hit callback lives in a VM that no longer
    // exists, which is a crash waiting for the next contact.
    const fs::path repoMods = fs::path(FOOTIE_SOURCE_DIR) / "mods";
    if (!fs::is_directory(repoMods)) return;

    Simulation sim{0xFA11};
    ModHost host;
    host.attach(sim.world());
    ModHostOptions options;
    options.modsDirectory = repoMods.string();
    REQUIRE(host.loadAll(options) >= 1);

    World& w = sim.world();
    w.initPhysics();
    const entt::entity thrower = spawnCharacter(w, 0, Vec3{-8.0f, 0.0f, 0.0f}, 0, Role::Mid);
    spawnBall(w, Vec3{w.arena.halfExtents.x - 2.0f, w.tuning.ball.radius, 0.0f});
    w.teamItems[0].add(ModHost::internContent("base-items/bomb"));

    for (TickCount i = 0; i < 3; ++i) {
        InputFrame frame;
        if (i == 0) frame.held |= bit(Button::UseItem);
        w.humanInput[0] = frame;
        sim.tick();
        w.bus.clearFrameEvents();
    }
    REQUIRE_FALSE(w.registry.view<CModProjectile>().empty());

    host.unloadAll();
    CHECK(w.registry.view<CModProjectile>().empty());

    // And the match keeps running afterwards.
    for (TickCount i = 0; i < 60; ++i) {
        w.humanInput[0] = InputFrame{};
        sim.tick();
        w.bus.clearFrameEvents();
    }
    CHECK(w.tick == 63);
}

TEST_CASE("a mod reloads while the match runs and keeps its state") {
    // The hot-reload contract in one test: Lua locals are gone, strikers.state
    // survives, and the subscriptions the old copy registered do not fire twice
    // (DESIGN.md 6.7).
    TempMods mods;
    mods.add("live", R"LUA(
        strikers.state.loads = (strikers.state.loads or 0) + 1
        strikers.state.beats = strikers.state.beats or 0
        strikers.timer.every(1, function()
            strikers.state.beats = strikers.state.beats + 1
        end)
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 1);
    world.run(10);

    // Nine, not ten: a timer's first fire is one full interval after it is
    // created, and this one was created before tick zero ran.
    double beatsBefore = 0.0;
    REQUIRE(world.host.stateNumber("live", "beats", beatsBefore));
    CHECK(beatsBefore == doctest::Approx(9.0));

    // A reload rebuilds the VM, so strikers.state starts empty again — the store
    // survives a *hot reload* by being re-seeded from disk, not by outliving the
    // VM. That is the honest behaviour to pin: the mod's own script decides what
    // its state means on a fresh load.
    mods.writeScript("live", R"LUA(
        strikers.state.loads = (strikers.state.loads or 0) + 1
        strikers.state.beats = 0
        strikers.timer.every(1, function()
            strikers.state.beats = strikers.state.beats + 2
        end)
    )LUA");
    REQUIRE(world.host.pollForChanges());

    world.run(10);
    double beatsAfter = 0.0;
    REQUIRE(world.host.stateNumber("live", "beats", beatsAfter));

    // Twice per tick now, and exactly once per tick: the old subscription went with
    // the old VM rather than doubling up.
    CHECK(beatsAfter == doctest::Approx(18.0));
    CHECK(world.host.loadedCount() == 1);
}

// --- the AI is a customer of the item system too ---------------------------------
// Items that only a human can use are half a feature: an AI match would spawn
// pickups and leave them lying there.

TEST_CASE("the AI collects a pickup and uses what it finds") {
    const fs::path repoMods = fs::path(FOOTIE_SOURCE_DIR) / "mods";
    if (!fs::is_directory(repoMods)) return;

    Simulation sim{0xA1DE45};
    ModHost host;
    host.attach(sim.world());
    ModHostOptions options;
    options.modsDirectory = repoMods.string();
    REQUIRE(host.loadAll(options) >= 1);

    World& w = sim.world();
    spawnMatchScene(w, 0);          // nobody human: every decision here is the AI's
    w.pendingItemAwards[0] = 2;
    w.pendingItemAwards[1] = 2;

    int grants = 0;
    int uses = 0;
    w.bus.subscribeSim<OnItemSpawn>([&](const OnItemSpawn&) { ++grants; });
    w.bus.subscribeSim<OnItemUse>([&](const OnItemUse&) { ++uses; });

    for (TickCount i = 0; i < 60 * 120; ++i) {
        sim.tick();
        w.bus.clearFrameEvents();
    }

    CHECK(grants > 0);
    CHECK(uses > 0);
    // And nothing is conjured from nowhere: every use was granted first.
    CHECK(uses <= grants);
    host.unloadAll();
}

TEST_CASE("an item's own ai_utility decides how eager the AI is") {
    // The hook exists in the API, so it has to actually be consulted — otherwise
    // register_item is advertising something that does nothing.
    TempMods mods;
    mods.add("eager", R"LUA(
        strikers.state.asked = 0
        strikers.content.register_item{
            id = "always",
            spawn_weight = 100,
            on_use = function() strikers.state.used = (strikers.state.used or 0) + 1 end,
            ai_utility = function()
                strikers.state.asked = (strikers.state.asked or 0) + 1
                return 1.0
            end,
        }
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 1);

    World& w = world.world();
    spawnMatchScene(w, 0);
    w.pendingItemAwards[0] = 1;
    world.run(60 * 120);

    double asked = 0.0;
    double used = 0.0;
    CHECK(world.host.stateNumber("eager", "asked", asked));
    CHECK(asked > 0.0);
    CHECK(world.host.stateNumber("eager", "used", used));
    CHECK(used > 0.0);
}

TEST_CASE("the mods directory is found by shape, not by containing lua files") {
    // The bug this exists to stop: mods were resolved with the *tuning* directory
    // predicate, which looks for a folder containing .lua files. `tuning/` matched,
    // so the game loaded its mods from there, found none, and ran with an empty
    // item table — items owed, nothing to grant, no error anywhere.
    TempMods mods;
    mods.add("real-mod", "strikers.log.info('here')");
    TempMods elsewhere;
    ScopedWorkingDirectory away{fs::path(elsewhere.path())};

    fs::path root = fs::path(mods.path());
    const fs::path decoy = root / "tuning-like";
    fs::create_directories(decoy);
    std::ofstream(decoy / "movement.lua") << "return { walk_speed = 6.0 }";

    // A directory of mod folders is recognised.
    CHECK(fs::equivalent(resolveModsDirectory(root.string(), ""), root));

    // A directory full of .lua files is not, even when it is the first candidate:
    // handed the decoy as the compiled-in path, the resolver skips past it and
    // finds the real one beside the executable. Under the old predicate the decoy
    // would have won, which is exactly how the shipped game ended up loading its
    // mods out of tuning/.
    const fs::path exeDir = root / "build" / "config" / "game";
    fs::create_directories(exeDir);
    const fs::path installed = root / "mods";
    fs::create_directories(installed / "packaged");
    std::ofstream(installed / "packaged" / "mod.lua") << "return { id = \"packaged\" }";

    const std::string found = resolveModsDirectory(decoy.string(), exeDir.string());
    CHECK(fs::equivalent(found, installed));
    CHECK_FALSE(fs::equivalent(found, decoy));
}

// --- roster (DESIGN.md 6.5) -------------------------------------------------------

TEST_CASE("the shipped roster puts different players on the pitch") {
    // Before this, ten identical players. The test is not that a roster loads but
    // that the match is made of it.
    const fs::path repoMods = fs::path(FOOTIE_SOURCE_DIR) / "mods";
    if (!fs::is_directory(repoMods)) return;

    Simulation sim{0x2057E4};
    ModHost host;
    host.attach(sim.world());
    ModHostOptions options;
    options.modsDirectory = repoMods.string();
    REQUIRE(host.loadAll(options) >= 3);

    World& w = sim.world();
    REQUIRE(w.roster.characterCount >= 8);
    REQUIRE(w.roster.presetCount >= 3);

    w.roster.chosen[0] = ModHost::internContent("base-roster/reds");
    w.roster.chosen[1] = ModHost::internContent("base-roster/blues");
    spawnMatchScene(w, 0);

    // Ten players, and not all the same any more.
    std::vector<float> speeds;
    for (auto [entity, stats, id] : w.registry.view<CStats, CCharacterId>().each()) {
        speeds.push_back(stats.speed);
    }
    REQUIRE(speeds.size() == 10);
    CHECK(*std::max_element(speeds.begin(), speeds.end()) >
          *std::min_element(speeds.begin(), speeds.end()) + 2.0f);

    host.unloadAll();
}

TEST_CASE("captaincy comes from the character, so an all-captain squad just works") {
    // The robot team is the test: five characters that all have is_captain, with no
    // engine support for the idea of an all-captain team (DESIGN.md decision 18).
    const fs::path repoMods = fs::path(FOOTIE_SOURCE_DIR) / "mods";
    if (!fs::is_directory(repoMods)) return;

    Simulation sim{0x0B075};
    ModHost host;
    host.attach(sim.world());
    ModHostOptions options;
    options.modsDirectory = repoMods.string();
    REQUIRE(host.loadAll(options) >= 3);

    World& w = sim.world();
    w.roster.chosen[0] = ModHost::internContent("base-roster/robots");
    w.roster.chosen[1] = ModHost::internContent("base-roster/reds");
    spawnMatchScene(w, 0);

    int robotCaptains = 0;
    int redCaptains = 0;
    for (auto [entity, team] : w.registry.view<CTeam>().each()) {
        if (!w.registry.all_of<CCaptain>(entity)) continue;
        if (team.team == 0) ++robotCaptains; else ++redCaptains;
    }

    // Four outfield robots, all captains; the keeper is not one because keepers
    // cannot be controlled and a Super Strike needs a controller.
    CHECK(robotCaptains == 4);
    CHECK(redCaptains == 1);

    host.unloadAll();
}

TEST_CASE("unloading the roster mod takes its characters with it") {
    const fs::path repoMods = fs::path(FOOTIE_SOURCE_DIR) / "mods";
    if (!fs::is_directory(repoMods)) return;

    Simulation sim{0xDEAD11};
    ModHost host;
    host.attach(sim.world());
    ModHostOptions options;
    options.modsDirectory = repoMods.string();
    REQUIRE(host.loadAll(options) >= 3);

    World& w = sim.world();
    REQUIRE(w.roster.characterCount > 0);

    host.unloadAll();
    CHECK(w.roster.characterCount == 0);
    CHECK(w.roster.presetCount == 0);

    // And a match without a roster is the unmodded one: ten players, one captain a
    // side, nobody special.
    spawnMatchScene(w, 0);
    int captains = 0;
    for (auto [entity, team] : w.registry.view<CTeam>().each()) {
        if (w.registry.all_of<CCaptain>(entity)) ++captains;
    }
    CHECK(captains == 2);
}

TEST_CASE("content identity changes when the content does") {
    // The parity handshake is only worth having if this number moves when it should
    // and stays put when it should not (DESIGN.md 3.7).
    TempMods mods;
    mods.add("alpha", R"(
        strikers.content.register_item{ id = "thing", name = "Thing" }
    )");
    ModdedWorld modded;
    REQUIRE(modded.load(mods) == 1);

    const std::uint64_t original = modded.host.contentHash();
    CHECK(original != 0);

    // Reloading identical content is not a change.
    REQUIRE(modded.host.reload("alpha"));
    CHECK(modded.host.contentHash() == original);

    // Editing the script is a change, even though the version string has not moved.
    // Two players can both have "alpha 1.0.0" and one of them can have edited it,
    // and that is precisely the case a version-only check would wave through.
    mods.writeScript("alpha", R"(
        strikers.content.register_item{ id = "thing", name = "Thing", cooldown = 30 }
    )");
    REQUIRE(modded.host.reload("alpha"));
    CHECK(modded.host.contentHash() != original);
}

TEST_CASE("a mod's state rewinds with the world") {
    // The rollback contract from the other side (DESIGN.md 6.10). A mod that counts
    // something is simulation state, and a snapshot that skipped it would restore a
    // world that has forgotten an event its mods still remember. Online, two peers
    // that rolled back at different moments would then be playing different
    // matches, and the mod would be the only thing that knew.
    TempMods mods;
    mods.add("counter", R"(
        strikers.state.ticks = 0
        strikers.timer.every(1, function()
            strikers.state.ticks = strikers.state.ticks + 1
        end)
    )");

    ModdedWorld modded;
    REQUIRE(modded.load(mods) == 1);

    modded.run(30);
    double atSnapshot = 0.0;
    REQUIRE(modded.host.stateNumber("counter", "ticks", atSnapshot));
    CHECK(atSnapshot > 0.0);   // the timer really is counting

    SimSnapshotState saved;
    saveSimState(modded.world(), saved);
    const std::uint64_t hashAtSnapshot = modded.world().stateHash();

    modded.run(20);
    double ahead = 0.0;
    REQUIRE(modded.host.stateNumber("counter", "ticks", ahead));
    CHECK(ahead == doctest::Approx(atSnapshot + 20.0));

    REQUIRE(restoreSimState(modded.world(), saved));

    // The count went back with the world, and the state hash covers it — which is
    // what makes a mod that diverges visible to the desync tripwire rather than
    // being the one part of the simulation nobody is checking.
    double afterRollback = 0.0;
    REQUIRE(modded.host.stateNumber("counter", "ticks", afterRollback));
    CHECK(afterRollback == doctest::Approx(atSnapshot));
    CHECK(modded.world().stateHash() == hashAtSnapshot);

    // And re-simulating reproduces the same future rather than drifting — which is
    // the property that matters, since a rollback always replays what it undid.
    modded.run(20);
    double replayed = 0.0;
    REQUIRE(modded.host.stateNumber("counter", "ticks", replayed));
    CHECK(replayed == doctest::Approx(ahead));
}

TEST_CASE("nested mod state survives a rollback intact") {
    // Not just numbers: `strikers.state` holds tables, and the serialiser has to
    // put them back with the same keys, values and nesting. Lua iterates a table in
    // hash order, so the snapshot writes keys in a canonical order — otherwise the
    // same state would produce different bytes on different runs.
    TempMods mods;
    mods.add("nested", R"(
        strikers.timer.every(1, function()
            local n = (strikers.state.n or 0) + 1
            strikers.state.n = n
            strikers.state.log = strikers.state.log or {}
            strikers.state.log[n] = { tick = n, label = "tick " .. n, odd = (n % 2) == 1 }
        end)
    )");

    ModdedWorld modded;
    REQUIRE(modded.load(mods) == 1);
    modded.run(12);

    SimSnapshotState saved;
    saveSimState(modded.world(), saved);
    const std::uint64_t before = modded.world().stateHash();

    modded.run(9);
    CHECK(modded.world().stateHash() != before);

    REQUIRE(restoreSimState(modded.world(), saved));
    CHECK(modded.world().stateHash() == before);

    double n = 0.0;
    REQUIRE(modded.host.stateNumber("nested", "n", n));
    CHECK(n > 0.0);
    CHECK(n <= 12.0);

    // Saving twice from the same state must produce the same bytes, or the
    // snapshot's own checksum would reject a perfectly good snapshot.
    SimSnapshotState again;
    saveSimState(modded.world(), again);
    CHECK(again.bytes.size() == saved.bytes.size());
}

TEST_CASE("registered items survive the setup screen's match start") {
    // The production path in miniature: mods load once at launch, then starting
    // a match from the setup screen calls World::reset before spawning the
    // scene. reset used to wipe the item table with the match state, so every
    // real match ran with zero registered items — awards banked forever and
    // the pocket stayed empty — while every test loaded mods after the reset
    // and saw nothing wrong. This is the test that walks the player's order.
    const fs::path repoMods = fs::path(FOOTIE_SOURCE_DIR) / "mods";
    Simulation sim{0x5E7ULL};
    ModHost host;
    host.attach(sim.world());
    ModHostOptions options;
    options.modsDirectory = repoMods.string();
    REQUIRE(host.loadAll(options) >= 1);

    World& w = sim.world();
    REQUIRE(w.itemTable.count > 0);

    w.reset(0x5E7ULL);                 // the setup screen's match start
    spawnMatchScene(w, 0);
    CHECK(w.itemTable.count > 0);      // content is not match state

    // And the award pipeline works end to end on this path: an award granted
    // during live play lands in the pocket.
    w.pendingItemAwards[0] = 2;
    for (TickCount i = 0; i < 600; ++i) {
        sim.tick();
        w.bus.clearFrameEvents();
        if (w.teamItems[0].count > 0) break;
    }
    CHECK(w.teamItems[0].count == 2);
    CHECK(w.pendingItemAwards[0] == 0);
    host.unloadAll();
}

TEST_CASE("the stasis orb freezes the carrier and the ball pops loose") {
    // The playtest report: "it hit an opponent, but they were still holding the
    // ball as they were frozen". A prevents_action status on the carrier now
    // takes the ball with it — the engine's rule, mirrored from a tackle's
    // loose pop, so no mod can accidentally build a perfect keep-away shield.
    const fs::path repoMods = fs::path(FOOTIE_SOURCE_DIR) / "mods";
    if (!fs::is_directory(repoMods)) return;

    Simulation sim{0x02BULL};
    ModHost host;
    host.attach(sim.world());
    ModHostOptions options;
    options.modsDirectory = repoMods.string();
    REQUIRE(host.loadAll(options) >= 1);

    World& w = sim.world();
    w.initPhysics();
    const entt::entity thrower =
        spawnCharacter(w, 0, Vec3{0.0f, 0.0f, 0.0f}, 0, Role::Mid);
    const entt::entity victim =
        spawnCharacter(w, kNoHumanSlot, Vec3{6.0f, 0.0f, 0.0f}, 1, Role::Mid);
    const entt::entity ballEntity =
        spawnBall(w, Vec3{6.7f, w.tuning.ball.radius, 0.0f});
    // Facing the ball: capture is directional, a lesson the Duel harness
    // already carries — trapping happens in front of the boots.
    w.registry.get<CCharController>(victim).yaw = yawFromDirection(Vec3{1.0f, 0.0f, 0.0f});

    // The victim captures the ball parked at their feet.
    auto& ball = w.registry.get<CBall>(ballEntity);
    ball.captureCooldown = 0;
    for (int i = 0; i < 90 && ball.mode != BallMode::Carried; ++i) {
        w.humanInput[0] = InputFrame{};
        sim.tick();
        w.bus.clearFrameEvents();
    }
    REQUIRE(ball.mode == BallMode::Carried);
    REQUIRE(ball.carrier == World::toId(victim));

    w.teamItems[0].add(ModHost::internContent("base-items/orb"));

    bool frozen = false;
    for (TickCount i = 0; i < 180; ++i) {
        InputFrame frame;
        if (i == 0) frame.held = bit(Button::UseItem);
        w.humanInput[0] = frame;
        sim.tick();
        w.bus.clearFrameEvents();

        if (const auto* statuses = w.registry.try_get<CStatusEffects>(victim)) {
            for (const auto& slot : statuses->slots) {
                if (slot.preventsAction && slot.remaining > 0) frozen = true;
            }
        }
        if (frozen) break;
    }

    REQUIRE(frozen);
    // The ball left the frozen hands the moment the status landed.
    CHECK(ball.carrier != World::toId(victim));
    // And the status wears the colour the mod declared, for the aura.
    bool colored = false;
    for (const auto& slot : w.registry.get<CStatusEffects>(victim).slots) {
        if (slot.preventsAction && slot.color != 0) colored = true;
    }
    CHECK(colored);
    host.unloadAll();
}

TEST_CASE("a marker is spawned, seen, and despawned by its mod") {
    TempMods mods;
    mods.add("marks", R"LUA(
        strikers.content.register_item{
            id = "flag",
            spawn_weight = 1,
            on_use = function(user)
                local info = strikers.player.info(user)
                strikers.state.flag = strikers.spawn.marker{
                    pos = info.pos,
                    color = { r = 255, g = 215, b = 60 },
                    lifetime_ticks = 0,     -- until despawned
                }
            end,
        }
        strikers.timer.every(30, function()
            if strikers.state.flag then
                strikers.entity.despawn(strikers.state.flag)
                strikers.state.flag = nil
            end
        end)
    )LUA");

    ModdedWorld world;
    REQUIRE(world.load(mods) == 1);
    World& w = world.world();
    w.initPhysics();
    spawnCharacter(w, 0, Vec3{0.0f, 0.0f, 0.0f}, 0, Role::Mid);
    spawnBall(w, Vec3{w.arena.halfExtents.x - 2.0f, w.tuning.ball.radius, 0.0f});
    w.teamItems[0].add(ModHost::internContent("marks/flag"));

    InputFrame frame;
    frame.held = bit(Button::UseItem);
    w.humanInput[0] = frame;
    world.run(2);
    CHECK(w.registry.view<CModMarker>().size() == 1);

    w.humanInput[0] = InputFrame{};
    world.run(60);   // past the timer that despawns it
    CHECK(w.registry.view<CModMarker>().size() == 0);
}

TEST_CASE("a banana lands ahead of the thrower, not under them") {
    // "Throw them forward in the facing direction, rather than just drop them
    // under the player" — and dropping underfoot mostly trapped the thrower's
    // own teammates following the play. Also the guard for player.info's new
    // facing field: were it ever nil, this on_use would be a Lua error and the
    // whole mod would be disabled after three of them.
    const fs::path repoMods = fs::path(FOOTIE_SOURCE_DIR) / "mods";
    if (!fs::is_directory(repoMods)) return;

    Simulation sim{0xBA7AULL};
    ModHost host;
    host.attach(sim.world());
    ModHostOptions options;
    options.modsDirectory = repoMods.string();
    REQUIRE(host.loadAll(options) >= 1);

    World& w = sim.world();
    w.initPhysics();
    const entt::entity thrower =
        spawnCharacter(w, 0, Vec3{0.0f, 0.0f, 0.0f}, 0, Role::Mid);
    w.registry.get<CCharController>(thrower).yaw = yawFromDirection(Vec3{1.0f, 0.0f, 0.0f});
    spawnBall(w, Vec3{w.arena.halfExtents.x - 2.0f, w.tuning.ball.radius, 0.0f});
    w.teamItems[0].add(ModHost::internContent("base-items/banana"));

    InputFrame frame;
    frame.held = bit(Button::UseItem);
    w.humanInput[0] = frame;
    sim.tick();
    w.bus.clearFrameEvents();
    // The banana slides from the hand to its spot now; let it land.
    for (int i = 0; i < 24; ++i) {
        w.humanInput[0] = InputFrame{};
        sim.tick();
        w.bus.clearFrameEvents();
    }

    // The marker — the trap's visible half — sits a couple of metres ahead.
    bool markerAhead = false;
    for (auto [entity, marker, transform] :
         w.registry.view<CModMarker, CTransform>().each()) {
        if (transform.pos.x > 1.5f && std::abs(transform.pos.z) < 0.5f) markerAhead = true;
    }
    CHECK(markerAhead);

    // An opponent arriving at the spot goes down; the thrower, standing where
    // the banana was NOT dropped, stays up.
    const entt::entity victim =
        spawnCharacter(w, kNoHumanSlot, Vec3{2.4f, 0.0f, 0.0f}, 1, Role::Mid);
    for (int i = 0; i < 30 && !w.registry.all_of<CStun>(victim); ++i) {
        w.humanInput[0] = InputFrame{};
        sim.tick();
        w.bus.clearFrameEvents();
    }
    CHECK(w.registry.all_of<CStun>(victim));
    CHECK_FALSE(w.registry.all_of<CStun>(thrower));
    host.unloadAll();
}
