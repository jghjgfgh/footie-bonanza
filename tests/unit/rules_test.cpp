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

// --- restarting a match ----------------------------------------------------------
// The setup screen can send you back and start another match, so resetting has to
// leave nothing of the last one behind.

TEST_CASE("resetting a world drops the physics bodies with the entities") {
    // The bug this pins: clearing the registry destroys the entities but not the
    // Jolt bodies they owned, so the next match would be played inside the previous
    // match's collision shapes — invisible, and it reads as the ball bouncing off
    // nothing.
    Simulation sim{0x8E5E7ULL};
    World& w = sim.world();
    spawnMatchScene(w, 0);
    REQUIRE(w.physics != nullptr);

    w.reset(0x1234);

    CHECK(w.physics == nullptr);
    CHECK(w.registry.view<CCharState>().size() == 0);
    CHECK_FALSE(w.registry.valid(w.ball));
    CHECK(w.tick == 0);

    // And a fresh match builds its own, rather than inheriting anything.
    spawnMatchScene(w, 0);
    CHECK(w.physics != nullptr);
    CHECK(w.registry.view<CCharState>().size() == 10);
}

TEST_CASE("resetting clears match state and the item pools") {
    Simulation sim{0xC1EA2};
    World& w = sim.world();
    spawnMatchScene(w, 0);

    w.match.score = {3, 1};
    w.pendingItemAwards = {2, 2};
    w.itemSpawnCooldown = {60, 60};

    w.reset(0x1234);

    CHECK(w.match.score[0] == 0);
    CHECK(w.match.score[1] == 0);
    CHECK(w.match.phase == MatchPhase::Boot);
    CHECK(w.pendingItemAwards[0] == 0);
    CHECK(w.itemSpawnCooldown[0] == 0);
    CHECK(w.itemTable.count == 0);
}

TEST_CASE("a keeper carrying the ball cannot carry it into a goal") {
    // The carried ball rides in front of the carrier. A keeper who caught a
    // shot and turned to face their own net was walking the ball over the
    // line — an own goal for doing the job. A ball in the keeper's hands is
    // out of play, whatever side of the line the keeper's pirouette puts it.
    Match m;
    World& w = m.world();
    m.runUntil(MatchPhase::InPlay);

    const entt::entity keeper =
        spawnCharacter(w, kNoHumanSlot, Vec3{-(w.arena.halfExtents.x - 0.2f), 0.0f, 0.0f}, 0,
                       Role::Keeper);
    w.registry.emplace<CKeeper>(keeper);
    // Facing straight into their own net, ball in hand.
    w.registry.get<CCharController>(keeper).yaw = yawFromDirection(Vec3{-1.0f, 0.0f, 0.0f});
    auto& ball = w.registry.get<CBall>(w.ball);
    ball.mode = BallMode::Carried;
    ball.carrier = World::toId(keeper);

    m.run(30);

    CHECK(m.match().phase == MatchPhase::InPlay);
    CHECK(m.match().score[0] == 0);
    CHECK(m.match().score[1] == 0);
    // And the dribble spot genuinely was over the line, or this test proves
    // nothing about the crossing.
    CHECK(w.registry.get<CTransform>(w.ball).pos.x < -w.arena.halfExtents.x);
}

TEST_CASE("a goal deadens the ball until the kickoff replaces it") {
    // The celebration used to play out around a live ball bouncing off the
    // net; frozen players plus rolling ball read as slow motion, not a
    // stoppage. Now the goal kills the flight where it stands.
    Match m;
    m.runUntil(MatchPhase::InPlay);
    m.shootIntoGoal(0);
    m.runUntil(MatchPhase::GoalScored);

    World& w = m.world();
    CHECK(w.registry.get<CBall>(w.ball).mode == BallMode::Free);
    const Vec3 rest = w.registry.get<CTransform>(w.ball).pos;

    m.run(8);   // through the celebration, ball pinned where it fell
    const Vec3 still = w.registry.get<CTransform>(w.ball).pos;
    CHECK(length(still - rest) < 0.05f);

    m.runUntil(MatchPhase::Kickoff);
    const Vec3 spot = w.registry.get<CTransform>(w.ball).pos;
    CHECK(std::abs(spot.x) < 0.01f);
    CHECK(std::abs(spot.z) < 0.01f);
}

TEST_CASE("the intro opens on the marks with the ball dead on the spot") {
    // The intro used to show the spawn scatter with the ball dropping and
    // rolling, then snap everyone to formation when the countdown began.
    // Now startMatch resets to formation immediately and the frozen-phase pin
    // holds the ball on the centre spot until play is live.
    Match m;
    REQUIRE(m.match().phase == MatchPhase::MatchIntro);

    World& w = m.world();
    for (int i = 0; i < 3; ++i) {
        const Vec3 spot = w.registry.get<CTransform>(w.ball).pos;
        CHECK(std::abs(spot.x) < 0.01f);
        CHECK(std::abs(spot.z) < 0.01f);
        m.run(1);
    }
}
