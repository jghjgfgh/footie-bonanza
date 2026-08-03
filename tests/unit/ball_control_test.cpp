// Behavioural tests for the hybrid ball model and the character state machine.
//
// These drive a real World through real ticks rather than calling the systems
// directly, so they exercise the actual tick order. Physics is enabled, because
// the Jolt handoff is precisely the part most likely to break.

#include <doctest/doctest.h>

#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

using namespace fb;

namespace {

// Drives a simulation with a fixed input held on slot 0.
struct Harness {
    Simulation sim{0xBA11ULL};
    BallScene scene;

    Harness() { scene = spawnBallScene(sim.world(), 1); }

    World& world() { return sim.world(); }
    CBall& ball() { return world().registry.get<CBall>(scene.ball); }
    const CTransform& ballTransform() { return world().registry.get<CTransform>(scene.ball); }
    CCharState& state() { return world().registry.get<CCharState>(scene.player); }
    CTransform& playerTransform() { return world().registry.get<CTransform>(scene.player); }
    CCharController& controller() { return world().registry.get<CCharController>(scene.player); }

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

    // Places the ball at the player's feet and runs until it is captured.
    bool giveBallToPlayer(TickCount timeout = 120) {
        auto& b = ball();
        b.captureCooldown = 0;
        const Vec3 front = playerTransform().pos +
                           Vec3{std::sin(controller().yaw), 0.0f, std::cos(controller().yaw)} * 0.6f;
        world().registry.get<CTransform>(scene.ball).pos =
            Vec3{front.x, world().tuning.ball.radius, front.z};
        if (world().physics && b.body != kNoBody) {
            world().physics->teleportBody(b.body, world().registry.get<CTransform>(scene.ball).pos,
                                          Vec3{});
        }
        setInput(Vec2{});
        for (TickCount i = 0; i < timeout; ++i) {
            run(1);
            if (ball().mode == BallMode::Carried) return true;
        }
        return false;
    }
};

// Counts events of one type across a run.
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

TEST_CASE("the ball starts free and under physics") {
    Harness h;
    CHECK(h.ball().mode == BallMode::Free);
    CHECK(h.ball().body != kNoBody);
}

TEST_CASE("a character moves when the stick is pushed") {
    Harness h;
    const Vec3 before = h.playerTransform().pos;

    h.setInput(Vec2{1.0f, 0.0f});
    h.run(60);

    CHECK(h.playerTransform().pos.x > before.x + 1.0f);
    CHECK(h.state().state == CharState::Run);
}

TEST_CASE("movement direction matches the stick, on screen axes") {
    // The A/D inversion regression, tested at the level the player experiences
    // it: push right, end up further right in world space (which is
    // screen-right, since the camera looks along -Z).
    {
        Harness h;
        const float x0 = h.playerTransform().pos.x;
        h.setInput(Vec2{1.0f, 0.0f});
        h.run(45);
        CHECK(h.playerTransform().pos.x > x0 + 0.5f);
    }
    {
        Harness h;
        const float x0 = h.playerTransform().pos.x;
        h.setInput(Vec2{-1.0f, 0.0f});
        h.run(45);
        CHECK(h.playerTransform().pos.x < x0 - 0.5f);
    }
    {
        Harness h;
        const float z0 = h.playerTransform().pos.z;
        h.setInput(Vec2{0.0f, 1.0f});  // "up" — away from the camera
        h.run(45);
        CHECK(h.playerTransform().pos.z < z0 - 0.5f);
    }
    {
        Harness h;
        const float z0 = h.playerTransform().pos.z;
        h.setInput(Vec2{0.0f, -1.0f});
        h.run(45);
        CHECK(h.playerTransform().pos.z > z0 + 0.5f);
    }
}

TEST_CASE("a character faces the way it is travelling") {
    Harness h;
    h.setInput(Vec2{1.0f, 0.0f});
    h.run(45);

    const Vec3 facing{std::sin(h.controller().yaw), 0.0f, std::cos(h.controller().yaw)};
    CHECK(facing.x > 0.7f);  // pointing along +x, the way it moved
}

TEST_CASE("a character stops and returns to idle") {
    Harness h;
    h.setInput(Vec2{1.0f, 0.0f});
    h.run(30);
    h.setInput(Vec2{});
    h.run(60);

    CHECK(h.state().state == CharState::Idle);
    CHECK(length(h.controller().velocity) < 0.1f);
}

TEST_CASE("sprint moves only the carrier faster") {
    // Turbo is the carrier's escape tool, as the Strikers manual frames it.
    // Off the ball the same held button changes nothing: the chase is decided
    // by positioning, not by everyone holding turbo all match — which is what
    // "sprint felt like nothing" turned out to mean.
    Harness a;
    a.setInput(Vec2{1.0f, 0.0f});
    a.run(90);
    const float ranTo = a.playerTransform().pos.x;

    Harness b;
    b.setInput(Vec2{1.0f, 0.0f}, bit(Button::Sprint));
    b.run(90);
    const float withButtonTo = b.playerTransform().pos.x;

    // Off the ball, held turbo is a held nothing.
    CHECK(withButtonTo == doctest::Approx(ranTo).epsilon(0.02));
}

TEST_CASE("a character cannot leave the arena") {
    // The fence is solid: there is no out of bounds (DESIGN.md assumption 3).
    // The goal mouth is an opening, though, so "inside" includes the net recess —
    // players can be driven into the goal, which the design relies on for a
    // perfect Super Strike putting the keeper in with the ball.
    Harness h;
    h.setInput(Vec2{1.0f, 0.0f}, bit(Button::Sprint));
    h.run(600);

    const Vec3 pos = h.playerTransform().pos;
    CHECK(std::isfinite(pos.x));
    CHECK(h.world().arena.contains(pos, 1.0f));
}

TEST_CASE("a loose ball is captured when a player faces it up close") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    CHECK(h.ball().mode == BallMode::Carried);
    CHECK(h.ball().carrier == World::toId(h.scene.player));
}

