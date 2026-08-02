// Shared-button reconciliation (the GameCube layout's grammar, sim side).
//
// On the manual's pad most buttons mean two things: A is pass and switch, Y is
// deke and big hit. The pad reports both actions and the sim keeps whichever
// applies — which only works if the one that did not apply is consumed rather
// than left buffered, because a buffered press outlives the moment and fires at
// the first tick it becomes legal. The bugs these tests pin are of exactly that
// shape: you deke, get tackled, and your buffered "big hit" fires by itself; you
// pass, and the same press switches you away from the pass you just played.

#include <doctest/doctest.h>

#include <cmath>

#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

using namespace fb;

namespace {

struct Harness {
    Simulation sim{0xBA11ULL};
    BallScene scene;

    Harness() { scene = spawnBallScene(sim.world(), 1); }

    World& world() { return sim.world(); }
    CBall& ball() { return world().registry.get<CBall>(scene.ball); }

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

    bool giveBallToPlayer(TickCount timeout = 120) {
        auto& b = ball();
        b.captureCooldown = 0;
        auto& controller = world().registry.get<CCharController>(scene.player);
        const Vec3 front = world().registry.get<CTransform>(scene.player).pos +
                           Vec3{std::sin(controller.yaw), 0.0f, std::cos(controller.yaw)} * 0.6f;
        world().registry.get<CTransform>(scene.ball).pos =
            Vec3{front.x, world().tuning.ball.radius, front.z};
        if (world().physics && b.body != kNoBody) {
            world().physics->teleportBody(b.body,
                                          world().registry.get<CTransform>(scene.ball).pos,
                                          Vec3{});
        }
        setInput(Vec2{});
        for (TickCount i = 0; i < timeout; ++i) {
            run(1);
            if (ball().mode == BallMode::Carried) return true;
        }
        return false;
    }

    entt::entity controlled() {
        for (auto [entity, human] : world().registry.view<CHumanControlled>().each()) {
            if (human.slot == 0) return entity;
        }
        return entt::null;
    }
};

// The shared-Y press, exactly as the pad reports it.
constexpr std::uint32_t kSharedY = bit(Button::Dodge) | bit(Button::Tackle) | bit(Button::Slide);

}  // namespace

TEST_CASE("shared Y off the ball is the challenge, and the deke stays down") {
    Harness h;
    int dodges = 0;
    h.world().bus.subscribeSim<OnDodge>([&](const OnDodge&) { ++dodges; });

    h.setInput(Vec2{}, kSharedY);
    h.run(2);
    h.setInput(Vec2{});
    h.run(30);

    // The challenge fired — both pressed resolves to the slide, as ever — and
    // the paired deke did not fire after it.
    CHECK(dodges == 0);
}

TEST_CASE("shared Y with the ball is the deke, and no challenge fires later") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    // Capturing ends in a committed Trapping state; the press waits for it to
    // finish or expires trying, so the deke is pressed once settled.
    h.run(20);

    int dodges = 0;
    int tackles = 0;
    h.world().bus.subscribeSim<OnDodge>([&](const OnDodge&) { ++dodges; });
    h.world().bus.subscribeSim<OnTackle>([&](const OnTackle&) { ++tackles; });

    h.setInput(Vec2{}, kSharedY);
    h.run(2);
    h.setInput(Vec2{});
    CHECK(dodges == 1);

    // Dodging with the ball can lose it; the buffered challenge from the same
    // physical press must not fire the moment it becomes legal.
    h.run(40);
    CHECK(tackles == 0);
}

TEST_CASE("the carrier's switch press is eaten, not deferred") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    // Compared by id throughout: doctest's expression decomposition and
    // entt::entity do not get along.
    const entt::entity before = h.controlled();
    REQUIRE(h.world().registry.valid(before));

    // Switch while carrying: nothing, now or later. On the GameCube pad this
    // press was a pass; even on a keyboard, switching away from your own ball
    // is not a thing anyone means.
    h.setInput(Vec2{}, bit(Button::Switch));
    h.run(2);
    h.setInput(Vec2{});
    h.run(2);
    CHECK(World::toId(h.controlled()) == World::toId(before));

    // The ball is taken away by hand — a unit test may cheat — and the press
    // must not have survived to fire now that switching is legal again.
    auto& ball = h.ball();
    ball.carrier = kNoEntity;
    ball.mode = BallMode::Free;
    h.run(4);
    CHECK(World::toId(h.controlled()) == World::toId(before));
}

TEST_CASE("sprint is the carrier's tool and does nothing off the ball") {
    Harness h;

    // Off the ball: turbo held, legs ordinary.
    h.setInput(Vec2{1.0f, 0.0f}, bit(Button::Sprint));
    h.run(30);
    {
        const entt::entity who = h.controlled();
        REQUIRE(h.world().registry.valid(who));
        CHECK(h.world().registry.get<CCharState>(who).state == CharState::Run);
    }

    // With it: the same held button is the turbo run.
    h.setInput(Vec2{});
    REQUIRE(h.giveBallToPlayer());
    h.run(20);
    h.setInput(Vec2{1.0f, 0.0f}, bit(Button::Sprint));
    h.run(30);
    {
        const entt::entity who = h.controlled();
        REQUIRE(h.world().registry.valid(who));
        CHECK(h.world().registry.get<CCharState>(who).state == CharState::Sprint);
    }
}
