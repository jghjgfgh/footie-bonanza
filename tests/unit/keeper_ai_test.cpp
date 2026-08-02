// Goalkeeper (DESIGN.md 4.6) and field AI (DESIGN.md 4.8).

#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <map>
#include <vector>

#include "footie/sim/ball_trajectory.h"
#include "footie/core/tuning.h"
#include "footie/sim/rules.h"
#include "footie/sim/sim_saveload.h"
#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

using namespace fb;

namespace {

// A full match, with the clock shortened so a whole one fits in a test.
struct Match {
    Simulation sim{0x4A11ULL};
    BallScene scene;

    explicit Match(int humans = 0) {
        World& w = sim.world();
        w.tuning.rules.halfLengthTicks = 1200;
        w.tuning.rules.matchIntroTicks = 5;
        w.tuning.rules.kickoffCountdownTicks = 5;
        w.tuning.rules.goalCelebrationTicks = 10;
        w.tuning.rules.halfTimeTicks = 5;
        scene = spawnMatchScene(w, humans);
        // spawnMatchScene starts the match, so re-apply the shortened clock.
        w.match.clockRemaining = w.tuning.rules.halfLengthTicks;
    }

    World& world() { return sim.world(); }

    void run(TickCount ticks) {
        for (TickCount i = 0; i < ticks; ++i) {
            sim.tick();
            world().bus.clearFrameEvents();
        }
    }

