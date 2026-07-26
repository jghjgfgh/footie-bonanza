// The rules state machine and goal detection (DESIGN.md 4.7).

#include <doctest/doctest.h>

#include <cmath>

#include "footie/sim/rules.h"
#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

using namespace fb;

namespace {

struct Match {
    Simulation sim{0x60A15ULL};

    Match() {
        World& w = sim.world();
        w.initPhysics();
        spawnBall(w, Vec3{0.0f, w.tuning.ball.radius, 0.0f});
        // A short half, so a full match is testable in a reasonable number of ticks.
        w.tuning.rules.halfLengthTicks = 120;
        w.tuning.rules.matchIntroTicks = 5;
        w.tuning.rules.kickoffCountdownTicks = 5;
        w.tuning.rules.goalCelebrationTicks = 10;
        w.tuning.rules.halfTimeTicks = 5;
        startMatch(w);
    }

    World& world() { return sim.world(); }
    MatchState& match() { return sim.world().match; }

    void run(TickCount ticks) {
        for (TickCount i = 0; i < ticks; ++i) {
            sim.tick();
            world().bus.clearFrameEvents();
        }
    }

    void runUntil(MatchPhase phase, TickCount limit = 4000) {
        for (TickCount i = 0; i < limit; ++i) {
            if (match().phase == phase) return;
            run(1);
        }
    }