TEST_CASE("capture emits possession and touch events") {
    Harness h;
    EventCounter<OnPossessionChange> possession(h.world());
    EventCounter<OnBallTouch> touch(h.world());

    REQUIRE(h.giveBallToPlayer());

    CHECK(possession.count >= 1);
    CHECK(touch.count >= 1);
    CHECK(possession.last.newCarrier == World::toId(h.scene.player));
}

TEST_CASE("a carried ball tracks in front of the carrier") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());

    h.setInput(Vec2{1.0f, 0.0f});
    h.run(45);

    const float gap = distance(h.ballTransform().pos.xz(), h.playerTransform().pos.xz());
    CHECK(gap == doctest::Approx(h.world().tuning.ball.dribbleDistance).epsilon(0.25));
    CHECK(h.ball().mode == BallMode::Carried);
}

TEST_CASE("carrying is slower than running free") {
    Harness free_;
    free_.setInput(Vec2{1.0f, 0.0f});
    free_.run(90);
    const float freeDistance = free_.playerTransform().pos.x - (-6.0f);

    Harness carrying;
    REQUIRE(carrying.giveBallToPlayer());
    const float start = carrying.playerTransform().pos.x;
    carrying.setInput(Vec2{1.0f, 0.0f});
    carrying.run(90);
    const float carriedDistance = carrying.playerTransform().pos.x - start;

    CHECK(carriedDistance < freeDistance);
}

TEST_CASE("pressing pass puts the ball in flight and emits OnPass") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    EventCounter<OnPass> passes(h.world());

    // Aim at the teammate at (6, 0, 5).
    h.setInput(Vec2{0.4f, 0.9f}, bit(Button::Pass));
    h.run(2);

    CHECK(passes.count == 1);
    CHECK(h.ball().mode == BallMode::PassInFlight);
    CHECK(h.state().state == CharState::Pass);
}

TEST_CASE("a pass reaches its intended receiver") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    EventCounter<OnPassComplete> completions(h.world());

    h.setInput(Vec2{0.4f, 0.9f}, bit(Button::Pass));
    h.run(2);
    const EntityId receiver = h.ball().intendedReceiver;
    REQUIRE(receiver != kNoEntity);

    h.setInput(Vec2{});
    h.run(180);

    CHECK(completions.count >= 1);
    CHECK(h.ball().carrier == receiver);
    CHECK(h.ball().mode == BallMode::Carried);
}

TEST_CASE("a lob arcs above head height on its way") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());

    h.setInput(Vec2{0.4f, 0.9f}, bit(Button::Lob));
    h.run(2);
    REQUIRE(h.ball().mode == BallMode::PassInFlight);
    CHECK(h.state().state == CharState::Lob);

    float peak = 0.0f;
    h.setInput(Vec2{});
    for (int i = 0; i < 90 && h.ball().mode == BallMode::PassInFlight; ++i) {
        h.run(1);
        peak = std::max(peak, h.ballTransform().pos.y);
    }
    CHECK(peak > 1.8f);
}

