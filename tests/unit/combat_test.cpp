// Contact and combat (DESIGN.md 4.3).
//
// The resolution matrix is where this system goes wrong: i-frames, dodges,
// carrying, and the two tackle kinds all interact, and a missed case shows up as
// a tackle that inexplicably does nothing.

#include <doctest/doctest.h>

#include <algorithm>

#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

using namespace fb;

namespace {

// Two opposing characters facing each other, close enough to tackle.
struct Duel {
    Simulation sim{0xC0117D3ULL};
    entt::entity attacker = entt::null;
    entt::entity victim = entt::null;
    entt::entity ball = entt::null;

    explicit Duel(float gap = 1.0f) {
        World& w = sim.world();
        w.initPhysics();
        attacker = spawnCharacter(w, 0, Vec3{0.0f, 0.0f, 0.0f}, 0, Role::Mid);
        victim = spawnCharacter(w, kNoHumanSlot, Vec3{gap, 0.0f, 0.0f}, 1, Role::Mid);
        // Parked in a far corner but still *inside* the arena: putting it
        // outside trips the ball-escape safety net every tick, and a warning
        // that always fires is a warning nobody reads.
        ball = spawnBall(w, Vec3{w.arena.halfExtents.x - 2.0f, w.tuning.ball.radius,
                                 w.arena.halfExtents.z - 2.0f});

        // Attacker faces +x, toward the victim. The victim faces the same way,
        // i.e. away from the attacker, so the ball can be placed in front of them
        // without it landing between the two — where the attacker would simply
        // pick it up before any tackle happened.
        w.registry.get<CCharController>(attacker).yaw = yawFromDirection(Vec3{1.0f, 0.0f, 0.0f});
        w.registry.get<CCharController>(victim).yaw = yawFromDirection(Vec3{1.0f, 0.0f, 0.0f});
    }

    World& world() { return sim.world(); }

    void setInput(Vec2 move, std::uint32_t held = 0) {
        InputFrame frame;
        frame.move = move;
        frame.held = held;
        world().humanInput[0] = frame;
    }

    void run(TickCount ticks) {
        for (TickCount i = 0; i < ticks; ++i) {
            sim.tick();
            world().bus.clearFrameEvents();
        }
    }

    CharState victimState() { return world().registry.get<CCharState>(victim).state; }
    CharState attackerState() { return world().registry.get<CCharState>(attacker).state; }

    // Presses one of the two challenge buttons and lets it play out.
    void tackle(bool slide, TickCount settle = 6) {
        setInput(Vec2{1.0f, 0.0f}, bit(slide ? Button::Slide : Button::Tackle));
        run(1);
        setInput(Vec2{});
        run(settle);
    }

    // Puts the ball in the victim's possession, on their far side so the
    // attacker cannot capture it first.
    bool giveBallToVictim() {
        World& w = world();
        auto& b = w.registry.get<CBall>(ball);
        const Vec3 front = w.registry.get<CTransform>(victim).pos +
                           Vec3{0.7f, w.tuning.ball.radius, 0.0f};
        w.registry.get<CTransform>(ball).pos = front;
        if (w.physics && b.body != kNoBody) w.physics->teleportBody(b.body, front, Vec3{});
        b.captureCooldown = 0;
        for (int i = 0; i < 60; ++i) {
            run(1);
            const auto& current = w.registry.get<CBall>(ball);
            if (current.mode == BallMode::Carried) {
                return current.carrier == World::toId(victim);
            }
        }
        return false;
    }
};

template <typename T>
struct EventCounter {
    int count = 0;
    T last{};
    explicit EventCounter(World& w) {
        w.bus.subscribeSim<T>([this](const T& e) {
            ++count;
            last = e;
        });
    }
};

}  // namespace


