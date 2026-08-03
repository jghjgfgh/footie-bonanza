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

TEST_CASE("the windup slows the world instead of stopping it") {
    // The freeze made the meter uncontestable by construction; now the world
    // runs at world_slow_scale, so a defender who was already closing arrives
    // at a crawl. Nobody is hitstopped, and a moving defender still covers
    // ground — but visibly less of it than at full speed.
    SuperScene s;
    World& w = s.world();
    const entt::entity defender =
        spawnCharacter(w, kNoHumanSlot, Vec3{-4.0f, 0.0f, 6.0f}, 1, Role::Mid);
    w.registry.emplace<CHumanControlled>(defender, CHumanControlled{1});

    float slowedTravel = -1.0f;
    for (int i = 0; i < 300; ++i) {
        InputFrame frame;
        frame.held |= bit(Button::Shoot);
        InputFrame defenderFrame;
        defenderFrame.move = Vec2{1.0f, 0.0f};
        w.humanInput[1] = defenderFrame;
        s.step(frame);

        CHECK_FALSE(w.registry.all_of<CHitstop>(s.keeper));
        CHECK_FALSE(w.registry.all_of<CHitstop>(defender));

        if (s.state() == CharState::SuperWindup && slowedTravel < 0.0f) {
            const float before = w.registry.get<CTransform>(defender).pos.x;
            for (int t = 0; t < 30 && s.state() == CharState::SuperWindup; ++t) {
                w.humanInput[1] = defenderFrame;
                s.step(frame);
            }
            slowedTravel = w.registry.get<CTransform>(defender).pos.x - before;
            break;
        }
    }

    REQUIRE(slowedTravel >= 0.0f);          // the windup was reached and measured
    CHECK(slowedTravel > 0.05f);            // the world is not frozen
    // Thirty ticks of running covers metres at full speed; at the slow scale it
    // covers roughly a third. Anything under half is proof the crawl applied.
    CHECK(slowedTravel < 0.5f * 6.0f * 30.0f / 60.0f);
}



TEST_CASE("a tackle landing mid-meter cancels the strike") {
    // The other half of slowing instead of stopping: being caught mid-cinematic
    // is now the price of charging with company around. The defender spawns
    // beside wherever the kickoff formation actually put the captain — the
    // first draft planted it at the captain's SPAWN point and whiffed a heavy
    // at empty grass twenty-six metres from the meter it was meant to cancel.
    SuperScene s;
    World& w = s.world();
    const Vec3 captainAt = w.registry.get<CTransform>(s.captain).pos;
    const entt::entity defender =
        spawnCharacter(w, kNoHumanSlot, captainAt + Vec3{1.2f, 0.0f, 0.0f}, 1, Role::Mid);
    w.registry.emplace<CHumanControlled>(defender, CHumanControlled{1});
    w.registry.get<CCharController>(defender).yaw = yawFromDirection(Vec3{-1.0f, 0.0f, 0.0f});

    int superShots = 0;
    w.bus.subscribeSim<OnShot>([&](const OnShot& e) {
        if (e.kind == ShotKind::Super) ++superShots;
    });
    bool sawMeter = false;
    for (int i = 0; i < 400; ++i) {
        InputFrame frame;
        // Charge until the meter opens, then wait: a held button reads as the
        // first click, and a clicked-out meter fires before any tackle lands.
        if (s.state() != CharState::SuperMeter) frame.held |= bit(Button::Shoot);
        InputFrame defenderFrame;
        if (s.state() == CharState::SuperMeter) {
            sawMeter = true;
            defenderFrame.held = bit(Button::Tackle);
        }
        w.humanInput[1] = defenderFrame;
        s.step(frame);

        if (sawMeter && w.registry.all_of<CStun>(s.captain)) break;
    }

    REQUIRE(sawMeter);
    REQUIRE(w.registry.all_of<CStun>(s.captain));   // the tackle landed
    // The strike died with it: no super ever fired, and the meter is gone.
    // (A NORMAL shot later is fine — the captain gets up and plays on.)
    CHECK(superShots == 0);
    CHECK_FALSE(w.registry.all_of<CSuperMeter>(s.captain));
    for (int i = 0; i < 30; ++i) s.step(InputFrame{});
    CHECK(superShots == 0);
}