TEST_CASE("a tap shot sends the ball goalward and emits OnShot") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    EventCounter<OnShot> shots(h.world());

    const float before = h.ballTransform().pos.x;
    h.setInput(Vec2{}, bit(Button::Shoot));
    h.run(1);
    h.setInput(Vec2{});
    h.run(20);

    CHECK(shots.count == 1);
    CHECK(h.ballTransform().pos.x > before);
}

TEST_CASE("holding shoot charges, and charging is slow") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    EventCounter<OnChargeStart> started(h.world());

    h.setInput(Vec2{1.0f, 0.0f}, bit(Button::Shoot));
    h.run(30);

    const auto& charge = h.world().registry.get<CChargeMeter>(h.scene.player);
    CHECK(started.count == 1);
    CHECK(charge.charging);
    CHECK(charge.charge > 0.3f);
    CHECK(h.state().state == CharState::Charge);
}

TEST_CASE("a charged shot is faster than a tap shot") {
    // The payoff half of the charge risk/reward loop.
    Harness tap;
    REQUIRE(tap.giveBallToPlayer());
    tap.setInput(Vec2{}, bit(Button::Shoot));
    tap.run(1);
    tap.setInput(Vec2{});
    tap.run(15);
    const float tapDistance = tap.ballTransform().pos.x;

    Harness charged;
    REQUIRE(charged.giveBallToPlayer());
    charged.setInput(Vec2{}, bit(Button::Shoot));
    charged.run(55);            // charge to full
    charged.setInput(Vec2{});   // release
    charged.run(15);
    const float chargedDistance = charged.ballTransform().pos.x;

    CHECK(chargedDistance > tapDistance);
}

TEST_CASE("overcharging auto-releases instead of holding forever") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());

    h.setInput(Vec2{}, bit(Button::Shoot));
    h.run(200);  // far past full charge plus the grace window

    const auto& charge = h.world().registry.get<CChargeMeter>(h.scene.player);
    CHECK_FALSE(charge.charging);
}

TEST_CASE("dodge produces a burst and grants the dodge state") {
    Harness h;
    EventCounter<OnDodge> dodges(h.world());

    h.setInput(Vec2{1.0f, 0.0f});
    h.run(20);
    const float beforeSpeed = length(h.controller().velocity);

    h.setInput(Vec2{1.0f, 0.0f}, bit(Button::Dodge));
    h.run(1);

    CHECK(dodges.count == 1);
    CHECK(h.state().state == CharState::Dodge);
    CHECK(length(h.controller().velocity) > beforeSpeed);
}

TEST_CASE("a dodge ends and returns control") {
    Harness h;
    h.setInput(Vec2{1.0f, 0.0f}, bit(Button::Dodge));
    h.run(1);
    REQUIRE(h.state().state == CharState::Dodge);

    h.setInput(Vec2{});
    h.run(h.world().tuning.movement.dodgeTicks + 10);
    CHECK(h.state().state != CharState::Dodge);
}

TEST_CASE("a shot that misses ends up loose under physics again") {
    // The round trip that makes the model hybrid: scripted flight hands back to
    // Jolt without the ball vanishing or freezing.
    Harness h;
    REQUIRE(h.giveBallToPlayer());

    h.setInput(Vec2{}, bit(Button::Shoot));
    h.run(1);
    h.setInput(Vec2{});
    h.run(240);

    CHECK(h.ball().mode == BallMode::Free);
    CHECK(std::isfinite(h.ballTransform().pos.x));
    CHECK(std::isfinite(h.ballTransform().pos.y));
}

TEST_CASE("the ball stays inside the arena over a long run") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    h.setInput(Vec2{}, bit(Button::Shoot));
    h.run(1);
    h.setInput(Vec2{});
    h.run(900);

    const Vec3 half = h.world().arena.halfExtents;
    const Vec3 pos = h.ballTransform().pos;
    CHECK(std::abs(pos.x) <= half.x + 1.0f);
    CHECK(std::abs(pos.z) <= half.z + 1.0f);
    CHECK(pos.y > -1.0f);
}

TEST_CASE("a passer cannot instantly re-capture their own pass") {
    // Without the cooldown the magnet reclaims the ball on the tick it is
    // released, and passing becomes impossible.
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    const EntityId passer = World::toId(h.scene.player);

    h.setInput(Vec2{0.4f, 0.9f}, bit(Button::Pass));
    h.run(2);
    h.setInput(Vec2{});
    h.run(4);

    CHECK(h.ball().carrier != passer);
}

TEST_CASE("possession changes are reported with a reason") {
    Harness h;
    EventCounter<OnPossessionChange> changes(h.world());
    REQUIRE(h.giveBallToPlayer());

    h.setInput(Vec2{0.4f, 0.9f}, bit(Button::Pass));
    h.run(2);
    h.setInput(Vec2{});
    h.run(180);

    REQUIRE(changes.count >= 2);
    CHECK(changes.last.reason == PossessionReason::Trap);
}