TEST_CASE("a tackle travels exactly the distance its tuning promises") {
    // Distance is speed times the travel window, and nothing else: no
    // injection after the state machine, no momentum leaking past the window.
    // Expected values come from the loaded tuning rather than pinned metres,
    // so retuning the game does not break the test — what is pinned is that
    // the sim honours the knobs. (As tuned 2026-08-03: the heavy crosses
    // ~4.1 m — the slide's old range — and the slide bursts ~2.2 m, half its
    // old range and a shade past the heavy's old 2.1 m.)
    for (const bool slide : {false, true}) {
        Duel d(25.0f);   // victim far away: a pure whiff, nothing to interrupt the travel
        World& w = d.world();
        const auto& ct = w.tuning.combat;
        const float travelTicks = static_cast<float>(slide ? ct.slideTravelTicks
                                                           : ct.heavyLungeTicks);
        const float expected =
            (slide ? ct.slideSpeed : ct.heavySpeed) * travelTicks / 60.0f;

        const Vec3 start = w.registry.get<CTransform>(d.attacker).pos;
        d.tackle(slide, 120);   // through active and the whole recover
        const Vec3 end = w.registry.get<CTransform>(d.attacker).pos;
        const float travelled = length(end - start);

        MESSAGE((slide ? "slide" : "heavy"), " travel: ", travelled, " m");
        CHECK(travelled == doctest::Approx(expected).epsilon(0.05));
    }
}

TEST_CASE("a lunge tackle stuns a nearby opponent") {
    Duel d;
    EventCounter<OnTackle> tackles(d.world());

    d.tackle(/*slide=*/false, 12);

    // Two events: the attempt, then the connection.
    CHECK(tackles.count >= 1);
    CHECK(tackles.last.hit);
    CHECK(tackles.last.kind == TackleKind::Heavy);
    CHECK(d.world().registry.all_of<CStun>(d.victim));
}

TEST_CASE("a tackle knocks the victim away from the tackler") {
    Duel d;
    const float before = d.world().registry.get<CTransform>(d.victim).pos.x;
    d.tackle(/*slide=*/false, 20);
    CHECK(d.world().registry.get<CTransform>(d.victim).pos.x > before + 0.3f);
}

TEST_CASE("a tackle out of range does nothing") {
    Duel d(/*gap=*/6.0f);
    EventCounter<OnTackle> tackles(d.world());

    d.tackle(/*slide=*/false, 12);

    CHECK_FALSE(d.world().registry.all_of<CStun>(d.victim));
    CHECK(tackles.last.hit == false);
}

TEST_CASE("a tackle cannot catch someone behind the tackler") {
    // A challenge commits to a direction, which is what makes it beatable.
    Duel d;
    World& w = d.world();
    w.registry.get<CCharController>(d.attacker).yaw = yawFromDirection(Vec3{-1.0f, 0.0f, 0.0f});

    d.setInput(Vec2{-1.0f, 0.0f}, bit(Button::Tackle));
    d.run(1);
    d.setInput(Vec2{});
    d.run(12);

    CHECK_FALSE(w.registry.all_of<CStun>(d.victim));
}

TEST_CASE("i-frames make a tackle whiff") {
    Duel d;
    d.world().registry.emplace<CIFrames>(d.victim, CIFrames{60});

    d.tackle(/*slide=*/false, 12);

    CHECK_FALSE(d.world().registry.all_of<CStun>(d.victim));
}

TEST_CASE("a teammate cannot be tackled") {
    Duel d;
    d.world().registry.get<CTeam>(d.victim).team = 0;  // same side now

    d.tackle(/*slide=*/false, 12);

    CHECK_FALSE(d.world().registry.all_of<CStun>(d.victim));
}

TEST_CASE("a slide tackle steals the ball outright") {
    // The reward for the longer recovery: clean possession rather than a
    // scramble.
    Duel d;
    REQUIRE(d.giveBallToVictim());
    EventCounter<OnPossessionChange> possession(d.world());

    d.tackle(/*slide=*/true, 8);

    const auto& ball = d.world().registry.get<CBall>(d.ball);
    CHECK(ball.mode == BallMode::Carried);
    CHECK(ball.carrier == World::toId(d.attacker));
    CHECK(possession.last.reason == PossessionReason::Steal);
}

TEST_CASE("a lunge pops the ball loose instead of stealing it") {
    Duel d;
    REQUIRE(d.giveBallToVictim());

    d.tackle(/*slide=*/false, 8);

    const auto& ball = d.world().registry.get<CBall>(d.ball);
    CHECK(ball.mode == BallMode::Free);
    CHECK(ball.carrier == kNoEntity);
}

