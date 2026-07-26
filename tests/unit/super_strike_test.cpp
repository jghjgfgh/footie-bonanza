// Super Strike (DESIGN.md 4.4).
//
// Tested in isolation rather than in a live match. Once the AI presses properly,
// a captain is tackled long before a 50-tick charge completes — which is the
// design working as intended, but tells you nothing about the meter.

#include <doctest/doctest.h>

#include <cmath>

#include "footie/core/super_meter.h"
#include "footie/sim/rules.h"
#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

using namespace fb;

namespace {

struct SuperScene {
    Simulation sim;
    entt::entity captain = entt::null;
    entt::entity keeper = entt::null;

    explicit SuperScene(std::uint64_t seed = 0x50FE12ULL) : sim(seed) {
        World& w = sim.world();
        w.initPhysics();
        captain = spawnCharacter(w, 0, Vec3{6.0f, 0.0f, 0.0f}, 0, Role::Striker);
        w.registry.emplace<CCaptain>(captain);
        keeper = spawnCharacter(w, kNoHumanSlot, Vec3{w.arena.halfExtents.x - 2.0f, 0.0f, 0.0f},
                                1, Role::Keeper);
        w.registry.emplace<CKeeper>(keeper);
        spawnBall(w, Vec3{0.0f, w.tuning.ball.radius, 0.0f});
        startMatch(w, 0);
        w.tuning.rules.matchIntroTicks = 1;
        w.tuning.rules.kickoffCountdownTicks = 1;
        for (int i = 0; i < 10; ++i) step(InputFrame{});

        auto& ball = w.registry.get<CBall>(w.ball);
        ball.mode = BallMode::Carried;
        ball.carrier = World::toId(captain);
        ball.lastTouchTeam = 0;
        if (w.physics) w.physics->setBallSimulated(ball.body, false);
    }

    World& world() { return sim.world(); }
    CharState state() { return world().registry.get<CCharState>(captain).state; }

    void step(const InputFrame& frame) {
        world().humanInput[0] = frame;
        sim.tick();
        world().bus.clearFrameEvents();
    }

    // Charges to full, then clicks whenever the cursor is inside `window`.
    // A negative window never clicks.
    void play(float window, int ticks = 500) {
        for (int i = 0; i < ticks; ++i) {
            InputFrame frame;
            if (state() == CharState::SuperMeter) {
                const auto* meter = world().registry.try_get<CSuperMeter>(captain);
                if (meter && window >= 0.0f && std::abs(meter->cursor - 0.5f) <= window) {
                    frame.held |= bit(Button::Shoot);
                }
            } else if (state() != CharState::SuperWindup && state() != CharState::Shoot) {
                frame.held |= bit(Button::Shoot);
            }
            step(frame);
        }
    }
};

// One Super Strike attempt, measured to its conclusion.
//
// play() keeps charging after the strike, so an ordinary charged shot follows it
// into the net a second later; counting goals over a fixed window measured those
// instead of the super. This stops feeding input the moment the super is away and
// stops stepping the moment it is resolved.
struct Attempt {
    bool fired = false;
    bool goal = false;
    bool resolved = false;
    ShotOutcome outcome = ShotOutcome::Miss;
    float quality = -1.0f;
    SuperMeterResult grade = SuperMeterResult::Fail;
    int clicks = 0;
};

Attempt attemptSuper(std::uint64_t seed, float window) {
    SuperScene s{seed};
    Attempt out;

    bool superAway = false;
    s.world().bus.subscribeSim<OnShot>([&](const OnShot& e) {
        if (e.kind == ShotKind::Super) superAway = true;
    });
    s.world().bus.subscribeSim<OnGoal>([&](const OnGoal&) {
        if (superAway && !out.resolved) out.goal = true;
    });
    s.world().bus.subscribeSim<OnShotResolved>([&](const OnShotResolved& e) {
        if (superAway && !out.resolved) {
            out.resolved = true;
            out.outcome = e.outcome;
        }
    });
    s.world().bus.subscribeSim<OnSuperStrikeMeter>([&](const OnSuperStrikeMeter&) { ++out.clicks; });

    for (int i = 0; i < 900; ++i) {
        InputFrame frame;
        if (!superAway) {
            const CharState state = s.state();
            if (state == CharState::SuperMeter) {
                const auto* meter = s.world().registry.try_get<CSuperMeter>(s.captain);
                if (meter && window >= 0.0f && std::abs(meter->cursor - 0.5f) <= window) {
                    frame.held |= bit(Button::Shoot);
                }
            } else if (state != CharState::SuperWindup && state != CharState::Shoot) {
                frame.held |= bit(Button::Shoot);
            }
        }
        const bool wasAway = superAway;
        s.step(frame);

        if (superAway && !wasAway) {
            const auto& ball = s.world().registry.get<CBall>(s.world().ball);
            out.fired = true;
            out.quality = ball.shotSuperQuality;
            out.grade = ball.shotSuperResult;
        }
        if (out.goal || out.resolved) break;
    }
    return out;
}

template <typename T>
struct EventCounter {
    int count = 0;
    T last{};
    explicit EventCounter(World& w) {
        w.bus.subscribeSim<T>([this](const T& e) { ++count; last = e; });
    }
};

}  // namespace