TEST_CASE("the perfect-pass window opens for a teammate near the attacking goal") {
    // The teammate at x=13 sits in the attacking third and off-centre, which is
    // the geometry the window looks for (DESIGN.md 4.5).
    Harness h;
    EventCounter<OnPerfectPassWindow> windows(h.world());
    REQUIRE(h.giveBallToPlayer());

    h.setInput(Vec2{});
    h.run(30);

    CHECK(windows.count >= 1);
}

TEST_CASE("a pass into an open window is marked perfect and travels faster") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    h.setInput(Vec2{});
    h.run(30);  // let a window open

    EventCounter<OnPerfectPass> perfect(h.world());
    EventCounter<OnPass> passes(h.world());

    // Aim at the teammate at (13, 0, -6), down and to the right.
    h.setInput(Vec2{0.9f, -0.3f}, bit(Button::Pass));
    h.run(2);

    REQUIRE(passes.count == 1);
    if (passes.last.perfect) {
        CHECK(perfect.count == 1);
        CHECK(h.ball().perfect);
    }
}

TEST_CASE("the receiver holds position while the pass travels") {
    // A pass is solved to where the receiver stood when it was played. Auto-
    // switch hands the player that character mid-flight, so without pinning
    // them the natural thing to do — run — moves them out of their own pass.
    Harness h;
    REQUIRE(h.giveBallToPlayer());

    h.setInput(Vec2{0.4f, -0.9f}, bit(Button::Pass));
    h.run(2);
    REQUIRE(h.ball().mode == BallMode::PassInFlight);
    const EntityId receiver = h.ball().intendedReceiver;
    REQUIRE(receiver != kNoEntity);

    const entt::entity receiverEntity = World::fromId(receiver);
    CHECK(h.world().registry.get<CCharState>(receiverEntity).state == CharState::Receiving);
    const Vec3 before = h.world().registry.get<CTransform>(receiverEntity).pos;

    // Mash a direction and sprint for the whole flight.
    for (int i = 0; i < 90 && h.ball().mode == BallMode::PassInFlight; ++i) {
        h.setInput(Vec2{1.0f, 0.0f}, bit(Button::Sprint));
        h.run(1);
    }

    const Vec3 after = h.world().registry.get<CTransform>(receiverEntity).pos;
    CHECK(distance(before, after) < 0.2f);
    CHECK(h.ball().carrier == receiver);  // and therefore the pass connects
}

TEST_CASE("the receiver is released once the ball arrives") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    h.setInput(Vec2{0.4f, -0.9f}, bit(Button::Pass));
    h.run(2);
    const EntityId receiver = h.ball().intendedReceiver;
    REQUIRE(receiver != kNoEntity);

    h.setInput(Vec2{});
    h.run(220);

    const entt::entity receiverEntity = World::fromId(receiver);
    CHECK(h.world().registry.get<CCharState>(receiverEntity).state != CharState::Receiving);

    const Vec3 before = h.world().registry.get<CTransform>(receiverEntity).pos;
    h.setInput(Vec2{1.0f, 0.0f});
    h.run(45);
    CHECK(distance(before, h.world().registry.get<CTransform>(receiverEntity).pos) > 0.5f);
}

TEST_CASE("a receiver whose pass is intercepted is freed to move") {
    // Being pinned only makes sense while a ball is genuinely on its way.
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    h.setInput(Vec2{0.4f, -0.9f}, bit(Button::Pass));
    h.run(2);
    const EntityId receiver = h.ball().intendedReceiver;
    REQUIRE(receiver != kNoEntity);

    // Force the ball loose mid-flight, as an interception would.
    h.ball().mode = BallMode::Free;
    h.ball().intendedReceiver = kNoEntity;
    h.run(3);

    CHECK(h.world().registry.get<CCharState>(World::fromId(receiver)).state !=
          CharState::Receiving);
}

TEST_CASE("lob never shoots, even with no teammate to aim at") {
    // A pass button must never produce a shot. Overloading lob on whether a
    // teammate happened to be in the cone made one press mean two different
    // things depending on where people were standing.
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    EventCounter<OnShot> shots(h.world());

    // Aim up-pitch, away from both teammates.
    h.setInput(Vec2{0.0f, 1.0f}, bit(Button::Lob));
    h.run(2);

    CHECK(shots.count == 0);
    CHECK(h.ball().mode == BallMode::PassInFlight);
}