TEST_CASE("the button decides the tier, not the stats") {
    // The two challenges are different moves. Which one lands used to depend on a
    // power-against-defense comparison, so the same button did different things to
    // different players and neither outcome was something you could set out to
    // cause. Now a heavy always floors them and a slide never does — including
    // when the stats say the opposite.
    {
        Duel weakHeavy;
        weakHeavy.world().registry.get<CStats>(weakHeavy.attacker).power = 1.0f;
        weakHeavy.world().registry.get<CStats>(weakHeavy.victim).defense = 10.0f;
        weakHeavy.tackle(/*slide=*/false, 8);
        REQUIRE(weakHeavy.world().registry.all_of<CStun>(weakHeavy.victim));
        CHECK(weakHeavy.world().registry.get<CStun>(weakHeavy.victim).kind ==
              StunKind::Knockdown);
    }
    {
        Duel strongSlide;
        strongSlide.world().registry.get<CStats>(strongSlide.attacker).power = 10.0f;
        strongSlide.world().registry.get<CStats>(strongSlide.victim).defense = 1.0f;
        strongSlide.tackle(/*slide=*/true, 8);
        REQUIRE(strongSlide.world().registry.all_of<CStun>(strongSlide.victim));
        CHECK(strongSlide.world().registry.get<CStun>(strongSlide.victim).kind == StunKind::Soft);
    }
}

TEST_CASE("a heavy is the answer to a player charging a shot") {
    // Charging is slow and vulnerable, and this is why. It no longer takes a stat
    // advantage: the heavy is the move that floors people, and stopping a charge
    // is what it is for.
    Duel d;
    REQUIRE(d.giveBallToVictim());

    // The victim has to genuinely hold the button, not just have the flag set:
    // sysCharState correctly cancels a charge whose button is not down, and it
    // runs before combat resolves.
    d.world().registry.emplace<CHumanControlled>(d.victim, CHumanControlled{1});
    InputFrame victimInput;
    victimInput.held = bit(Button::Shoot);
    d.world().humanInput[1] = victimInput;

    d.world().registry.get<CStats>(d.attacker).power = 1.0f;
    d.world().registry.get<CStats>(d.victim).defense = 10.0f;

    d.run(20);
    REQUIRE(d.world().registry.get<CChargeMeter>(d.victim).charging);

    d.tackle(/*slide=*/false, 8);

    REQUIRE(d.world().registry.all_of<CStun>(d.victim));
    CHECK(d.world().registry.get<CStun>(d.victim).kind == StunKind::Knockdown);
    // And the charge is gone.
    CHECK_FALSE(d.world().registry.get<CChargeMeter>(d.victim).charging);
}

TEST_CASE("a hit applies hitstop to both players") {
    Duel d;
    d.setInput(Vec2{1.0f, 0.0f}, bit(Button::Tackle));
    d.run(1);
    d.setInput(Vec2{});

    // Step until the active window connects.
    bool sawHitstop = false;
    for (int i = 0; i < 20; ++i) {
        d.run(1);
        if (d.world().registry.all_of<CHitstop>(d.victim) &&
            d.world().registry.all_of<CHitstop>(d.attacker)) {
            sawHitstop = true;
            break;
        }
    }
    CHECK(sawHitstop);
}

TEST_CASE("hitstop expires rather than freezing the match forever") {
    Duel d;
    d.tackle(/*slide=*/false, 60);
    CHECK_FALSE(d.world().registry.all_of<CHitstop>(d.attacker));
    CHECK_FALSE(d.world().registry.all_of<CHitstop>(d.victim));
}

TEST_CASE("a whiffed slide is punished far harder than a whiffed heavy") {
    // The entire cost model: no fouls, so a bad challenge costs time.
    const auto recoveryTicks = [](bool slide) {
        Duel d(/*gap=*/8.0f);  // out of range, so it whiffs
        d.tackle(slide, 1);
        int ticks = 0;
        for (; ticks < 200; ++ticks) {
            const CharState state = d.attackerState();
            if (state != CharState::TackleHeavy && state != CharState::SlideTackle &&
                state != CharState::Recover) {
                break;
            }
            d.run(1);
        }
        return ticks;
    };

    CHECK(recoveryTicks(true) > recoveryTicks(false));
}