TEST_CASE("a captain who charges to full enters a Super Strike") {
    SuperScene s;
    EventCounter<OnSuperStrikeStart> started(s.world());
    s.play(0.05f, 120);
    CHECK(started.count == 1);
}

TEST_CASE("a non-captain charging to full just shoots") {
    SuperScene s;
    s.world().registry.remove<CCaptain>(s.captain);
    EventCounter<OnSuperStrikeStart> started(s.world());
    EventCounter<OnShot> shots(s.world());

    s.play(0.05f, 200);

    CHECK(started.count == 0);
    CHECK(shots.count >= 1);
    CHECK(shots.last.kind != ShotKind::Super);
}

TEST_CASE("the windup freezes everyone except the shooter") {
    // The defence against a super is preventing the charge, never reacting to
    // the cinematic (DESIGN.md 4.4).
    SuperScene s;
    bool keeperFrozen = false;
    bool shooterFrozen = false;
    for (int i = 0; i < 200; ++i) {
        InputFrame frame;
        frame.held |= bit(Button::Shoot);
        s.step(frame);
        if (s.state() == CharState::SuperWindup) {
            if (s.world().registry.all_of<CHitstop>(s.keeper)) keeperFrozen = true;
            if (s.world().registry.all_of<CHitstop>(s.captain)) shooterFrozen = true;
        }
    }
    CHECK(keeperFrozen);
    CHECK_FALSE(shooterFrozen);
}

TEST_CASE("the meter grades clicks by accuracy") {
    const auto resultFor = [](float window) {
        SuperScene s;
        EventCounter<OnSuperStrikeMeter> meter(s.world());
        s.play(window);
        REQUIRE(meter.count >= 1);
        return meter.last.cursorResult;
    };

    CHECK(resultFor(0.05f) == SuperMeterResult::Perfect);
    CHECK(resultFor(0.13f) == SuperMeterResult::Good);
    CHECK(resultFor(0.26f) == SuperMeterResult::Ok);
}

TEST_CASE("two clicks are required, and the worse one decides") {
    SuperScene s;
    EventCounter<OnSuperStrikeMeter> meter(s.world());
    EventCounter<OnShot> shots(s.world());
    s.play(0.05f);

    CHECK(meter.count == 2);
    REQUIRE(shots.count >= 1);
    CHECK(shots.last.kind == ShotKind::Super);
}