    entt::entity keeperOf(TeamId team) {
        for (auto [entity, keeper, teamComponent] :
             world().registry.view<CKeeper, CTeam>().each()) {
            if (teamComponent.team == team) return entity;
        }
        return entt::null;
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

// Drives a shot at the given team's goal from `from`, and reports the outcome.
ShotOutcome shootAtGoal(Match& m, TeamId defendingTeam, Vec3 from, float speed,
                        ShotKind kind = ShotKind::Normal, float charge = 0.0f) {
    World& w = m.world();
    ShotOutcome outcome = ShotOutcome::Miss;
    bool resolved = false;
    w.bus.subscribeSim<OnShotResolved>([&](const OnShotResolved& e) {
        outcome = e.outcome;
        resolved = true;
    });

    const float goalX = (defendingTeam == 0) ? -w.arena.halfExtents.x : w.arena.halfExtents.x;
    auto& ball = w.registry.get<CBall>(w.ball);
    ball.mode = BallMode::ShotInFlight;
    ball.carrier = kNoEntity;
    ball.shotKind = kind;
    ball.shotCharge = charge;
    ball.shotWasPerfect = false;
    ball.trajectory = solveShot(from, Vec3{goalX, 1.0f, 0.0f}, speed, 0.0f, w.tuning.ball.radius);
    ball.trajTick = 0;
    w.registry.get<CTransform>(w.ball).pos = from;
    w.ballPreviousPos = from;
    if (w.physics) w.physics->setBallSimulated(ball.body, false);

    for (int i = 0; i < 200 && !resolved; ++i) m.run(1);
    return outcome;
}

}  // namespace

TEST_CASE("a match has five players a side, one of them a keeper") {
    Match m;
    std::map<int, int> perTeam;
    int keepers = 0;
    for (const entt::entity entity : m.world().registry.view<CTeam, CCharController>()) {
        ++perTeam[m.world().registry.get<CTeam>(entity).team];
        if (m.world().registry.all_of<CKeeper>(entity)) ++keepers;
    }
    CHECK(perTeam[0] == 5);
    CHECK(perTeam[1] == 5);
    CHECK(keepers == 2);
}

TEST_CASE("keepers are never handed to a human") {
    // DESIGN.md assumption 2: the keeper is AI-only.
    Match m(/*humans=*/4);
    for (const entt::entity entity : m.world().registry.view<CKeeper>()) {
        CHECK_FALSE(m.world().registry.all_of<CHumanControlled>(entity));
    }
}

TEST_CASE("the keeper holds a position in front of its own goal") {
    Match m;
    m.run(300);

    World& w = m.world();
    const entt::entity keeper = m.keeperOf(0);
    REQUIRE((keeper != entt::null));
    const Vec3 pos = w.registry.get<CTransform>(keeper).pos;

    // Team 0 defends -x.
    CHECK(pos.x < -w.arena.halfExtents.x * 0.6f);
    CHECK(std::abs(pos.z) < w.arena.goalHalfWidth + 2.0f);
}

TEST_CASE("a shot at goal is always resolved one way or the other") {
    Match m;
    m.run(60);
    const Vec3 from{-m.world().arena.halfExtents.x + 6.0f, 0.5f, 0.0f};
    const ShotOutcome outcome = shootAtGoal(m, 0, from, 24.0f);

    // Whatever happens, the keeper reached a decision rather than ignoring it.
    CHECK((outcome == ShotOutcome::Save || outcome == ShotOutcome::Parry ||
           outcome == ShotOutcome::Goal));
}

TEST_CASE("the save decision is taken once, at shot time") {
    // The design's central keeper choice: one roll when the shot is struck, then
    // the outcome is played out (DESIGN.md 4.6). Re-rolling per tick would make
    // the same shot resolve differently depending on frame timing.
    Match m;
    m.run(60);

    World& w = m.world();
    const entt::entity keeper = m.keeperOf(0);
    auto& ball = w.registry.get<CBall>(w.ball);

    const Vec3 from{-w.arena.halfExtents.x + 8.0f, 0.5f, 0.0f};
    ball.mode = BallMode::ShotInFlight;
    ball.carrier = kNoEntity;
    ball.trajectory = solveShot(from, Vec3{-w.arena.halfExtents.x, 1.0f, 0.0f}, 20.0f, 0.0f,
                                w.tuning.ball.radius);
    ball.trajTick = 0;
    w.registry.get<CTransform>(w.ball).pos = from;

    m.run(1);
    auto& keeperState = w.registry.get<CKeeper>(keeper);
    REQUIRE(keeperState.hasDecision);
    const ShotOutcome decided = keeperState.decided;

    // The decision must not change while the ball is still travelling.
    for (int i = 0; i < 10 && w.registry.get<CKeeper>(keeper).hasDecision; ++i) {
        m.run(1);
        CHECK(w.registry.get<CKeeper>(keeper).decided == decided);
    }
}

TEST_CASE("a one-timer is harder to save than an ordinary shot") {
    // The payoff for the whole passing game: the keeper has less to work with.
    const auto saveRate = [](ShotKind kind, bool perfect) {
        int saves = 0;
        constexpr int kTrials = 40;
        for (int trial = 0; trial < kTrials; ++trial) {
            Simulation sim(0x5000ULL + static_cast<std::uint64_t>(trial));
            World& w = sim.world();
            w.tuning.rules.matchIntroTicks = 1;
            w.tuning.rules.kickoffCountdownTicks = 1;
            spawnMatchScene(w, 0);
            for (int i = 0; i < 30; ++i) {
                sim.tick();
                w.bus.clearFrameEvents();
            }

            bool saved = false;
            w.bus.subscribeSim<OnShotResolved>([&](const OnShotResolved& e) {
                saved = e.outcome == ShotOutcome::Save || e.outcome == ShotOutcome::Parry;
            });

            const Vec3 from{-w.arena.halfExtents.x + 7.0f, 0.5f, 0.0f};
            auto& ball = w.registry.get<CBall>(w.ball);
            ball.mode = BallMode::ShotInFlight;
            ball.carrier = kNoEntity;
            ball.shotKind = kind;
            ball.shotWasPerfect = perfect;
            ball.trajectory = solveShot(from, Vec3{-w.arena.halfExtents.x, 1.0f, 0.0f}, 26.0f,
                                        0.0f, w.tuning.ball.radius);
            ball.trajTick = 0;
            w.registry.get<CTransform>(w.ball).pos = from;
            if (w.physics) w.physics->setBallSimulated(ball.body, false);

            for (int i = 0; i < 120; ++i) {
                sim.tick();
                w.bus.clearFrameEvents();
            }
            if (saved) ++saves;
        }
        return saves;
    };

    const int ordinary = saveRate(ShotKind::Normal, false);
    const int oneTimer = saveRate(ShotKind::OneTimer, false);
    const int perfect = saveRate(ShotKind::OneTimer, true);

    CAPTURE(ordinary);
    CAPTURE(oneTimer);
    CAPTURE(perfect);
    CHECK(oneTimer <= ordinary);
    CHECK(perfect <= oneTimer);
}

TEST_CASE("carrying the ball too close to the keeper gets you flattened") {
    // The original's answer to walking the ball into the net: the keeper knocks
    // you down and takes it. Its own move rather than a tackle, because a tackle
    // can whiff and that would leave walking it in viable.
    Match m;
    m.run(60);
    World& w = m.world();
    const entt::entity keeper = m.keeperOf(0);
    REQUIRE((keeper != entt::null));

    // An opponent carrying the ball, right on top of the keeper.
    const entt::entity attacker =
        spawnCharacter(w, kNoHumanSlot,
                       w.registry.get<CTransform>(keeper).pos + Vec3{1.2f, 0.0f, 0.0f}, 1,
                       Role::Striker);
    auto& ball = w.registry.get<CBall>(w.ball);
    ball.mode = BallMode::Carried;
    ball.carrier = World::toId(attacker);
    if (w.physics) w.physics->setBallSimulated(ball.body, false);

    EventCounter<OnKnockdown> knockdowns(w);
    m.run(10);

    CHECK(knockdowns.count >= 1);
    CHECK(w.registry.all_of<CStun>(attacker));
    if (w.registry.all_of<CStun>(attacker)) {
        CHECK(w.registry.get<CStun>(attacker).kind == StunKind::Knockdown);
    }
    // And the keeper has the ball.
    CHECK(w.registry.get<CBall>(w.ball).carrier == World::toId(keeper));
}

TEST_CASE("the keeper does not smother a player who has no ball") {
    // Otherwise it would incur the off-ball tackle penalty every time someone
    // ran past, funding the opposition for nothing.
    Match m;
    m.run(60);
    World& w = m.world();
    const entt::entity keeper = m.keeperOf(0);

    const entt::entity loiterer =
        spawnCharacter(w, kNoHumanSlot,
                       w.registry.get<CTransform>(keeper).pos + Vec3{1.2f, 0.0f, 0.0f}, 1,
                       Role::Striker);
    // Ball parked far away and uncarried.
    auto& ball = w.registry.get<CBall>(w.ball);
    ball.mode = BallMode::Free;
    ball.carrier = kNoEntity;

    // Counted for the KEEPER only. This used to assert zero awards anywhere on
    // the pitch, which pinned the whole match's flow to one seed: any AI making
    // an off-ball challenge in the window failed a test about the keeper.
    int keeperAwards = 0;
    w.bus.subscribeSim<OnOffBallTackle>([&](const OnOffBallTackle& e) {
        if (e.tackler == World::toId(keeper)) ++keeperAwards;
    });
    m.run(30);

    CHECK(keeperAwards == 0);
    CHECK_FALSE(w.registry.all_of<CStun>(loiterer));
}

TEST_CASE("i-frames protect a player from being smothered again immediately") {
    Match m;
    m.run(60);
    World& w = m.world();
    const entt::entity keeper = m.keeperOf(0);

    const entt::entity attacker =
        spawnCharacter(w, kNoHumanSlot,
                       w.registry.get<CTransform>(keeper).pos + Vec3{1.2f, 0.0f, 0.0f}, 1,
                       Role::Striker);
    w.registry.emplace<CIFrames>(attacker, CIFrames{120});
    auto& ball = w.registry.get<CBall>(w.ball);
    ball.mode = BallMode::Carried;
    ball.carrier = World::toId(attacker);

    EventCounter<OnKnockdown> knockdowns(w);
    m.run(20);

    CHECK(knockdowns.count == 0);
}

TEST_CASE("the keeper stays near his own goal rather than chasing upfield") {
    // Smothering must not become a licence to roam; a keeper stranded upfield is
    // an open goal.
    Match m;
    World& w = m.world();
    float furthest = 0.0f;
    for (int i = 0; i < 3000; ++i) {
        m.run(1);
        const entt::entity keeper = m.keeperOf(0);
        if (keeper == entt::null) continue;
        const float fromGoal =
            std::abs(w.registry.get<CTransform>(keeper).pos.x + w.arena.halfExtents.x);
        furthest = std::max(furthest, fromGoal);
    }
    CAPTURE(furthest);
    CHECK(furthest < w.tuning.keeper.smotherMaxDistance + 6.0f);
}

TEST_CASE("the AI shoots from outside the smother zone instead of dribbling in") {
    // A keeper who punishes closeness is only fair if the AI knows to stop short.
    // Without that it walks into the zone every attack and never shoots at all.
    //
    // Asserts that shooting happens, not how often. The rate is a balance
    // question that legitimately moves whenever pressing or the keeper is tuned,
    // and a test pinned to it just breaks every time someone tunes the game.
    Match m;
    EventCounter<OnShot> shots(m.world());
    m.run(7200);  // two simulated minutes

    CAPTURE(shots.count);
    CHECK(shots.count > 0);
}

TEST_CASE("a keeper who catches the ball distributes it rather than holding it") {
    Match m;
    m.run(60);
    World& w = m.world();
    const entt::entity keeper = m.keeperOf(0);

    // Hand the keeper the ball directly.
    auto& ball = w.registry.get<CBall>(w.ball);
    auto& keeperState = w.registry.get<CKeeper>(keeper);
    ball.mode = BallMode::Carried;
    ball.carrier = World::toId(keeper);
    keeperState.state = KeeperState::HoldingBall;
    keeperState.ticksInState = 0;
    if (w.physics) w.physics->setBallSimulated(ball.body, false);

    m.run(w.tuning.keeper.holdTicks + 30);

    // No longer holding it.
    CHECK(w.registry.get<CBall>(w.ball).carrier != World::toId(keeper));
}

TEST_CASE("an AI match produces football rather than milling about") {
    // A blunt shape check. The precise numbers are a tuning question, but zero
    // shots or zero passes over several minutes means the AI is broken, which is
    // exactly what a stale-score bug in the action selector produced.
    Match m;
    EventCounter<OnShot> shots(m.world());
    EventCounter<OnPass> passes(m.world());
    EventCounter<OnPossessionChange> possession(m.world());

    m.run(3600);  // one simulated minute

    CAPTURE(shots.count);
    CAPTURE(passes.count);
    CAPTURE(possession.count);
    CHECK(shots.count > 0);
    CHECK(passes.count > 0);
    CHECK(possession.count > 5);
}

TEST_CASE("the AI keeps a shape instead of all chasing the ball") {
    Match m;
    m.run(600);

    // Mean pairwise distance between team 0's field players. Everyone converging
    // on the ball is the classic failure, and zones exist to prevent it.
    std::vector<Vec3> positions;
    for (auto [entity, transform, team] : m.world().registry.view<CTransform, CTeam>().each()) {
        if (team.team != 0 || team.role == Role::Keeper) continue;
        positions.push_back(transform.pos);
    }
    REQUIRE(positions.size() >= 3);

    float total = 0.0f;
    int pairs = 0;
    for (std::size_t i = 0; i < positions.size(); ++i) {
        for (std::size_t j = i + 1; j < positions.size(); ++j) {
            total += distance(positions[i], positions[j]);
            ++pairs;
        }
    }
    const float mean = total / static_cast<float>(pairs);
    CAPTURE(mean);
    CHECK(mean > 4.0f);
}

TEST_CASE("an AI match reaches a conclusion") {
    // Golden goal with an AI too passive to score would never end.
    Match m;
    for (int i = 0; i < 40000 && m.world().match.phase != MatchPhase::MatchEnd; ++i) m.run(1);
    CHECK(m.world().match.phase == MatchPhase::MatchEnd);
}

TEST_CASE("you can pick your player during the kickoff countdown") {
    // The countdown is exactly when you want to choose who to control, and
    // freezing play used to wipe the switch press along with everything else.
    Match m(/*humans=*/1);
    World& w = m.world();
    // A realistic countdown: the fixture shortens it to a few ticks, which is
    // not long enough to actually be inside the phase while testing it.
    w.tuning.rules.kickoffCountdownTicks = 120;

    // Get into the countdown, where play is frozen.
    for (int i = 0; i < 400 && w.match.phase != MatchPhase::Kickoff; ++i) m.run(1);
    REQUIRE(w.match.phase == MatchPhase::Kickoff);
    REQUIRE(w.match.inputFrozen());

    const auto controlled = [&]() -> entt::entity {
        for (const entt::entity entity : w.registry.view<CHumanControlled>()) return entity;
        return entt::null;
    };
    const entt::entity before = controlled();
    REQUIRE((before != entt::null));

    InputFrame frame;
    frame.held = bit(Button::Switch);
    w.humanInput[0] = frame;
    m.run(1);
    w.humanInput[0] = InputFrame{};
    m.run(3);

    CHECK((controlled() != before));
    CHECK((controlled() != entt::null));
}

TEST_CASE("freezing play still blocks movement and actions") {
    // Exempting the switch button must not accidentally unfreeze everything else.
    Match m(/*humans=*/1);
    World& w = m.world();
    w.tuning.rules.kickoffCountdownTicks = 120;
    for (int i = 0; i < 400 && w.match.phase != MatchPhase::Kickoff; ++i) m.run(1);
    REQUIRE(w.match.phase == MatchPhase::Kickoff);

    entt::entity player = entt::null;
    for (const entt::entity entity : w.registry.view<CHumanControlled>()) player = entity;
    REQUIRE((player != entt::null));
    const Vec3 before = w.registry.get<CTransform>(player).pos;

    InputFrame frame;
    frame.move = Vec2{1.0f, 0.0f};
    frame.held = bit(Button::Sprint) | bit(Button::Shoot) | bit(Button::Tackle);
    for (int i = 0; i < 20 && w.match.phase == MatchPhase::Kickoff; ++i) {
        w.humanInput[0] = frame;
        m.run(1);
    }

    CHECK(distance(before, w.registry.get<CTransform>(player).pos) < 0.2f);
    CHECK_FALSE(w.registry.all_of<CTackle>(player));
}

// How far the AI actually travels over `ticks`, averaged per player, with the
// human driven so the pitch is not stalled by a controlled character standing
// still.
//
// Path length rather than start-to-end displacement. Displacement scores a player
// who runs out and back as motionless, and it falls whenever stun durations rise —
// which made a tuning change to knockdown length look like the freeze regression
// this guards against. Path length asks the question the test means: is anyone
// still playing?
static float aiMovement(Match& m, TickCount ticks) {
    World& w = m.world();
    std::vector<std::pair<EntityId, Vec3>> last;
    std::vector<float> travelled;
    for (const entt::entity e : w.registry.view<CTransform, CAIBrain>()) {
        last.emplace_back(World::toId(e), w.registry.get<CTransform>(e).pos);
        travelled.push_back(0.0f);
    }

    for (TickCount i = 0; i < ticks; ++i) {
        InputFrame frame;
        frame.move = Vec2{(i / 30) % 2 ? 1.0f : -1.0f, 0.3f};
        w.humanInput[0] = frame;
        m.run(1);

        for (std::size_t p = 0; p < last.size(); ++p) {
            const Vec3 now = w.registry.get<CTransform>(World::fromId(last[p].first)).pos;
            travelled[p] += distance(last[p].second, now);
            last[p].second = now;
        }
    }

    float total = 0.0f;
    for (const float distanceRun : travelled) total += distanceRun;
    return travelled.empty() ? 0.0f : total / static_cast<float>(travelled.size());
}

TEST_CASE("the AI keeps playing while the ball is in flight and after it lands") {
    // The reported freeze: after a lob into the opposition half the AI stopped
    // moving and only twitched when the player walked into them — that twitch
    // being separation steering, the one thing still pushing them.
    //
    // Two causes, both the same shape: chasing and pressing were scored on
    // absolute distance, and the utility reached zero well inside a pitch
    // length. Nobody went for a loose ball beyond about nine metres and nobody
    // pressed a carrier beyond six, so both teams simply held station.
    Match m(/*humans=*/1);
    m.run(120);

    entt::entity human = entt::null;
    for (const entt::entity e : m.world().registry.view<CHumanControlled>()) human = e;
    REQUIRE((human != entt::null));

    World& w = m.world();
    // Put the human deep in the opposition half with the ball, as reported.
    const Vec3 farSide{w.arena.halfExtents.x - 6.0f, 0.0f, 4.0f};
    w.registry.get<CTransform>(human).pos = farSide;
    if (w.physics) {
        w.physics->setCharacterPosition(w.registry.get<CCharController>(human).body, farSide);
    }
    auto& ball = w.registry.get<CBall>(w.ball);
    ball.mode = BallMode::Carried;
    ball.carrier = World::toId(human);
    ball.lastTouchTeam = 0;
    if (w.physics) w.physics->setBallSimulated(ball.body, false);

    // Thresholds are a long way below what a playing team covers (measured: ~6.5m
    // per player while the human carries, ~11m over the three seconds after the
    // lob lands) and a long way above the frozen case, which was a few centimetres
    // of separation twitch.
    const float carrying = aiMovement(m, 90);
    CAPTURE(carrying);
    CHECK(carrying > 3.0f);

    // Lob it away and keep watching, through the flight and well beyond.
    InputFrame lob;
    lob.move = Vec2{-0.8f, 0.2f};
    lob.held = bit(Button::Lob);
    w.humanInput[0] = lob;
    m.run(1);
    w.humanInput[0] = InputFrame{};

    const float duringFlight = aiMovement(m, 45);
    const float afterwards = aiMovement(m, 180);
    CAPTURE(duringFlight);
    CAPTURE(afterwards);
    CHECK(duringFlight > 1.0f);
    CHECK(afterwards > 5.0f);
}

TEST_CASE("someone always goes for a loose ball") {
    // A ball nobody owns must be contested, however far away it is. Scoring the
    // chase on absolute distance meant a loose ball in the far half was worth
    // less than standing still, so it just sat there.
    Match m;
    m.run(120);
    World& w = m.world();

    // Drop the ball in a far corner, uncontested.
    const Vec3 corner{w.arena.halfExtents.x - 3.0f, w.tuning.ball.radius,
                      w.arena.halfExtents.z - 3.0f};
    auto& ball = w.registry.get<CBall>(w.ball);
    ball.mode = BallMode::Free;
    ball.carrier = kNoEntity;
    w.registry.get<CTransform>(w.ball).pos = corner;
    if (w.physics) {
        w.physics->setBallSimulated(ball.body, true);
        w.physics->teleportBody(ball.body, corner, Vec3{});
    }

    // Someone should end up closer to it than anyone started.
    float nearestBefore = 1000.0f;
    for (const entt::entity e : w.registry.view<CTransform, CAIBrain>()) {
        nearestBefore = std::min(nearestBefore,
                                 distance(w.registry.get<CTransform>(e).pos, corner));
    }
    m.run(200);
    float nearestAfter = 1000.0f;
    for (const entt::entity e : w.registry.view<CTransform, CAIBrain>()) {
        nearestAfter = std::min(nearestAfter,
                                distance(w.registry.get<CTransform>(e).pos, corner));
    }

    CAPTURE(nearestBefore);
    CAPTURE(nearestAfter);
    CHECK(nearestAfter < nearestBefore);
}

TEST_CASE("a full AI match stays deterministic") {
    const auto runOnce = [](std::uint64_t seed) {
        Simulation sim(seed);
        World& w = sim.world();
        w.tuning.rules.halfLengthTicks = 900;
        w.tuning.rules.matchIntroTicks = 2;
        w.tuning.rules.kickoffCountdownTicks = 2;
        spawnMatchScene(w, 0);
        for (TickCount i = 0; i < 3000; ++i) {
            sim.tick();
            w.bus.clearFrameEvents();
        }
        return w.stateHash();
    };
    CHECK(runOnce(0xA11DE7ULL) == runOnce(0xA11DE7ULL));
    CHECK(runOnce(1) != runOnce(2));
}

// --- difficulty (DESIGN.md 4.8) ----------------------------------------------
// The point of the lowest level is that rare mechanics can be rehearsed: if the
// opponents still take the ball off you, you never get to the interesting part.

namespace {

// Loads the difficulty levels this repository actually ships, so these tests
// describe what a player gets rather than what a fixture invented.
bool loadShippedDifficulty(World& w) {
    const std::filesystem::path repoTuning = std::filesystem::path(FOOTIE_SOURCE_DIR) / "tuning";
    if (!std::filesystem::is_directory(repoTuning)) return false;
    TuningStore store;
    if (!store.loadAll(repoTuning.string())) return false;
    w.tuning.difficulty = store.tables().difficulty;
    return true;
}

}  // namespace

TEST_CASE("the lowest difficulty never tackles and its keeper never smothers") {
    Match match;
    World& w = match.world();
    if (!loadShippedDifficulty(w)) return;
    w.aiDifficulty = 0;

    EventCounter<OnTackle> tackles{w};
    EventCounter<OnKnockdown> knockdowns{w};

    match.run(1800);

    CHECK(tackles.count == 0);
    CHECK(knockdowns.count == 0);
    for (auto [entity, keeper] : w.registry.view<CKeeper>().each()) {
        CHECK(keeper.state != KeeperState::Smothering);
    }
}

TEST_CASE("the highest difficulty does tackle") {
    // The counterpart to the test above: it has to be the difficulty doing the
    // work, not the fixture being too quiet for anything to happen.
    Match match;
    World& w = match.world();
    if (!loadShippedDifficulty(w)) return;
    w.aiDifficulty = w.tuning.difficulty.levelCount - 1;

    EventCounter<OnTackle> tackles{w};
    match.run(1800);

    CHECK(tackles.count > 0);
}

TEST_CASE("the active difficulty defaults to the last level the file defines") {
    Match match;
    World& w = match.world();
    if (!loadShippedDifficulty(w)) return;

    // World::aiDifficulty starts past the end on purpose, so adding a level to
    // difficulty.lua changes the default without touching any C++.
    REQUIRE(w.tuning.difficulty.levelCount >= 2);
    CHECK(w.difficulty().allowTackle ==
          w.tuning.difficulty.level(w.tuning.difficulty.levelCount - 1).allowTackle);
    CHECK(w.difficulty().pressNearest ==
          doctest::Approx(w.tuning.difficulty.level(w.tuning.difficulty.levelCount - 1)
                              .pressNearest));
}

TEST_CASE("difficulty survives a save and restore") {
    // It changes match outcomes, so it is simulation state: a rollback that lost
    // it would resimulate with different opponents.
    Match match;
    World& w = match.world();
    w.aiDifficulty = 1;
    match.run(30);

    SimSnapshotState state;
    saveSimState(w, state);
    w.aiDifficulty = 0;
    REQUIRE(restoreSimState(w, state));
    CHECK(w.aiDifficulty == 1);
}

TEST_CASE("a loose ball rolling at the goal is the keeper's problem too") {
    // The keeper used to react only to a ball in ShotInFlight, which meant anything
    // that stopped being a shot — deflected, or simply having run out of trajectory
    // a few metres out — became invisible to it and rolled in unopposed. A keeper
    // that only blocks shots is not a keeper.
    Match m;
    m.run(30);

    World& w = m.world();
    const entt::entity keeper = m.keeperOf(0);
    REQUIRE(w.registry.valid(keeper));

    // A ball trundling toward team 0's goal from just outside the box, as a
    // deflection or a spilled parry would.
    const float goalX = -w.arena.halfExtents.x;
    const Vec3 from{goalX + 9.0f, 0.11f, 1.0f};
    auto& ball = w.registry.get<CBall>(w.ball);
    ball.mode = BallMode::Free;
    ball.carrier = kNoEntity;
    ball.lastToucher = kNoEntity;
    w.registry.get<CTransform>(w.ball).pos = from;
    w.ballPreviousPos = from;
    if (w.physics) {
        w.physics->setBallSimulated(ball.body, true);
        w.physics->teleportBody(ball.body, from, Vec3{-7.0f, 0.0f, 0.0f});
    }

    EventCounter<OnGoal> goals(w);
    for (int i = 0; i < 150 && goals.count == 0; ++i) {
        m.run(1);
        const auto& state = w.registry.get<CKeeper>(keeper);
        // Reacting at all is the point: tracking, diving, or already holding it.
        if (state.state != KeeperState::Positioning) break;
    }

    const auto& state = w.registry.get<CKeeper>(keeper);
    CAPTURE(static_cast<int>(state.state));
    CHECK(state.state != KeeperState::Positioning);
    CHECK(goals.count == 0);
}

TEST_CASE("a keeper gets one roll per touch, not one per tick") {
    // The decision is meant to be taken once when the ball is struck. It was in
    // fact re-taken whenever the keeper's read of the flight flickered — a fresh
    // roll each time, so a single shot was contested several times over and the
    // keeper was far harder to beat than any number in the tuning file said. It was
    // invisible because each individual roll used the tuned chance.
    Match m;
    m.run(30);

    World& w = m.world();
    const entt::entity keeper = m.keeperOf(0);
    REQUIRE(w.registry.valid(keeper));

    int decisions = 0;
    ShotOutcome first = ShotOutcome::Miss;
    bool sawFirst = false;

    // Count how many times the recorded decision changes hands for one shot.
    const float goalX = -w.arena.halfExtents.x;
    const Vec3 from{goalX + 14.0f, 0.4f, 2.0f};
    auto& ball = w.registry.get<CBall>(w.ball);
    ball.mode = BallMode::ShotInFlight;
    ball.carrier = kNoEntity;
    ball.lastToucher = World::toId(m.scene.player);
    ball.shotKind = ShotKind::Normal;
    ball.shotCharge = 0.5f;
    ball.trajectory = solveShot(from, Vec3{goalX, 1.0f, 0.0f}, 24.0f, 0.0f, w.tuning.ball.radius);
    ball.trajTick = 0;
    w.registry.get<CTransform>(w.ball).pos = from;
    w.ballPreviousPos = from;
    if (w.physics) w.physics->setBallSimulated(ball.body, false);

    bool hadDecision = false;
    for (int i = 0; i < 120; ++i) {
        m.run(1);
        const auto& state = w.registry.get<CKeeper>(keeper);
        if (state.hasDecision && !hadDecision) {
            ++decisions;
            if (!sawFirst) {
                first = state.decided;
                sawFirst = true;
            }
        }
        hadDecision = state.hasDecision;
    }

    CAPTURE(decisions);
    CAPTURE(static_cast<int>(first));
    CHECK(decisions <= 1);
}