TEST_CASE("a knocked-down player gets up and is briefly invulnerable") {
    Duel d;
    d.world().registry.get<CStats>(d.attacker).power = 10.0f;
    d.world().registry.get<CStats>(d.victim).defense = 1.0f;
    EventCounter<OnGetUp> getUps(d.world());

    d.tackle(/*slide=*/false, 8);
    REQUIRE(d.victimState() == CharState::KnockedDown);

    // Long enough to cover the knockdown plus rising.
    d.run(d.world().tuning.combat.knockdownTicks +
          d.world().tuning.combat.getUpTicks + 20);

    CHECK(getUps.count >= 1);
    CHECK(d.victimState() != CharState::KnockedDown);
    CHECK(d.world().registry.all_of<CIFrames>(d.victim));
}

TEST_CASE("one tackle connects at most once") {
    Duel d;
    EventCounter<OnKnockdown> knockdowns(d.world());
    d.world().registry.get<CStats>(d.attacker).power = 10.0f;
    d.world().registry.get<CStats>(d.victim).defense = 1.0f;

    d.tackle(/*slide=*/false, 30);

    CHECK(knockdowns.count == 1);
}

TEST_CASE("being driven into the fence is a slam, with the longest stun") {
    Duel d;
    World& w = d.world();

    // Stand the victim against the fence with the attacker facing into it.
    const float halfZ = w.arena.halfExtents.z;
    w.registry.get<CTransform>(d.victim).pos = Vec3{0.0f, 0.0f, halfZ - 0.6f};
    w.registry.get<CTransform>(d.attacker).pos = Vec3{0.0f, 0.0f, halfZ - 1.7f};
    if (w.physics) {
        w.physics->setCharacterPosition(w.registry.get<CCharController>(d.victim).body,
                                        w.registry.get<CTransform>(d.victim).pos);
        w.physics->setCharacterPosition(w.registry.get<CCharController>(d.attacker).body,
                                        w.registry.get<CTransform>(d.attacker).pos);
    }
    w.registry.get<CCharController>(d.attacker).yaw = yawFromDirection(Vec3{0.0f, 0.0f, 1.0f});
    w.registry.get<CStats>(d.attacker).power = 10.0f;
    w.registry.get<CStats>(d.victim).defense = 1.0f;

    EventCounter<OnFenceSlam> slams(w);

    d.setInput(Vec2{0.0f, -1.0f}, bit(Button::Tackle));  // stick "down" is +z
    d.run(1);
    d.setInput(Vec2{});
    d.run(30);

    CHECK(slams.count >= 1);
    if (slams.count >= 1) {
        REQUIRE(w.registry.all_of<CStun>(d.victim));
        CHECK(w.registry.get<CStun>(d.victim).kind == StunKind::FenceSlam);
        CHECK(d.victimState() == CharState::FenceSlammed);
    }
}

TEST_CASE("a stunned player cannot be tackled again mid-stun") {
    Duel d;
    d.tackle(/*slide=*/false, 8);
    REQUIRE(d.world().registry.all_of<CStun>(d.victim));
    const TickCount remaining = d.world().registry.get<CStun>(d.victim).remaining;

    EventCounter<OnTackle> tackles(d.world());
    d.tackle(/*slide=*/false, 4);

    // The second challenge may be attempted, but it must not connect and
    // re-apply a stun.
    CHECK(d.world().registry.get<CStun>(d.victim).remaining <= remaining);
    for (int i = 0; i < tackles.count; ++i) {
        // Nothing to assert per event beyond the stun not being refreshed.
    }
}

TEST_CASE("tackling a player without the ball awards the other team an item") {
    // The original's substitute for a referee: play never stops, but hacking
    // down someone off the ball funds your opponent (DESIGN.md 4.3.1).
    Duel d;
    World& w = d.world();
    const TeamId victimTeam = w.registry.get<CTeam>(d.victim).team;

    // A third player carries the ball, well clear of the duel. The attacker
    // cannot be the carrier — you cannot tackle while holding the ball — so
    // testing this needs someone else on it, which is also the real situation.
    const entt::entity bystander =
        spawnCharacter(w, kNoHumanSlot, Vec3{-10.0f, 0.0f, 6.0f}, 0, Role::Striker);
    auto& ball = w.registry.get<CBall>(d.ball);
    const Vec3 atBystander = w.registry.get<CTransform>(bystander).pos + Vec3{0.0f, 0.22f, 0.6f};
    w.registry.get<CTransform>(d.ball).pos = atBystander;
    if (w.physics) w.physics->teleportBody(ball.body, atBystander, Vec3{});
    ball.mode = BallMode::Carried;
    ball.carrier = World::toId(bystander);
    w.tuning.combat.awardItemWhenBallLoose = false;

    EventCounter<OnOffBallTackle> awards(w);
    const std::uint8_t before = w.pendingItemAwards[victimTeam];

    d.tackle(/*slide=*/false, 8);

    CHECK(awards.count == 1);
    CHECK(awards.last.awardedTeam == victimTeam);
    CHECK(w.pendingItemAwards[victimTeam] == before + 1);
}