TEST_CASE("never clicking fizzles and leaves the shooter flat") {
    // Botching the meter has to be punished, or the timing is a formality.
    SuperScene s;
    EventCounter<OnSuperStrikeMeter> meter(s.world());
    EventCounter<OnShot> shots(s.world());

    s.play(-1.0f);

    CHECK(meter.count == 0);
    REQUIRE(shots.count >= 1);
    CHECK(shots.last.kind == ShotKind::Super);
    // The fizzled shot is weak, and its taker was stunned for it.
    CHECK(s.world().registry.get<CBall>(s.world().ball).shotSuperResult ==
          SuperMeterResult::Fail);
}

TEST_CASE("a perfect Super Strike cannot be saved") {
    // The reward for hitting the meter: the keeper goes into the net with it. True
    // for every roll, so this is checked across seeds rather than on one.
    for (std::uint64_t seed = 1; seed <= 8; ++seed) {
        const Attempt attempt = attemptSuper(seed * 0x2545F4914F6CDD1DULL, 0.04f);
        REQUIRE(attempt.fired);
        CHECK(attempt.grade == SuperMeterResult::Perfect);
        CHECK(attempt.quality == doctest::Approx(1.0f));
        CHECK(attempt.goal);
        CHECK(attempt.outcome != ShotOutcome::Save);
        CHECK(attempt.outcome != ShotOutcome::Parry);
    }
}

TEST_CASE("losing the ball mid-cinematic cancels the super") {
    SuperScene s;
    for (int i = 0; i < 200 && s.state() != CharState::SuperWindup; ++i) {
        InputFrame frame;
        frame.held |= bit(Button::Shoot);
        s.step(frame);
    }
    REQUIRE(s.state() == CharState::SuperWindup);

    // Take the ball away.
    auto& ball = s.world().registry.get<CBall>(s.world().ball);
    ball.mode = BallMode::Free;
    ball.carrier = kNoEntity;

    EventCounter<OnShot> shots(s.world());
    for (int i = 0; i < 120; ++i) s.step(InputFrame{});

    CHECK(shots.count == 0);
    CHECK(s.state() != CharState::SuperWindup);
    CHECK(s.state() != CharState::SuperMeter);
}

TEST_CASE("a Super Strike stays deterministic") {
    const auto runOnce = [](std::uint64_t seed) {
        Simulation sim(seed);
        World& w = sim.world();
        w.initPhysics();
        const entt::entity captain = spawnCharacter(w, 0, Vec3{6.0f, 0.0f, 0.0f}, 0, Role::Striker);
        w.registry.emplace<CCaptain>(captain);
        spawnBall(w, Vec3{0.0f, w.tuning.ball.radius, 0.0f});
        startMatch(w, 0);
        auto& ball = w.registry.get<CBall>(w.ball);
        ball.mode = BallMode::Carried;
        ball.carrier = World::toId(captain);

        for (int i = 0; i < 400; ++i) {
            InputFrame frame;
            frame.held |= bit(Button::Shoot);
            w.humanInput[0] = frame;
            sim.tick();
            w.bus.clearFrameEvents();
        }
        return w.stateHash();
    };
    CHECK(runOnce(0x5BEEF1ULL) == runOnce(0x5BEEF1ULL));
}

// --- how good was it, and what does that leave the keeper ---------------------
// The meter's whole job is to be a graded skill test, so "not perfect" has to sit
// somewhere between "unsavable" and "certain catch" rather than falling into a
// bucket.

TEST_CASE("click accuracy is continuous, not bucketed") {
    SuperTuning t;

    CHECK(superClickAccuracy(t, 0.5f) == doctest::Approx(1.0f));
    CHECK(superClickAccuracy(t, 0.5f + t.perfectWindow) == doctest::Approx(1.0f));
    CHECK(superClickAccuracy(t, 0.5f + t.okWindow) == doctest::Approx(0.0f));
    CHECK(superClickAccuracy(t, 0.95f) == doctest::Approx(0.0f));
    CHECK(superClickAccuracy(t, 0.05f) == doctest::Approx(0.0f));

    // Strictly better the closer it lands, and symmetric about the centre.
    const float near = superClickAccuracy(t, 0.5f + t.goodWindow * 0.5f);
    const float far = superClickAccuracy(t, 0.5f + t.okWindow * 0.9f);
    CHECK(near > far);
    CHECK(far > 0.0f);
    CHECK(superClickAccuracy(t, 0.5f - t.goodWindow * 0.5f) == doctest::Approx(near));
}