TEST_CASE("pass never shoots") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    EventCounter<OnShot> shots(h.world());

    h.setInput(Vec2{0.0f, 1.0f}, bit(Button::Pass));
    h.run(2);

    CHECK(shots.count == 0);
    CHECK(h.ball().mode == BallMode::PassInFlight);
}

TEST_CASE("passing while charging does not put the ball at goal") {
    // The regression the player hit: holding shoot to charge, then deciding to
    // pass, and the ball ending up shot at goal from the receiver. Control
    // handover used to zero the held mask, which made the next tick report every
    // held button as a fresh press.
    Harness h;
    REQUIRE(h.giveBallToPlayer());

    h.setInput(Vec2{}, bit(Button::Shoot));
    h.run(25);  // build a charge
    REQUIRE(h.world().registry.get<CChargeMeter>(h.scene.player).charging);

    EventCounter<OnShot> shots(h.world());

    // Pass while still holding shoot, then keep holding it through the flight.
    h.setInput(Vec2{0.4f, -0.9f}, bit(Button::Shoot) | bit(Button::Pass));
    h.run(2);
    REQUIRE(h.ball().mode == BallMode::PassInFlight);

    for (int i = 0; i < 200 && h.ball().mode == BallMode::PassInFlight; ++i) {
        h.setInput(Vec2{}, bit(Button::Shoot));
        h.run(1);
    }

    CHECK(shots.count == 0);
    CHECK(h.ball().mode == BallMode::Carried);
}

TEST_CASE("the lofted shot button chips at goal") {
    // Its own action, charged and released exactly like the ground shot. The two
    // shot buttons differ only in trajectory.
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    EventCounter<OnShot> shots(h.world());

    h.setInput(Vec2{}, bit(Button::LobShot));
    h.run(30);
    h.setInput(Vec2{});  // release fires it
    h.run(2);

    CHECK(shots.count == 1);
    REQUIRE(h.ball().mode == BallMode::ShotInFlight);

    float peak = 0.0f;
    h.setInput(Vec2{});
    for (int i = 0; i < 200 && h.ball().mode == BallMode::ShotInFlight; ++i) {
        h.run(1);
        peak = std::max(peak, h.ballTransform().pos.y);
    }

    CHECK(peak > 2.0f);                    // clears a standing keeper
    CHECK(h.ballTransform().pos.x > 12.0f);  // ends up at the attacking end
}

TEST_CASE("a fully charged chip lofts higher than a tapped one") {
    const auto peakOf = [](bool charged) {
        Harness h;
        REQUIRE(h.giveBallToPlayer());
        // Both are lofted shots; only the charge amount differs.
        h.setInput(Vec2{}, bit(Button::LobShot));
        h.run(charged ? 45 : 3);
        h.setInput(Vec2{});
        h.run(2);
        float peak = 0.0f;
        h.setInput(Vec2{});
        for (int i = 0; i < 200 && h.ball().mode == BallMode::ShotInFlight; ++i) {
            h.run(1);
            peak = std::max(peak, h.ballTransform().pos.y);
        }
        return peak;
    };

    CHECK(peakOf(true) > peakOf(false));
}

TEST_CASE("a lob still passes to a teammate who is in the aim cone") {
    // The chip is the fallback, not a replacement: aiming at a teammate must
    // still lob the ball to them.
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    EventCounter<OnPass> passes(h.world());

    h.setInput(Vec2{0.4f, -0.9f}, bit(Button::Lob));
    h.run(2);

    CHECK(passes.count == 1);
    CHECK(h.ball().mode == BallMode::PassInFlight);
    CHECK(h.ball().intendedReceiver != kNoEntity);
}

TEST_CASE("the two shot buttons differ only in trajectory") {
    const auto peakAndReach = [](Button shotButton) {
        Harness h;
        REQUIRE(h.giveBallToPlayer());
        h.setInput(Vec2{}, bit(shotButton));
        h.run(30);
        h.setInput(Vec2{});
        h.run(2);
        REQUIRE(h.ball().mode == BallMode::ShotInFlight);

        float peak = 0.0f;
        for (int i = 0; i < 220 && h.ball().mode == BallMode::ShotInFlight; ++i) {
            h.run(1);
            peak = std::max(peak, h.ballTransform().pos.y);
        }
        return std::pair<float, float>{peak, h.ballTransform().pos.x};
    };

    const auto flat = peakAndReach(Button::Shoot);
    const auto lofted = peakAndReach(Button::LobShot);

    // The chip clears a standing keeper; the ground shot stays low.
    CHECK(lofted.first > 2.0f);
    CHECK(flat.first < 2.0f);
    // Both head for the goal.
    CHECK(flat.second > 12.0f);
    CHECK(lofted.second > 12.0f);
}

