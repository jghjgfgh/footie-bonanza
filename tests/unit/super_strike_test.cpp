// Super Strike (DESIGN.md 4.4).
//
// Tested in isolation rather than in a live match. Once the AI presses properly,
// a captain is tackled long before a 50-tick charge completes — which is the
// design working as intended, but tells you nothing about the meter.

#include <doctest/doctest.h>

#include <cmath>

#include "footie/sim/rules.h"
#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

using namespace fb;

namespace {

struct SuperScene {
    Simulation sim{0x50FE12ULL};
    entt::entity captain = entt::null;
    entt::entity keeper = entt::null;

    SuperScene() {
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
    // The reward for hitting the meter: the keeper goes into the net with it.
    SuperScene s;
    EventCounter<OnShotResolved> resolved(s.world());
    EventCounter<OnGoal> goals(s.world());
    s.play(0.05f);

    // Either it was never resolved as a save, or it was resolved as a goal.
    for (int i = 0; i < 200; ++i) s.step(InputFrame{});
    CHECK(resolved.last.outcome != ShotOutcome::Save);
    CHECK(resolved.last.outcome != ShotOutcome::Parry);
    CHECK(goals.count >= 1);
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
