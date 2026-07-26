#include <doctest/doctest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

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

private:
    fs::path path_;
    int writeCount_ = 0;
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

TEST_CASE("the shipped tuning files parse") {
    // Guards against a typo in the real tuning/ tables reaching a build.
    const fs::path repoTuning = fs::path(FOOTIE_SOURCE_DIR) / "tuning";
    if (!fs::is_directory(repoTuning)) return;

    TuningStore store;
    CHECK(store.loadAll(repoTuning.string()));
    CHECK(store.lastError().empty());
}
