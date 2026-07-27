#include <doctest/doctest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "footie/core/paths.h"
#include "footie/core/tuning.h"

using namespace fb;

namespace {

namespace fs = std::filesystem;

// Writes tuning files into a scratch directory that cleans itself up, so tests
// exercise the real file-watching path rather than a mock.
class TempTuningDir {
public:
    TempTuningDir() {
        static int counter = 0;
        path_ = fs::temp_directory_path() /
                ("footie_tuning_test_" + std::to_string(counter++) + "_" +
                 std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(path_);
    }

    ~TempTuningDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }

    void write(const std::string& name, const std::string& contents) {
        std::ofstream out(path_ / name, std::ios::trunc);
        out << contents;
        out.close();

        // Filesystem timestamp resolution is coarse enough that two writes in
        // the same test would otherwise land on the same stamp, making a real
        // change look like no change. Force each write strictly later than the
        // last so the watcher is exercised rather than accidentally defeated.
        std::error_code ec;
        fs::last_write_time(path_ / name,
                            fs::file_time_type::clock::now() + std::chrono::seconds(++writeCount_),
                            ec);
    }

    std::string str() const { return path_.string(); }
    const fs::path& path() const { return path_; }

private:
private:
    fs::path path_;
    int writeCount_ = 0;
};

// Runs a test from a directory with no `tuning` in it, so the resolver's
// current-directory candidate cannot accidentally find the repository's real one
// and make a "nothing was found" expectation pass or fail by where ctest ran.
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

}  // namespace

TEST_CASE("defaults are present before anything is loaded") {
    TuningStore store;
    CHECK(store.tables().movement.walkSpeed > 0.0f);
    CHECK(store.tables().ball.captureRadius > 0.0f);
}

TEST_CASE("values are read from a tuning file") {
    TempTuningDir dir;
    dir.write("movement.lua", "return { walk_speed = 12.5, dodge_ticks = 33 }");

    TuningStore store;
    REQUIRE(store.loadAll(dir.str()));

    CHECK(store.tables().movement.walkSpeed == doctest::Approx(12.5f));
    CHECK(store.tables().movement.dodgeTicks == 33u);
}

TEST_CASE("omitted keys keep their defaults") {
    // A tuning file should be able to override one value without restating the
    // whole table.
    TuningStore reference;
    const float defaultSprint = reference.tables().movement.sprintSpeed;

    TempTuningDir dir;
    dir.write("movement.lua", "return { walk_speed = 1.0 }");

    TuningStore store;
    REQUIRE(store.loadAll(dir.str()));

    CHECK(store.tables().movement.walkSpeed == doctest::Approx(1.0f));
    CHECK(store.tables().movement.sprintSpeed == doctest::Approx(defaultSprint));
}

TEST_CASE("ball tuning parses the feel-critical values") {
    TempTuningDir dir;
    dir.write("ball.lua",
              "return { capture_radius = 2.5, pass_speed = 25.0, "
              "perfect_window_ticks = 60, charge_sweet_spot_low = 0.7 }");

    TuningStore store;
    REQUIRE(store.loadAll(dir.str()));

    CHECK(store.tables().ball.captureRadius == doctest::Approx(2.5f));
    CHECK(store.tables().ball.passSpeed == doctest::Approx(25.0f));
    CHECK(store.tables().ball.perfectWindowTicks == 60u);
    CHECK(store.tables().ball.chargeSweetSpotLow == doctest::Approx(0.7f));
}

TEST_CASE("a syntax error keeps the previous values instead of wiping them") {
    // Editors write partial files mid-save. A stray keystroke must not break a
    // running session — this is the whole reason hot reload is safe to use.
    TempTuningDir dir;
    dir.write("movement.lua", "return { walk_speed = 7.0 }");

    TuningStore store;
    REQUIRE(store.loadAll(dir.str()));
    REQUIRE(store.tables().movement.walkSpeed == doctest::Approx(7.0f));

    dir.write("movement.lua", "return { walk_speed = ");  // truncated
    store.pollForChanges();

    CHECK(store.tables().movement.walkSpeed == doctest::Approx(7.0f));
    CHECK_FALSE(store.lastError().empty());
}

TEST_CASE("a file that does not return a table is rejected") {
    TempTuningDir dir;
    dir.write("movement.lua", "return 42");

    TuningStore store;
    CHECK_FALSE(store.loadAll(dir.str()));
    CHECK_FALSE(store.lastError().empty());
}

