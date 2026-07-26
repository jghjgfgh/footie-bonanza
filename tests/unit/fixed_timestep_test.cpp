#include <doctest/doctest.h>

#include "footie/core/fixed_timestep.h"

using namespace fb;

TEST_CASE("a frame shorter than a tick runs no ticks but advances alpha") {
    FixedTimestep ts;
    const auto step = ts.advance(1.0 / 240.0);
    CHECK(step.ticks == 0);
    CHECK(step.alpha > 0.2f);
    CHECK(step.alpha < 0.3f);
}

TEST_CASE("a frame exactly one tick long runs exactly one tick") {
    FixedTimestep ts;
    const auto step = ts.advance(kTickDt);
    CHECK(step.ticks == 1);
    CHECK(step.alpha == doctest::Approx(0.0f).epsilon(0.001));
}

TEST_CASE("a slow frame catches up with multiple ticks") {
    FixedTimestep ts;
    const auto step = ts.advance(kTickDt * 3.0);
    CHECK(step.ticks == 3);
}

TEST_CASE("tick rate is independent of frame rate over time") {
    // 144 Hz and 30 Hz rendering must run the same number of simulation ticks
    // across the same wall-clock span — the core promise of DESIGN.md 3.1.
    const double seconds = 2.0;

    FixedTimestep fast;
    int fastTicks = 0;
    for (int i = 0; i < 144 * 2; ++i) fastTicks += fast.advance(1.0 / 144.0).ticks;

    FixedTimestep slow;
    int slowTicks = 0;
    for (int i = 0; i < 30 * 2; ++i) slowTicks += slow.advance(1.0 / 30.0).ticks;

    const int expected = static_cast<int>(seconds * kTicksPerSecond);
    CHECK(fastTicks >= expected - 1);
    CHECK(fastTicks <= expected + 1);
    CHECK(slowTicks >= expected - 1);
    CHECK(slowTicks <= expected + 1);
}

TEST_CASE("the spiral clamp bounds catch-up work") {
    FixedTimestep ts;
    const auto step = ts.advance(10.0);
    CHECK(step.ticks <= FixedTimestep::kMaxCatchUpTicks);
    CHECK(step.clamped);
    // Backlog is discarded, so the next frame starts clean rather than owing
    // an ever-growing debt of ticks.
    const auto next = ts.advance(kTickDt);
    CHECK(next.ticks == 1);
    CHECK_FALSE(next.clamped);
}

TEST_CASE("timeScale stretches wall time without changing the tick sequence") {
    FixedTimestep normal;
    FixedTimestep slowmo;
    slowmo.setTimeScale(0.5);

    int normalTicks = 0;
    int slowmoTicks = 0;
    for (int i = 0; i < 60; ++i) {
        normalTicks += normal.advance(kTickDt).ticks;
        slowmoTicks += slowmo.advance(kTickDt).ticks;
    }

    CHECK(normalTicks == 60);
    // Half the ticks in the same wall time: each tick covers twice the real
    // seconds. The simulation still only ever sees whole, identical ticks.
    CHECK(slowmoTicks == 30);
}

TEST_CASE("timeScale zero pauses without accumulating a backlog") {
    FixedTimestep ts;
    ts.setTimeScale(0.0);
    for (int i = 0; i < 100; ++i) {
        CHECK(ts.advance(kTickDt).ticks == 0);
    }
    ts.setTimeScale(1.0);
    CHECK(ts.advance(kTickDt).ticks == 1);
}

TEST_CASE("negative timeScale is rejected rather than running time backwards") {
    FixedTimestep ts;
    ts.setTimeScale(-2.0);
    CHECK(ts.timeScale() == 0.0);
}

TEST_CASE("a huge frame delta cannot inject unbounded time") {
    FixedTimestep ts;
    const auto step = ts.advance(3600.0);  // e.g. resumed from a debugger break
    CHECK(step.ticks <= FixedTimestep::kMaxCatchUpTicks);
}