    // Fires the ball at a goal from just outside it.
    void shootIntoGoal(TeamId scoringTeam) {
        World& w = world();
        const float sign = (scoringTeam == 0) ? 1.0f : -1.0f;
        const Vec3 from{sign * (w.arena.halfExtents.x - 3.0f), 0.5f, 0.0f};
        auto& ball = w.registry.get<CBall>(w.ball);
        w.registry.get<CTransform>(w.ball).pos = from;
        ball.mode = BallMode::Free;
        ball.carrier = kNoEntity;
        if (w.physics) {
            w.physics->setBallSimulated(ball.body, true);
            w.physics->teleportBody(ball.body, from, Vec3{sign * 25.0f, 0.0f, 0.0f});
        }
        w.ballPreviousPos = from;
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

TEST_CASE("a match runs intro, kickoff, then live play") {
    Match m;
    CHECK(m.match().phase == MatchPhase::MatchIntro);

    m.runUntil(MatchPhase::Kickoff);
    CHECK(m.match().phase == MatchPhase::Kickoff);

    m.runUntil(MatchPhase::InPlay);
    CHECK(m.match().phase == MatchPhase::InPlay);
}

TEST_CASE("the clock runs only during live play") {
    Match m;
    const TickCount atStart = m.match().clockRemaining;

    // Intro and kickoff must not eat the clock.
    m.runUntil(MatchPhase::InPlay);
    CHECK(m.match().clockRemaining == atStart);

    m.run(30);
    CHECK(m.match().clockRemaining < atStart);
}

TEST_CASE("input is frozen outside live play") {
    Match m;
    CHECK(m.match().inputFrozen());
    m.runUntil(MatchPhase::InPlay);
    CHECK_FALSE(m.match().inputFrozen());
}

TEST_CASE("a ball crossing the line scores, and the goal opening exists") {
    // Also proves the end wall has a hole in it: with a solid wall the ball
    // bounces off and no goal can ever be scored.
    Match m;
    m.runUntil(MatchPhase::InPlay);
    EventCounter<OnGoal> goals(m.world());

    m.shootIntoGoal(0);
    m.run(60);

    CHECK(goals.count == 1);
    CHECK(goals.last.scoringTeam == 0);
    CHECK(m.match().score[0] == 1);
}

TEST_CASE("a goal leads to a celebration and then a fresh kickoff") {
    Match m;
    m.runUntil(MatchPhase::InPlay);
    m.shootIntoGoal(0);
    m.runUntil(MatchPhase::GoalCelebration);
    CHECK(m.match().phase == MatchPhase::GoalCelebration);

    // The conceding team restarts.
    m.runUntil(MatchPhase::Kickoff);
    CHECK(m.match().kickoffTeam == 1);

    // And the ball is back on the spot.
    CHECK(length(m.world().registry.get<CTransform>(m.world().ball).pos.xz()) < 0.5f);
}

TEST_CASE("a goal is counted exactly once") {
    Match m;
    m.runUntil(MatchPhase::InPlay);
    EventCounter<OnGoal> goals(m.world());

    m.shootIntoGoal(0);
    m.run(200);

    CHECK(goals.count == 1);
    CHECK(m.match().score[0] == 1);
}

TEST_CASE("a shot wide of the mouth does not score") {
    Match m;
    m.runUntil(MatchPhase::InPlay);
    EventCounter<OnGoal> goals(m.world());

    World& w = m.world();
    const Vec3 from{w.arena.halfExtents.x - 3.0f, 0.5f,
                    w.arena.goalHalfWidth + 3.0f};
    auto& ball = w.registry.get<CBall>(w.ball);
    w.registry.get<CTransform>(w.ball).pos = from;
    w.physics->teleportBody(ball.body, from, Vec3{25.0f, 0.0f, 0.0f});
    w.ballPreviousPos = from;

    m.run(60);
    CHECK(goals.count == 0);
}

TEST_CASE("half time leads into a second period with a fresh clock") {
    Match m;
    EventCounter<OnPeriodStart> periods(m.world());

    m.runUntil(MatchPhase::HalfTime);
    CHECK(m.match().phase == MatchPhase::HalfTime);

    m.runUntil(MatchPhase::InPlay);
    CHECK(m.match().period == MatchPeriod::Second);
    CHECK(m.match().clockRemaining > 0);
    CHECK(periods.count >= 1);
}

TEST_CASE("a draw goes to golden goal, and the next goal ends it") {
    Match m;
    EventCounter<OnGoldenGoalStart> golden(m.world());
    EventCounter<OnMatchEnd> ended(m.world());

    // Never score, so full time is 0-0.
    m.runUntil(MatchPhase::GoldenGoalKickoff, 8000);
    CHECK(golden.count == 1);
    CHECK(m.match().period == MatchPeriod::Overtime);

    m.runUntil(MatchPhase::GoldenGoalInPlay);
    m.shootIntoGoal(1);
    m.runUntil(MatchPhase::MatchEnd, 2000);

    CHECK(m.match().phase == MatchPhase::MatchEnd);
    CHECK(ended.count == 1);
    CHECK(ended.last.wasGoldenGoal);
    CHECK(ended.last.winnerTeam == 1);
}

TEST_CASE("a lead at full time ends the match without overtime") {
    Match m;
    EventCounter<OnMatchEnd> ended(m.world());

    m.runUntil(MatchPhase::InPlay);
    m.shootIntoGoal(0);
    m.runUntil(MatchPhase::MatchEnd, 8000);

    CHECK(m.match().phase == MatchPhase::MatchEnd);
    CHECK(ended.count == 1);
    CHECK_FALSE(ended.last.wasGoldenGoal);
    CHECK(ended.last.winnerTeam == 0);
}

TEST_CASE("the ball cannot escape the arena") {
    // The reported bug: a tackle in the corner sent the ball through the fence
    // and it was gone for good. Fire it hard at every corner and confirm it is
    // always somewhere legal afterwards.
    Match m;
    m.runUntil(MatchPhase::InPlay);
    World& w = m.world();
    auto& ball = w.registry.get<CBall>(w.ball);

    for (const float sx : {-1.0f, 1.0f}) {
        for (const float sz : {-1.0f, 1.0f}) {
            const Vec3 corner{sx * (w.arena.halfExtents.x - 0.5f), 0.3f,
                              sz * (w.arena.halfExtents.z - 0.5f)};
            w.registry.get<CTransform>(w.ball).pos = corner;
            w.physics->teleportBody(ball.body, corner,
                                    Vec3{sx * 60.0f, 4.0f, sz * 60.0f});
            w.ballPreviousPos = corner;
            m.run(90);

            const Vec3 pos = w.registry.get<CTransform>(w.ball).pos;
            CAPTURE(sx);
            CAPTURE(sz);
            CHECK(std::isfinite(pos.x));
            CHECK(w.arena.contains(pos, 1.0f));
        }
    }
}

TEST_CASE("a ball held against the fence stays inside the arena") {
    // The specific cause: the dribble offset put the ball outside the pitch
    // whenever the carrier faced a fence, and a tackle then handed physics a
    // position beyond the walls.
    Simulation sim(0xC02BE12ULL);
    World& w = sim.world();
    w.initPhysics();
    const entt::entity player = spawnCharacter(
        w, 0, Vec3{w.arena.halfExtents.x - 0.6f, 0.0f, w.arena.halfExtents.z - 0.6f}, 0,
        Role::Mid);
    spawnBall(w, Vec3{0.0f, w.tuning.ball.radius, 0.0f});

    // Face into the corner and walk at it while holding the ball.
    w.registry.get<CCharController>(player).yaw = yawFromDirection(Vec3{1.0f, 0.0f, 1.0f});
    auto& ball = w.registry.get<CBall>(w.ball);
    ball.mode = BallMode::Carried;
    ball.carrier = World::toId(player);

    for (int i = 0; i < 60; ++i) {
        InputFrame frame;
        frame.move = Vec2{1.0f, -1.0f};
        w.humanInput[0] = frame;
        sim.tick();
        w.bus.clearFrameEvents();
        const Vec3 pos = w.registry.get<CTransform>(w.ball).pos;
        CAPTURE(i);
        REQUIRE(w.arena.contains(pos, 0.1f));
    }
}