TEST_CASE("editing a file reloads it and fires the callback") {
    TempTuningDir dir;
    dir.write("ball.lua", "return { pass_speed = 10.0 }");

    TuningStore store;
    REQUIRE(store.loadAll(dir.str()));
    REQUIRE(store.tables().ball.passSpeed == doctest::Approx(10.0f));

    int callbackCount = 0;
    store.onReload([&] { ++callbackCount; });

    dir.write("ball.lua", "return { pass_speed = 20.0 }");
    CHECK(store.pollForChanges());

    CHECK(store.tables().ball.passSpeed == doctest::Approx(20.0f));
    CHECK(callbackCount == 1);
}

TEST_CASE("polling with no change does nothing") {
    TempTuningDir dir;
    dir.write("ball.lua", "return { pass_speed = 10.0 }");

    TuningStore store;
    REQUIRE(store.loadAll(dir.str()));

    int callbackCount = 0;
    store.onReload([&] { ++callbackCount; });

    for (int i = 0; i < 10; ++i) CHECK_FALSE(store.pollForChanges());
    CHECK(callbackCount == 0);
}

TEST_CASE("a missing directory falls back to defaults without throwing") {
    TuningStore store;
    const float before = store.tables().movement.walkSpeed;
    CHECK_FALSE(store.loadAll("/definitely/not/a/real/tuning/path"));
    CHECK(store.tables().movement.walkSpeed == doctest::Approx(before));
}

TEST_CASE("content hash changes with values and is stable otherwise") {
    // Phase 8's parity handshake compares this between peers, because two sides
    // running different tuning would desync.
    TempTuningDir dir;
    dir.write("ball.lua", "return { pass_speed = 10.0 }");

    TuningStore store;
    REQUIRE(store.loadAll(dir.str()));
    const std::uint64_t first = store.contentHash();
    CHECK(store.contentHash() == first);

    dir.write("ball.lua", "return { pass_speed = 11.0 }");
    REQUIRE(store.pollForChanges());
    CHECK(store.contentHash() != first);
}

TEST_CASE("tuning files cannot reach the filesystem or the OS") {
    // Tuning data is loaded with no libraries opened, so it is data rather than
    // a program. The mod sandbox in Phase 6 is a larger version of this.
    TempTuningDir dir;
    dir.write("movement.lua", "local f = io.open('/tmp/x','w') return { walk_speed = 3.0 }");

    TuningStore store;
    CHECK_FALSE(store.loadAll(dir.str()));
    CHECK_FALSE(store.lastError().empty());
}

TEST_CASE("difficulty levels are read as an ordered list, easiest first") {
    TempTuningDir dir;
    dir.write("difficulty.lua", R"LUA(
return {
    levels = {
        { name = "gentle", allow_tackle = false, keeper_smother_scale = 0.0 },
        { name = "fierce", press_nearest = 1.1, aim_error = 0.2 },
    },
})LUA");

    TuningStore store;
    REQUIRE(store.loadAll(dir.str()));
    const DifficultyTuning& d = store.tables().difficulty;

    REQUIRE(d.levelCount == 2);
    CHECK(std::string(d.name(0)) == "gentle");
    CHECK(std::string(d.name(1)) == "fierce");

    // A level states only what it changes; everything else is the default.
    CHECK_FALSE(d.level(0).allowTackle);
    CHECK(d.level(0).keeperSmotherScale == doctest::Approx(0.0f));
    CHECK(d.level(0).pressNearest == doctest::Approx(AIDifficulty{}.pressNearest));

    CHECK(d.level(1).allowTackle);
    CHECK(d.level(1).pressNearest == doctest::Approx(1.1f));
    CHECK(d.level(1).aimError == doctest::Approx(0.2f));

    // Out-of-range reads clamp rather than reading past the array, which is what
    // lets the active level default to "whatever the file defines last".
    CHECK(d.level(-3).allowTackle == d.level(0).allowTackle);
    CHECK(d.level(99).pressNearest == doctest::Approx(d.level(1).pressNearest));
    CHECK(std::string(d.name(99)) == "fierce");
}

TEST_CASE("with no difficulty file loaded, reads give the defaults instead of garbage") {
    TuningStore store;
    const DifficultyTuning& d = store.tables().difficulty;
    CHECK(d.levelCount == 0);
    CHECK(std::string(d.name(0)) == "default");
    CHECK(d.level(0).allowTackle);
}