TEST_CASE("dispossessing the carrier awards nothing") {
    // A fair challenge on the ball must not be penalised, or defending becomes
    // impossible.
    Duel d;
    REQUIRE(d.giveBallToVictim());
    EventCounter<OnOffBallTackle> awards(d.world());

    d.tackle(/*slide=*/true, 8);

    CHECK(awards.count == 0);
    const TeamId victimTeam = d.world().registry.get<CTeam>(d.victim).team;
    CHECK(d.world().pendingItemAwards[victimTeam] == 0);
}

TEST_CASE("the off-ball award can be switched off") {
    Duel d;
    d.world().tuning.combat.awardItemOnOffBallTackle = false;
    EventCounter<OnOffBallTackle> awards(d.world());

    d.tackle(/*slide=*/false, 8);

    CHECK(awards.count == 0);
}

TEST_CASE("a loose ball does not count as off-ball by default") {
    // Two players contesting a free ball is a different situation from fouling
    // someone off the play; gated behind award_item_when_ball_loose.
    Duel d;  // ball is parked far away and uncarried
    EventCounter<OnOffBallTackle> awards(d.world());

    d.tackle(/*slide=*/false, 8);
    CHECK(awards.count == 0);

    Duel loose;
    loose.world().tuning.combat.awardItemWhenBallLoose = true;
    EventCounter<OnOffBallTackle> looseAwards(loose.world());
    loose.tackle(/*slide=*/false, 8);
    CHECK(looseAwards.count == 1);
}

TEST_CASE("awards saturate rather than wrapping") {
    // A team being repeatedly fouled must not bank an unbounded stack, and the
    // counter is a byte.
    Duel d;
    d.world().tuning.combat.awardItemWhenBallLoose = true;
    const TeamId victimTeam = d.world().registry.get<CTeam>(d.victim).team;

    for (int i = 0; i < 40; ++i) {
        // Clear the stun so the next challenge can connect.
        d.world().registry.remove<CStun>(d.victim);
        d.world().registry.remove<CIFrames>(d.victim);
        d.tackle(/*slide=*/false, 20);
    }
    CHECK(d.world().pendingItemAwards[victimTeam] <= 9);
}

TEST_CASE("combat keeps the simulation deterministic") {
    const auto runOnce = [](std::uint64_t seed) {
        Simulation sim(seed);
        spawnContactScene(sim.world(), 1, 2);
        for (TickCount i = 0; i < 900; ++i) {
            InputFrame frame;
            const float phase = static_cast<float>(i % 70) / 70.0f;
            frame.move = Vec2{std::sin(phase * 6.2831853f), std::cos(phase * 6.2831853f)};
            if (i % 29 == 0) frame.held |= bit(Button::Tackle);
            if (i % 43 == 0) frame.held |= bit(Button::Sprint) | bit(Button::Tackle);
            if (i % 37 == 0) frame.held |= bit(Button::Pass);
            sim.world().humanInput[0] = frame;
            sim.tick();
            sim.world().bus.clearFrameEvents();
        }
        return sim.world().stateHash();
    };

    CHECK(runOnce(0xF19871ULL) == runOnce(0xF19871ULL));
}

// --- sprint steals, carrier-keyed ---------------------------------------------
// The cost of turbo: run the ball into an opponent standing in your path and
// they take it. The trigger is the CARRIER speed — the defender presses
// nothing. An earlier version keyed this to the defender sprint, which read
// as a free tackle; the report that fixed it described the real intent: step
// into the sprinting carrier lane and the ball is yours.