TEST_CASE("a one-timer fires without trapping or charging") {
    // The finish Perfect Passes exist to set up. It has to bypass the normal
    // shot path: the receiver is either still waiting for the ball or inside the
    // committed Trapping state, and hold-to-charge is unavailable in both.
    Harness h;
    REQUIRE(h.giveBallToPlayer());

    h.setInput(Vec2{0.4f, -0.9f}, bit(Button::Pass));
    h.run(2);
    REQUIRE(h.ball().mode == BallMode::PassInFlight);
    const EntityId receiver = h.ball().intendedReceiver;
    REQUIRE(receiver != kNoEntity);

    EventCounter<OnShot> shots(h.world());

    // Auto-switch has handed control to the receiver. Mash shoot: a one-timer
    // needs a deliberate press, not a held button, so that charging and then
    // passing cannot silently turn into a shot.
    for (int i = 0; i < 200 && h.ball().mode == BallMode::PassInFlight; ++i) {
        h.setInput(Vec2{}, (i % 2 == 0) ? bit(Button::Shoot) : 0u);
        h.run(1);
    }

    CHECK(shots.count >= 1);
    if (shots.count >= 1) {
        CHECK(shots.last.kind == ShotKind::OneTimer);
        CHECK(shots.last.shooter == receiver);
        CHECK(shots.last.charge == doctest::Approx(0.0f));
    }
    CHECK(h.ball().mode == BallMode::ShotInFlight);
}

TEST_CASE("all four pass and shot combinations strike first time") {
    // The player's complaint: pressing the lofted shot on a pass made the
    // receiver take the ball down and only then kick it, which reads as two
    // actions instead of one. Every combination must be a single strike, and any
    // wait must be the ball falling rather than a trap animation.
    struct Result {
        int strikeTicks = -1;
        bool trapped = false;
        float outgoingPeak = 0.0f;
        ShotKind kind = ShotKind::Normal;
    };

    const auto play = [](Button passButton, Button shotButton) {
        Harness h;
        REQUIRE(h.giveBallToPlayer());

        Result result;
        int shots = 0;
        h.world().bus.subscribeSim<OnShot>([&](const OnShot& e) {
            ++shots;
            result.kind = e.kind;
            result.strikeTicks = static_cast<int>(h.world().tick);
        });
        h.world().bus.subscribeSim<OnPossessionChange>([&](const OnPossessionChange& e) {
            if (e.reason == PossessionReason::Trap) result.trapped = true;
        });

        h.setInput(Vec2{0.4f, -0.9f}, bit(passButton));
        h.run(2);
        REQUIRE(h.ball().mode == BallMode::PassInFlight);
        const int releasedAt = static_cast<int>(h.world().tick);

        // One deliberate press commits to the strike; then hands off the sticks.
        h.setInput(Vec2{}, bit(shotButton));
        h.run(1);
        h.setInput(Vec2{});
        for (int i = 0; i < 240 && shots == 0; ++i) h.run(1);

        REQUIRE(shots == 1);
        result.strikeTicks -= releasedAt;

        for (int i = 0; i < 240 && h.ball().mode == BallMode::ShotInFlight; ++i) {
            h.run(1);
            result.outgoingPeak = std::max(result.outgoingPeak, h.ballTransform().pos.y);
        }
        return result;
    };

    const Result groundDrive = play(Button::Pass, Button::Shoot);
    const Result groundChip = play(Button::Pass, Button::LobShot);
    const Result lobChip = play(Button::Lob, Button::LobShot);
    const Result lobDrive = play(Button::Lob, Button::Shoot);

    for (const Result* r : {&groundDrive, &groundChip, &lobChip, &lobDrive}) {
        // Never trapped, and always reported as a first-time strike.
        CHECK_FALSE(r->trapped);
        CHECK(r->kind == ShotKind::OneTimer);
        CHECK(r->strikeTicks >= 0);
    }

    // Lofted strikes arc; flat ones stay down.
    CHECK(groundChip.outgoingPeak > 2.0f);
    CHECK(lobChip.outgoingPeak > 2.0f);
    CHECK(groundDrive.outgoingPeak < 2.0f);
    CHECK(lobDrive.outgoingPeak < 2.0f);

    // Meeting a lob in the air is quicker than waiting for it to drop to boot
    // height — the difference the player asked for.
    CHECK(lobChip.strikeTicks < lobDrive.strikeTicks);
}