TEST_CASE("the shipped difficulty levels run from harmless to the developed-against one") {
    // The lowest level exists so that rare mechanics (Super Strikes) can be
    // rehearsed against opponents who will not take the ball back.
    const fs::path repoTuning = fs::path(FOOTIE_SOURCE_DIR) / "tuning";
    if (!fs::is_directory(repoTuning)) return;

    TuningStore store;
    REQUIRE(store.loadAll(repoTuning.string()));
    const DifficultyTuning& d = store.tables().difficulty;
    REQUIRE(d.levelCount >= 2);

    const AIDifficulty& easiest = d.level(0);
    CHECK_FALSE(easiest.allowTackle);
    CHECK_FALSE(easiest.allowSprintSteal);
    CHECK(easiest.keeperSmotherScale == doctest::Approx(0.0f));

    const AIDifficulty& hardest = d.level(d.levelCount - 1);
    CHECK(hardest.allowTackle);
    CHECK(hardest.allowSprintSteal);
    CHECK(hardest.keeperSmotherScale == doctest::Approx(1.0f));

    // Monotonic in how hard the nearest defender commits, so cycling with F7 is
    // a difficulty ramp rather than an arbitrary reordering.
    for (int i = 1; i < d.levelCount; ++i) {
        CHECK(d.level(i).pressNearest >= d.level(i - 1).pressNearest);
        CHECK(d.level(i).chaseNearest >= d.level(i - 1).chaseNearest);
    }
}

TEST_CASE("juice tuning parses, and is presentation-only by construction") {
    // Worth pinning: nothing in this table may ever be read by a system in
    // engine/sim. It lives in TuningTables because that is how tuning reaches the
    // renderer, not because the tick has any business with it.
    TempTuningDir dir;
    dir.write("juice.lua", R"LUA(
return {
    trauma_goal = 0.5,
    confetti_per_goal = 7,
    particle_gravity = -3.5,
})LUA");

    TuningStore store;
    REQUIRE(store.loadAll(dir.str()));
    CHECK(store.tables().juice.traumaGoal == doctest::Approx(0.5f));
    CHECK(store.tables().juice.confettiPerGoal == 7);
    CHECK(store.tables().juice.particleGravity == doctest::Approx(-3.5f));
    // Untouched values keep their defaults, like every other table.
    CHECK(store.tables().juice.traumaFenceSlam == doctest::Approx(JuiceTuning{}.traumaFenceSlam));
}

TEST_CASE("the shipped tuning files parse") {
    // Guards against a typo in the real tuning/ tables reaching a build.
    const fs::path repoTuning = fs::path(FOOTIE_SOURCE_DIR) / "tuning";
    if (!fs::is_directory(repoTuning)) return;

    TuningStore store;
    CHECK(store.loadAll(repoTuning.string()));
    CHECK(store.lastError().empty());
}

// --- finding the tuning directory --------------------------------------------
// The compiled-in path is a build-time guess. When it is wrong the failure is
// nearly invisible, because every table except difficulty has defaults close to
// the shipped values — so this is worth pinning down.

TEST_CASE("the compiled-in tuning path wins when it holds tables") {
    TempTuningDir compiled;
    compiled.write("movement.lua", "return { walk_speed = 6.0 }");
    TempTuningDir elsewhere;
    elsewhere.write("movement.lua", "return { walk_speed = 1.0 }");

    const std::string found = resolveTuningDirectory(compiled.str(), elsewhere.str());
    CHECK(fs::equivalent(found, compiled.path()));
}

TEST_CASE("a stale compiled-in path falls back to the tuning beside the executable") {
    // The reported symptom: a build configured from a directory that has since
    // moved loads nothing, and the only visible sign is the difficulty level
    // reading "default" forever.
    TempTuningDir root;
    TempTuningDir empty;  // stands in for a path that no longer exists, and as a cwd
    ScopedWorkingDirectory elsewhere{empty.path()};

    // Lay out <root>/build/config/game/<exe> alongside <root>/tuning, which is the
    // shape of a source-tree build as well as a packaged install.
    const fs::path tuningDir = root.path() / "tuning";
    fs::create_directories(tuningDir);
    std::ofstream(tuningDir / "difficulty.lua") << "return { levels = { { name = \"only\" } } }";

    const fs::path exeDir = root.path() / "build" / "config" / "game";
    fs::create_directories(exeDir);

    const std::string found =
        resolveTuningDirectory((empty.path() / "gone-away").string(), exeDir.string());
    CHECK(fs::equivalent(found, tuningDir));

    // And it really loads through that path.
    TuningStore store;
    REQUIRE(store.loadAll(found));
    CHECK(store.tables().difficulty.levelCount == 1);
    CHECK(std::string(store.tables().difficulty.name(0)) == "only");
}