namespace {

// Puts the ball in the attacker possession; the victim starts far enough away
// not to win the capture race.
bool giveBallToAttacker(Duel& d) {
    World& w = d.world();
    auto& b = w.registry.get<CBall>(d.ball);
    const Vec3 front = w.registry.get<CTransform>(d.attacker).pos +
                       Vec3{0.7f, w.tuning.ball.radius, 0.0f};
    w.registry.get<CTransform>(d.ball).pos = front;
    if (w.physics && b.body != kNoBody) w.physics->teleportBody(b.body, front, Vec3{});
    b.captureCooldown = 0;
    for (int i = 0; i < 60; ++i) {
        d.run(1);
        const auto& current = w.registry.get<CBall>(d.ball);
        if (current.mode == BallMode::Carried) return current.carrier == World::toId(d.attacker);
    }
    return false;
}

}  // namespace

TEST_CASE("sprinting the ball into a defender loses it") {
    Duel d(4.0f);
    REQUIRE(giveBallToAttacker(d));

    // Turbo straight at the defender standing in the lane.
    d.setInput(Vec2{1.0f, 0.0f}, bit(Button::Sprint));
    d.run(90);

    CHECK(d.world().registry.get<CBall>(d.ball).carrier == World::toId(d.victim));
}

TEST_CASE("running the ball at a defender keeps it") {
    // The same approach at a jog stays below the steal speed: slowing down is
    // how a carrier shields through traffic.
    Duel d(4.0f);
    REQUIRE(giveBallToAttacker(d));

    d.setInput(Vec2{1.0f, 0.0f});
    d.run(90);

    CHECK(d.world().registry.get<CBall>(d.ball).carrier == World::toId(d.attacker));
}

TEST_CASE("sprinting away from a defender is safe") {
    // The defender must be in the way, not merely on the pitch.
    Duel d(2.0f);
    REQUIRE(giveBallToAttacker(d));

    d.setInput(Vec2{-1.0f, 0.0f}, bit(Button::Sprint));
    d.run(60);

    CHECK(d.world().registry.get<CBall>(d.ball).carrier == World::toId(d.attacker));
}

TEST_CASE("a teammate in the lane never steals") {
    Duel d(4.0f);
    d.world().registry.get<CTeam>(d.victim).team = 0;   // same side now
    REQUIRE(giveBallToAttacker(d));

    d.setInput(Vec2{1.0f, 0.0f}, bit(Button::Sprint));
    d.run(90);

    CHECK(d.world().registry.get<CBall>(d.ball).carrier == World::toId(d.attacker));
}

TEST_CASE("practice difficulty does not steal from a sprinting carrier") {
    // The lowest level must not take the ball by any route, or a Super Strike
    // still cannot be rehearsed. The gate reads the would-be stealer: an AI in
    // the lane stands aside, a human in the lane never does.
    Duel d(4.0f);
    World& w = d.world();
    w.tuning.difficulty.levelCount = 2;
    w.tuning.difficulty.levels[0].allowSprintSteal = false;
    w.tuning.difficulty.levels[1].allowSprintSteal = true;
    w.aiDifficulty = 0;
    REQUIRE(giveBallToAttacker(d));

    d.setInput(Vec2{1.0f, 0.0f}, bit(Button::Sprint));
    d.run(90);
    CHECK(w.registry.get<CBall>(d.ball).carrier == World::toId(d.attacker));
}

TEST_CASE("a carrier may sprint") {
    // Carrying used to disable sprint outright, which made dribbling feel like
    // wading. The carrier is still slower than a free runner, via carrierSpeedScale.
    Duel duel{3.0f};
    REQUIRE(duel.giveBallToVictim());

    World& w = duel.world();
    const entt::entity carrier = duel.victim;
    auto& carrierInput = w.registry.get<CPlayerInput>(carrier);

    float carrying = 0.0f;
    for (TickCount i = 0; i < 40; ++i) {
        carrierInput.frame.move = Vec2{0.0f, 1.0f};
        carrierInput.frame.held = bit(Button::Sprint);
        duel.sim.tick();
        w.bus.clearFrameEvents();
        carrying = std::max(carrying, length(w.registry.get<CCharController>(carrier).velocity));
    }

    const MovementTuning& mt = w.tuning.movement;
    CHECK(carrying > mt.walkSpeed);
    CHECK(carrying == doctest::Approx(mt.sprintSpeed * mt.carrierSpeedScale).epsilon(0.05));
}