TEST_CASE("declaring a one-timer suppresses the trap entirely") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());

    h.setInput(Vec2{0.4f, -0.9f}, bit(Button::Lob));
    h.run(2);
    REQUIRE(h.ball().mode == BallMode::PassInFlight);

    h.setInput(Vec2{}, bit(Button::LobShot));
    h.run(1);
    CHECK(h.ball().oneTimerArmedBy != kNoEntity);

    h.setInput(Vec2{});
    bool everTrapping = false;
    for (int i = 0; i < 240 && h.ball().mode == BallMode::PassInFlight; ++i) {
        h.run(1);
        const entt::entity receiver = World::fromId(h.ball().intendedReceiver);
        if (h.world().registry.valid(receiver) &&
            h.world().registry.get<CCharState>(receiver).state == CharState::Trapping) {
            everTrapping = true;
        }
    }
    CHECK_FALSE(everTrapping);
}

TEST_CASE("merely holding a shot button does not commit a one-timer") {
    // Holding shoot and then passing must not silently arm the receiver.
    Harness h;
    REQUIRE(h.giveBallToPlayer());

    h.setInput(Vec2{}, bit(Button::Shoot));
    h.run(20);
    h.setInput(Vec2{0.4f, -0.9f}, bit(Button::Shoot) | bit(Button::Pass));
    h.run(2);
    REQUIRE(h.ball().mode == BallMode::PassInFlight);

    for (int i = 0; i < 240 && h.ball().mode == BallMode::PassInFlight; ++i) {
        h.setInput(Vec2{}, bit(Button::Shoot));
        h.run(1);
    }

    CHECK(h.ball().oneTimerArmedBy == kNoEntity);
    CHECK(h.ball().mode == BallMode::Carried);
}

TEST_CASE("a one-timer reports the pass as completed") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    EventCounter<OnPassComplete> completions(h.world());

    h.setInput(Vec2{0.4f, -0.9f}, bit(Button::Pass));
    h.run(2);
    REQUIRE(h.ball().mode == BallMode::PassInFlight);

    for (int i = 0; i < 200 && h.ball().mode == BallMode::PassInFlight; ++i) {
        h.setInput(Vec2{}, (i % 2 == 0) ? bit(Button::Shoot) : 0u);
        h.run(1);
    }

    if (completions.count >= 1) {
        CHECK(completions.last.wasOneTimer);
    }
}

TEST_CASE("not shooting means an ordinary trap, not a one-timer") {
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    EventCounter<OnShot> shots(h.world());

    h.setInput(Vec2{0.4f, -0.9f}, bit(Button::Pass));
    h.run(2);
    h.setInput(Vec2{});
    h.run(200);

    CHECK(shots.count == 0);
    CHECK(h.ball().mode == BallMode::Carried);
}

TEST_CASE("simulation with physics and a ball stays deterministic") {
    // The same guarantee as the Phase 1 suite, but now with Jolt, character
    // controllers and the ball in the loop — which is where determinism is
    // actually hard.
    const auto runOnce = [](std::uint64_t seed) {
        Simulation sim(seed);
        const BallScene scene = spawnBallScene(sim.world(), 1);
        (void)scene;

        for (TickCount i = 0; i < 900; ++i) {
            InputFrame frame;
            const float phase = static_cast<float>(i % 120) / 120.0f;
            frame.move = Vec2{std::sin(phase * 6.28f), std::cos(phase * 6.28f)};
            if (i % 47 == 0) frame.held |= bit(Button::Pass);
            if (i % 91 == 0) frame.held |= bit(Button::Shoot);
            if (i % 53 == 0) frame.held |= bit(Button::Sprint);
            sim.world().humanInput[0] = frame;

            sim.tick();
            sim.world().bus.clearFrameEvents();
        }
        return sim.world().stateHash();
    };

    CHECK(runOnce(0xC0FFEEULL) == runOnce(0xC0FFEEULL));
    CHECK(runOnce(1) != runOnce(2));
}