TEST_CASE("a directory with no tables cannot shadow the real one") {
    TempTuningDir root;
    TempTuningDir cwd;
    ScopedWorkingDirectory elsewhere{cwd.path()};

    // An empty `tuning` beside the executable, and the real one a level up.
    const fs::path exeDir = root.path() / "bin";
    fs::create_directories(exeDir / "tuning");

    const fs::path tuningDir = root.path() / "tuning";
    fs::create_directories(tuningDir);
    std::ofstream(tuningDir / "movement.lua") << "return { walk_speed = 6.0 }";

    const std::string found =
        resolveTuningDirectory((root.path() / "missing").string(), exeDir.string());
    CHECK(fs::equivalent(found, tuningDir));
}

TEST_CASE("with nothing to find, the compiled-in path is reported unchanged") {
    // Reporting the guess is what lets the warning name a location the user can
    // check, rather than an empty string.
    TempTuningDir scratch;
    ScopedWorkingDirectory here{scratch.path()};

    const std::string compiled = (scratch.path() / "no-such-tuning").string();
    CHECK(resolveTuningDirectory(compiled, (scratch.path() / "bin").string()) == compiled);
}

TEST_CASE("the current directory is searched, which is how running from the repo works") {
    TempTuningDir root;
    fs::create_directories(root.path() / "tuning");
    std::ofstream(root.path() / "tuning" / "movement.lua") << "return { walk_speed = 6.0 }";
    ScopedWorkingDirectory here{root.path()};

    const std::string found = resolveTuningDirectory("/definitely/not/here", "");
    CHECK(fs::equivalent(found, root.path() / "tuning"));
}

// --- the shared directory search ---------------------------------------------
// Three directories are found this way — tuning, mods, assets — and each one of
// them shipped broken at least once because the path was baked in at configure
// time. The search is shared now; what differs per caller is only the question
// "does this look like the directory I want?", which is the part that has to stay
// separate, since asking the wrong one is how mods came to be loaded from tuning/.

TEST_CASE("a data directory is found by its contents, wherever it is") {
    TempTuningDir root;
    TempTuningDir scratch;
    ScopedWorkingDirectory away{scratch.path()};

    const fs::path assets = root.path() / "assets";
    fs::create_directories(assets / "characters");
    std::ofstream(assets / "characters" / "skeleton.ozz") << "not really a skeleton";

    const auto looksRight = [](const fs::path& candidate) {
        return directoryHolds(candidate, "characters/skeleton.ozz");
    };

    // Compiled-in path, when it is right.
    CHECK(fs::equivalent(resolveDataDirectory(assets.string(), "", "assets", looksRight), assets));

    // Compiled-in path wrong, found beside the executable instead — the case that
    // matters, because a configure-time path is a guess about a machine.
    const fs::path exeDir = root.path() / "build" / "config" / "game";
    fs::create_directories(exeDir);
    CHECK(fs::equivalent(
        resolveDataDirectory((root.path() / "gone").string(), exeDir.string(), "assets",
                             looksRight),
        assets));

    // Nothing anywhere: the guess comes back, so a warning can name a real place.
    const std::string missing = (root.path() / "nowhere").string();
    CHECK(resolveDataDirectory(missing, "", "assets", looksRight) == missing);
}

TEST_CASE("the directory predicates ask different questions") {
    TempTuningDir root;

    // A tuning-shaped directory: loose .lua files.
    std::ofstream(root.path() / "movement.lua") << "return {}";
    CHECK(directoryHoldsFile(root.path(), ".lua"));
    CHECK_FALSE(directoryHolds(root.path(), "characters/skeleton.ozz"));

    // An asset-shaped one: a specific file at a specific place.
    fs::create_directories(root.path() / "characters");
    std::ofstream(root.path() / "characters" / "skeleton.ozz") << "x";
    CHECK(directoryHolds(root.path(), "characters/skeleton.ozz"));
}