// --- how long a challenge costs the victim ------------------------------------
// A tackle whose victim is up again almost immediately is not worth making, and
// the risk/reward loop around charging depends on the punish being real.

namespace {

bool isDown(CharState state) {
    return state == CharState::Stunned || state == CharState::KnockedDown ||
           state == CharState::FenceSlammed || state == CharState::GetUp;
}

// Ticks the victim spends unable to act — the stun and the get-up together, which
// is what the tackler actually buys. Counted from the tick the hit lands rather
// than from the button press, since the windup is the tackler's cost, not theirs.
TickCount ticksDown(Duel& duel, bool slide, TickCount limit = 400) {
    duel.setInput(Vec2{1.0f, 0.0f}, bit(slide ? Button::Slide : Button::Tackle));
    duel.run(1);
    duel.setInput(Vec2{});

    TickCount waited = 0;
    while (!isDown(duel.victimState()) && waited < 60) {
        duel.run(1);
        ++waited;
    }
    if (!isDown(duel.victimState())) return 0;

    TickCount down = 0;
    while (isDown(duel.victimState()) && down < limit) {
        duel.run(1);
        ++down;
    }
    return down;
}

}  // namespace

TEST_CASE("a heavy challenge leaves the victim down for well over a second") {
    Duel duel{1.0f};
    const TickCount down = ticksDown(duel, /*slide=*/false);  // the heavy always floors them
    CAPTURE(down);
    CHECK(down > 90);   // 1.5s at 60Hz
    CHECK(down < 240);  // and not so long it stops being a game
}

TEST_CASE("even a light slide is felt") {
    // The slide is the soft tier — it takes the ball rather than the player — and
    // it still has to cost the victim something.
    Duel duel{1.0f};
    const TickCount down = ticksDown(duel, /*slide=*/true);
    CAPTURE(down);
    CHECK(down > 45);
    CHECK(down < 150);
}

TEST_CASE("a heavy costs the victim far more than a slide") {
    Duel hard{1.0f};
    const TickCount hardDown = ticksDown(hard, /*slide=*/false);

    Duel soft{1.0f};
    const TickCount softDown = ticksDown(soft, /*slide=*/true);

    CAPTURE(hardDown);
    CAPTURE(softDown);
    CHECK(hardDown > softDown + 30);
}

// --- two challenges, two jobs -------------------------------------------------

TEST_CASE("a light slide takes the ball; a heavy spills it") {
    // The whole reason for two buttons. A slide is how you win possession; a heavy
    // is how you stop someone, and it leaves the ball to be fought over.
    {
        Duel slide;
        REQUIRE(slide.giveBallToVictim());
        slide.tackle(/*slide=*/true, 10);

        const auto& ball = slide.world().registry.get<CBall>(slide.ball);
        CHECK(ball.mode == BallMode::Carried);
        CHECK(ball.carrier == World::toId(slide.attacker));
        CHECK(slide.world().registry.get<CStun>(slide.victim).kind == StunKind::Soft);
    }
    {
        Duel heavy;
        REQUIRE(heavy.giveBallToVictim());
        heavy.tackle(/*slide=*/false, 10);

        const auto& ball = heavy.world().registry.get<CBall>(heavy.ball);
        CHECK(ball.mode == BallMode::Free);
        CHECK(ball.carrier == kNoEntity);
        CHECK(heavy.world().registry.get<CStun>(heavy.victim).kind == StunKind::Knockdown);
    }
}

TEST_CASE("sprinting no longer decides which challenge you get") {
    // It used to: sprint + tackle slid. Two moves that do opposite jobs cannot be
    // selected by a modifier held for an unrelated reason — you sprint to close
    // people down, which is exactly when you want the choice.
    //
    // No ball here on purpose. Sprinting into a carrier steals it by contact
    // (§4.3.2b), and the lunge itself is fast enough to trigger that, which would
    // resolve the possession before the challenge ever landed and tell us nothing
    // about which challenge it was.
    Duel duel{1.0f};

    duel.setInput(Vec2{1.0f, 0.0f}, bit(Button::Tackle) | bit(Button::Sprint));
    duel.run(1);
    CHECK(duel.attackerState() == CharState::TackleHeavy);

    duel.setInput(Vec2{});
    duel.run(14);
    REQUIRE(duel.world().registry.all_of<CStun>(duel.victim));
    CHECK(duel.world().registry.get<CStun>(duel.victim).kind == StunKind::Knockdown);
}