TEST_CASE("both clicks count toward the strike, and one whiff ruins it") {
    CHECK(superStrikeQuality(1.0f, 1.0f, 2) == doctest::Approx(1.0f));
    CHECK(superStrikeQuality(1.0f, 0.0f, 2) == doctest::Approx(0.0f));
    CHECK(superStrikeQuality(0.0f, 0.0f, 2) == doctest::Approx(0.0f));

    // A perfect click still improves a scruffy attempt — it is not just the worse
    // of the two — but two good clicks beat one perfect and one poor.
    CHECK(superStrikeQuality(1.0f, 0.5f, 2) > superStrikeQuality(0.5f, 0.5f, 2));
    CHECK(superStrikeQuality(0.8f, 0.8f, 2) > superStrikeQuality(1.0f, 0.5f, 2));

    // Clicking once and running out of time is the worst case, not a half score.
    CHECK(superStrikeQuality(1.0f, 0.0f, 1) == doctest::Approx(0.0f));
    CHECK(superStrikeQuality(1.0f, 1.0f, 0) == doctest::Approx(0.0f));
}

TEST_CASE("the keeper's chance shrinks as the strike approaches perfect") {
    SuperTuning t;

    CHECK(superSaveScale(t, 1.0f) == doctest::Approx(t.perfectSaveScale));
    CHECK(superSaveScale(t, 0.0f) == doctest::Approx(1.0f));

    float previous = 2.0f;
    for (float quality = 0.0f; quality <= 1.0f; quality += 0.1f) {
        const float scale = superSaveScale(t, quality);
        CHECK(scale < previous);
        CHECK(scale >= 0.0f);
        previous = scale;
    }

    // A near-perfect strike leaves very little, without leaving nothing: that gap
    // is what makes perfect worth going for.
    CHECK(superSaveScale(t, 0.95f) < 0.02f);
    CHECK(superSaveScale(t, 0.95f) > 0.0f);
}

TEST_CASE("a botched Super Strike is always caught, whatever the roll") {
    // The keeper should never be beaten by a shot the shooter fluffed, so this
    // holds for every seed rather than merely usually.
    for (std::uint64_t seed = 1; seed <= 12; ++seed) {
        const Attempt attempt = attemptSuper(seed * 0x9E3779B97F4A7C15ULL, -1.0f);
        REQUIRE(attempt.fired);
        CHECK(attempt.clicks == 0);
        CHECK(attempt.quality == doctest::Approx(0.0f));
        CHECK_FALSE(attempt.goal);
        // Caught, not spilled: a slow ball rolling at a keeper who read it.
        CHECK(attempt.outcome == ShotOutcome::Save);
    }
}

TEST_CASE("a scruffy Super Strike is stopped far more often than a nearly perfect one") {
    // Requirement in one line: below perfect there is always a chance, and it
    // depends on how close you got.
    const auto goalsOver = [](float window, int trials) {
        int goals = 0;
        for (int i = 0; i < trials; ++i) {
            const Attempt attempt =
                attemptSuper(0xA5000000ULL + static_cast<std::uint64_t>(i) * 0x1000193ULL, window);
            REQUIRE(attempt.fired);
            REQUIRE(attempt.quality > 0.0f);
            goals += attempt.goal ? 1 : 0;
        }
        return goals;
    };

    constexpr int kTrials = 16;
    const int scruffy = goalsOver(0.26f, kTrials);   // clicks at the edge of ok
    const int sharp = goalsOver(0.07f, kTrials);     // clicks just outside perfect

    CHECK(sharp > scruffy);
    // Neither is a formality: the scruffy one is stoppable and the sharp one is
    // not guaranteed to be stopped.
    CHECK(scruffy < kTrials);
    CHECK(sharp > 0);
}