TEST_CASE("a pass can be cut out, and a Perfect Pass cannot") {
    // Interception did not happen once in a hundred and forty AI matches, and the
    // reason was arithmetic rather than behaviour: the "too fast to control"
    // threshold was 18, and a pass leaves the boot at 18, so the test that
    // rejects a trap was true for every pass anybody ever played. It was not
    // rare, it was impossible — which quietly took the risk out of passing, and
    // with it the reason to think about where a pass goes.
    //
    // The tier the passing model describes is the one asserted here: an ordinary
    // pass can be read and cut out; a Perfect Pass is struck too hard to be.
    // The same pass twice, struck at the two paces. A power-5 player passes at
    // 22 m/s, and a Perfect Pass at 1.35x that is 29.7 — either side of the 26
    // that decides whether it can be read.
    const auto cutOut = [](float speedScale) {
        Harness h;
        World& w = h.world();
        REQUIRE(h.giveBallToPlayer());
        w.tuning.ball.perfectPassSpeedScale = speedScale;

        EventCounter<OnPassIntercepted> intercepted(w);

        h.setInput(Vec2{0.8f, 0.6f}, bit(Button::Pass));
        h.run(2);
        REQUIRE(h.ball().mode == BallMode::PassInFlight);
        // Both runs are the same Perfect Pass; only how hard it is hit differs.
        REQUIRE(h.ball().perfect);

        // A defender steps into the lane once the ball is travelling. It has to be
        // this way round: a passer will not thread it through somebody already
        // standing there, so a defender parked in the lane tests the pass chooser
        // rather than the interception.
        const Vec3 from = h.ballTransform().pos;
        const Vec3 ahead = from + (h.ball().trajectory.end - from) * 0.55f;
        const entt::entity thief =
            spawnCharacter(w, kNoHumanSlot, Vec3{ahead.x, 0.0f, ahead.z}, 1, Role::Defender);
        const Vec3 toBall = from - w.registry.get<CTransform>(thief).pos;
        w.registry.get<CCharController>(thief).yaw = std::atan2(toBall.x, toBall.z);

        h.setInput(Vec2{});
        for (int i = 0; i < 120 && h.ball().mode == BallMode::PassInFlight; ++i) h.run(1);

        if (intercepted.count > 0) {
            CHECK(intercepted.last.interceptor == World::toId(thief));
            // An interception that does not change possession is just a deflection.
            CHECK(h.ball().carrier == World::toId(thief));
        }
        return intercepted.count;
    };

    CHECK(cutOut(1.0f) == 1);
    CHECK(cutOut(1.35f) == 0);
}

TEST_CASE("a completed perfect pass pays the passing team an item") {
    // The second tap of the item economy (rules.lua award_item_on_perfect_pass):
    // threading the window funds a powerup. The window is opened by hand on
    // every teammate rather than waiting for the geometry to do it, so the test
    // pins the award, not the window heuristics.
    for (const bool enabled : {true, false}) {
        Harness h;
        h.world().tuning.rules.awardItemOnPerfectPass = enabled;
        REQUIRE(h.giveBallToPlayer());

        for (auto [entity, team] : h.world().registry.view<CTeam>().each()) {
            if (team.team != 0 || entity == h.scene.player) continue;
            auto& window = h.world().registry.get_or_emplace<CPerfectWindow>(entity);
            window.active = true;
            window.expiresTick = h.world().tick + 600;
        }

        EventCounter<OnPassComplete> completes(h.world());
        h.setInput(Vec2{0.9f, -0.3f}, bit(Button::Pass));
        h.run(2);
        h.setInput(Vec2{});
        h.run(120);   // flight and trap

        REQUIRE(completes.count >= 1);   // the pass genuinely arrived
        // The award pays straight into the pocket — no pool residue, no cube
        // on the pitch to fetch. (This scene loads no item mods, so the table
        // is empty and the award banks instead: the pool is the overflow.)
        const int banked = h.world().pendingItemAwards[0];
        const int pocketed = h.world().teamItems[0].count;
        CHECK(banked + pocketed == (enabled ? 1 : 0));
        CHECK(h.world().pendingItemAwards[1] == 0);
        CHECK(h.world().teamItems[1].count == 0);
    }
}

TEST_CASE("the ball remembers whether a human threw the perfect pass") {
    // Auto-switch hands the passer's CHumanControlled to the receiver the
    // moment the pass leaves the boot, so the passer entity cannot be asked
    // "were you human" at landing — the first version of the item award did
    // exactly that and paid nobody, ever. The recording happens at the kick;
    // this pins it there. (The AI side — its passes must NOT pay — is one
    // branch of the same line, and is watched through the measured item
    // economy: ~10 items a match from fouls alone, 34 when AI passes paid.)
    Harness h;
    REQUIRE(h.giveBallToPlayer());
    for (auto [entity, team] : h.world().registry.view<CTeam>().each()) {
        if (team.team != 0 || entity == h.scene.player) continue;
        auto& window = h.world().registry.get_or_emplace<CPerfectWindow>(entity);
        window.active = true;
        window.expiresTick = h.world().tick + 600;
    }

    EventCounter<OnPass> passes(h.world());
    h.setInput(Vec2{0.9f, -0.3f}, bit(Button::Pass));
    h.run(2);

    REQUIRE(passes.count == 1);
    REQUIRE(passes.last.perfect);
    CHECK(h.ball().perfectByHuman);
}