TEST_CASE("the heavy is the long challenge; the slide is the short burst") {
    // Retuned 2026-08-03, swapping the old order: the heavy used to launch
    // ~2.1 m and plant while the slide flew ~4.1 m, which had the ranges the
    // wrong way round for the moves' jobs — the committed read is the one that
    // should cross the gap. Now the heavy covers the slide's old ground and
    // the slide bursts about half of its own, still past the heavy's old
    // reach. Measured with no stick input, so all of it comes from the move.
    const auto travel = [](Button button) {
        Duel duel{20.0f};  // nobody to hit; this is about the movement
        const Vec3 start = duel.world().registry.get<CTransform>(duel.attacker).pos;
        duel.setInput(Vec2{}, bit(button));
        duel.run(1);
        duel.setInput(Vec2{});
        duel.run(90);
        return distance(start, duel.world().registry.get<CTransform>(duel.attacker).pos);
    };

    const float heavy = travel(Button::Tackle);
    const float slide = travel(Button::Slide);
    CAPTURE(heavy);
    CAPTURE(slide);

    CHECK(slide > 1.5f);            // still visibly a lunge, not a step
    CHECK(heavy > slide * 1.5f);    // and the heavy clearly out-ranges it
}

TEST_CASE("a tackle stops moving when its travel window closes, even mid-state") {
    // Ground covered and hit window are separate knobs. The slide is the
    // sharp case: its travel window ends while the active window is still
    // open, so the velocity has to die with the leg still out — momentum
    // leaking past the window is exactly how a half-range retune silently
    // becomes no retune at all.
    Duel duel{20.0f};
    duel.setInput(Vec2{}, bit(Button::Slide));
    duel.run(1);
    duel.setInput(Vec2{});

    const CombatTuning& ct = duel.world().tuning.combat;
    duel.run(ct.slideTravelTicks - 2);
    const float duringTravel =
        length(duel.world().registry.get<CCharController>(duel.attacker).velocity);

    duel.run(4);
    const float afterTravel =
        length(duel.world().registry.get<CCharController>(duel.attacker).velocity);

    CAPTURE(duringTravel);
    CAPTURE(afterTravel);
    CHECK(duringTravel > duel.world().tuning.movement.sprintSpeed);
    CHECK(afterTravel < 0.01f);
    // Still sliding, leg out, able to win the ball — just no longer moving.
    CHECK(duel.attackerState() == CharState::SlideTackle);
}

TEST_CASE("a slide that wins the ball gets up with it") {
    // The long recovery is the price of missing. For a while it was charged
    // either way: the slide took the ball cleanly and then lay on it for half a
    // second, which defeats the move — the report that fixed it read "I slide
    // and immediately get the ball, but then my player can't move".
    Duel d;
    REQUIRE(d.giveBallToVictim());

    d.tackle(/*slide=*/true, /*settle=*/2);

    // Wait out the windup, the active window, and the *short* recovery, with a
    // little margin — well under the whiff figure.
    const TickCount upBy = d.world().tuning.combat.slideWindupTicks +
                           d.world().tuning.combat.slideActiveTicks +
                           d.world().tuning.combat.slideRecoverHitTicks + 8;
    d.run(upBy);

    CHECK(d.world().registry.get<CBall>(d.ball).carrier == World::toId(d.attacker));
    CHECK(d.attackerState() != CharState::Recover);
    CHECK(d.attackerState() != CharState::SlideTackle);
}

TEST_CASE("a slide that misses still pays the full whiff") {
    // No ball anywhere near: the same press, the same window, and the floor.
    Duel d(6.0f);   // victim well out of reach

    d.tackle(/*slide=*/true, /*settle=*/2);
    const TickCount shortRecovery = d.world().tuning.combat.slideWindupTicks +
                                    d.world().tuning.combat.slideActiveTicks +
                                    d.world().tuning.combat.slideRecoverHitTicks + 8;
    d.run(shortRecovery);

    // Where the successful slide is already up, the whiff is still down.
    CHECK(d.attackerState() == CharState::Recover);
}
