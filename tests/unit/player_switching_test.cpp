// Control handover tests (DESIGN.md 3.6).
//
// The headline case is the one that unblocks judging ball feel at all: pass to a
// teammate and end up controlling them, so the pass-and-finish loop is playable
// by one person.

#include <doctest/doctest.h>

#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"
#include "footie/sim/systems.h"

using namespace fb;

namespace {

struct Harness {
    Simulation sim{0x5171C4ULL};
    BallScene scene;

    Harness() { scene = spawnBallScene(sim.world(), 1); }

    World& world() { return sim.world(); }
    CBall& ball() { return world().registry.get<CBall>(scene.ball); }

    void setInput(Vec2 move, std::uint32_t held = 0, int slot = 0) {
        InputFrame frame;
        frame.move = move;
        frame.held = held;
        world().humanInput[static_cast<std::size_t>(slot)] = frame;
    }

    void run(TickCount ticks) {
        for (TickCount i = 0; i < ticks; ++i) {
            sim.tick();
            world().bus.clearFrameEvents();
        }
    }

    entt::entity controlled(int slot = 0) {
        for (auto [entity, human] : world().registry.view<CHumanControlled>().each()) {
            if (human.slot == slot) return entity;
        }
        return entt::null;
    }

    int controlledCount() {
        return static_cast<int>(world().registry.view<CHumanControlled>().size());
    }

    bool giveBallTo(entt::entity player) {
        auto& b = ball();
        b.captureCooldown = 0;
        const auto& transform = world().registry.get<CTransform>(player);
        const auto& controller = world().registry.get<CCharController>(player);
        const Vec3 front =
            transform.pos + Vec3{std::sin(controller.yaw), 0.0f, std::cos(controller.yaw)} * 0.6f;
        world().registry.get<CTransform>(scene.ball).pos =
            Vec3{front.x, world().tuning.ball.radius, front.z};
        if (world().physics && b.body != kNoBody) {
            world().physics->teleportBody(
                b.body, world().registry.get<CTransform>(scene.ball).pos, Vec3{});
        }
        setInput(Vec2{});
        for (int i = 0; i < 120; ++i) {
            run(1);
            if (ball().mode == BallMode::Carried && ball().carrier == World::toId(player)) {
                return true;
            }
        }
        return false;
    }

    // Passes toward the teammate at (6, 0, 5). With the camera convention,
    // that is +x and -y in stick space from the spawn at (-6, 0, -4).
    void pass() {
        setInput(Vec2{0.4f, -0.9f}, bit(Button::Pass));
        run(2);
    }
};

}  // namespace

TEST_CASE("control follows a pass to its receiver") {
    // Without this a solo player cannot hit a one-timer, and Perfect Passes are
    // a co-op-only mechanic (DESIGN.md 3.6).
    Harness h;
    const entt::entity passer = h.controlled();
    REQUIRE((passer != entt::null));
    REQUIRE(h.giveBallTo(passer));

    h.pass();
    const EntityId receiver = h.ball().intendedReceiver;
    REQUIRE(receiver != kNoEntity);

    CHECK(World::toId(h.controlled()) == receiver);
    CHECK((h.controlled() != passer));
}

TEST_CASE("handover happens at release, not on arrival") {
    // The player needs the flight time to position for the finish; that is the
    // whole reason the switch is at release.
    Harness h;
    const entt::entity passer = h.controlled();
    REQUIRE(h.giveBallTo(passer));

    h.pass();
    REQUIRE(h.ball().mode == BallMode::PassInFlight);
    // Already switched, with the ball still travelling.
    CHECK((h.controlled() != passer));
}

TEST_CASE("exactly one character is controlled at a time") {
    Harness h;
    REQUIRE(h.controlledCount() == 1);
    REQUIRE(h.giveBallTo(h.controlled()));
    h.pass();
    CHECK(h.controlledCount() == 1);
}

TEST_CASE("the released character stops rather than running on forever") {
    // Releasing must clear the character's input; otherwise it keeps acting on
    // the last frame the human gave it.
    Harness h;
    const entt::entity passer = h.controlled();
    REQUIRE(h.giveBallTo(passer));

    // Sprint, then pass while still holding a direction.
    h.setInput(Vec2{1.0f, 0.0f}, bit(Button::Sprint));
    h.run(20);
    h.setInput(Vec2{0.4f, -0.9f}, bit(Button::Pass) | bit(Button::Sprint));
    h.run(2);
    REQUIRE((h.controlled() != passer));

    h.setInput(Vec2{});
    h.run(60);

    const auto& controller = h.world().registry.get<CCharController>(passer);
    CHECK(length(controller.velocity) < 0.5f);
    CHECK(h.world().registry.get<CPlayerInput>(passer).frame.held == 0u);
}

TEST_CASE("auto-switch off keeps control on the passer") {
    Harness h;
    h.world().humanSlots[0].mode = AutoSwitchMode::Off;

    const entt::entity passer = h.controlled();
    REQUIRE(h.giveBallTo(passer));
    h.pass();

    CHECK((h.controlled() == passer));
}

TEST_CASE("a pass into space does not switch") {
    // No resolved receiver means nobody to follow.
    Harness h;
    const entt::entity passer = h.controlled();
    REQUIRE(h.giveBallTo(passer));

    // Aim at the far fence, away from any teammate.
    h.setInput(Vec2{-1.0f, 0.0f}, bit(Button::Pass));
    h.run(2);

    if (h.ball().intendedReceiver == kNoEntity) {
        CHECK((h.controlled() == passer));
    }
}

TEST_CASE("a teammate another human controls is never taken from them") {
    // Couch play must not yank someone's player out from under them.
    Simulation sim(0x2C0ULL);
    const BallScene scene = spawnBallScene(sim.world(), 2);
    World& w = sim.world();

    // Put both humans on the same team so a pass between them is possible.
    for (const entt::entity entity : w.registry.view<CTeam, CHumanControlled>()) {
        w.registry.get<CTeam>(entity).team = 0;
    }

    entt::entity slot0 = entt::null;
    entt::entity slot1 = entt::null;
    for (auto [entity, human] : w.registry.view<CHumanControlled>().each()) {
        if (human.slot == 0) slot0 = entity;
        if (human.slot == 1) slot1 = entity;
    }
    REQUIRE((slot0 != entt::null));
    REQUIRE((slot1 != entt::null));

    // Aim slot 0's pass directly at slot 1.
    const Vec3 from = w.registry.get<CTransform>(slot0).pos;
    const Vec3 to = w.registry.get<CTransform>(slot1).pos;
    const Vec3 dir = normalized(to - from);

    auto& ball = w.registry.get<CBall>(scene.ball);
    ball.captureCooldown = 0;
    ball.mode = BallMode::Carried;
    ball.carrier = World::toId(slot0);

    InputFrame frame;
    // stickToWorld negates z, so invert to aim in world space.
    frame.move = Vec2{dir.x, -dir.z};
    frame.held = bit(Button::Pass);
    w.humanInput[0] = frame;
    for (int i = 0; i < 2; ++i) {
        sim.tick();
        w.bus.clearFrameEvents();
    }

    // Whatever happened to the ball, slot 1 must still own its own character.
    const auto* stillOwned = w.registry.try_get<CHumanControlled>(slot1);
    REQUIRE(stillOwned != nullptr);
    CHECK(stillOwned->slot == 1);
}

TEST_CASE("the manual switch button claims another teammate") {
    Harness h;
    const entt::entity before = h.controlled();
    REQUIRE((before != entt::null));

    h.setInput(Vec2{}, bit(Button::Switch));
    h.run(3);

    CHECK((h.controlled() != before));
    CHECK(h.controlledCount() == 1);
}

TEST_CASE("switching never claims a keeper") {
    Simulation sim(0x9ULL);
    World& w = sim.world();
    w.initPhysics();
    const entt::entity human = spawnCharacter(w, 0, Vec3{0.0f, 0.0f, 0.0f}, 0, Role::Mid);
    const entt::entity keeper = spawnCharacter(w, kNoHumanSlot, Vec3{2.0f, 0.0f, 0.0f}, 0,
                                               Role::Keeper);
    spawnBall(w, Vec3{0.0f, w.tuning.ball.radius, 0.0f});

    InputFrame frame;
    frame.held = bit(Button::Switch);
    w.humanInput[0] = frame;
    for (int i = 0; i < 3; ++i) {
        sim.tick();
        w.bus.clearFrameEvents();
    }

    CHECK_FALSE(w.registry.all_of<CHumanControlled>(keeper));
    CHECK(w.registry.all_of<CHumanControlled>(human));
}

TEST_CASE("switching keeps the simulation deterministic") {
    // Handover moves CHumanControlled, which is simulation state, so it has to
    // resolve identically every run or replays and rollback break.
    const auto runOnce = [](std::uint64_t seed) {
        Simulation sim(seed);
        spawnBallScene(sim.world(), 1);
        for (TickCount i = 0; i < 600; ++i) {
            InputFrame frame;
            const float phase = static_cast<float>(i % 80) / 80.0f;
            frame.move = Vec2{std::sin(phase * 6.2831853f), std::cos(phase * 6.2831853f)};
            if (i % 41 == 0) frame.held |= bit(Button::Pass);
            if (i % 97 == 0) frame.held |= bit(Button::Switch);
            sim.world().humanInput[0] = frame;
            sim.tick();
            sim.world().bus.clearFrameEvents();
        }
        return sim.world().stateHash();
    };

    CHECK(runOnce(0xD00DULL) == runOnce(0xD00DULL));
}

// --- the keeper, who can never be yours -------------------------------------------
//
// Driven by synthetic pass events and a direct system call rather than real
// passes: aiming a real pass at the keeper through the pass-target chooser is a
// fight with the AI, and the unit under test is the switching, not the choosing.

namespace {

struct KeeperPitch {
    Simulation sim{0x60A11EULL};
    entt::entity keeper = entt::null;

    KeeperPitch() {
        spawnMatchScene(sim.world(), 1);
        for (auto [entity, team] : sim.world().registry.view<CTeam>().each()) {
            if (team.team == 0 && team.role == Role::Keeper) keeper = entity;
        }
    }

    World& world() { return sim.world(); }

    entt::entity controlled() {
        for (auto [entity, human] : world().registry.view<CHumanControlled>().each()) {
            if (human.slot == 0) return entity;
        }
        return entt::null;
    }

    // Emits a pass event as this tick's and runs exactly the switching system.
    void passEvent(EntityId passer, EntityId target) {
        world().bus.setCurrentTick(world().tick);
        world().bus.emit(OnPass{passer, target, PassKind::Ground, Vec3{}, false});
        // The switching system reads the *dispatched* frame list, as it does in
        // the real tick order — an emitted-but-undelivered event is invisible
        // to it, the same lesson the item tests learned.
        world().bus.dispatchSim();
        sysPlayerSwitching(world());
        world().bus.clearFrameEvents();
    }
};

}  // namespace

TEST_CASE("a pass to your own keeper moves control to a field player, not nowhere") {
    KeeperPitch pitch;
    REQUIRE(pitch.world().registry.valid(pitch.keeper));
    const entt::entity passer = pitch.controlled();
    REQUIRE(pitch.world().registry.valid(passer));

    // The contract: control lands on the field player nearest the keeper —
    // whoever that is. If the passer happens to be nearest, staying put is the
    // correct answer, not a strand; the strand this guards against is control
    // being nobody's business at all while the keeper holds the ball.
    // Nearest with the same tie-break the system uses — distance, then lower
    // id — because the two defenders stand symmetric about the keeper and
    // "nearest" alone is a coin flip the registry's iteration order would call.
    const Vec3 keeperAt = pitch.world().registry.get<CTransform>(pitch.keeper).pos;
    entt::entity nearest = entt::null;
    float nearestDistance = 0.0f;
    for (auto [entity, transform, team] :
         pitch.world().registry.view<CTransform, CTeam>().each()) {
        if (team.team != 0 || team.role == Role::Keeper) continue;
        const float d = distance(keeperAt, transform.pos);
        if (nearest == entt::null || d < nearestDistance ||
            (d == nearestDistance && World::toId(entity) < World::toId(nearest))) {
            nearest = entity;
            nearestDistance = d;
        }
    }

    pitch.passEvent(World::toId(passer), World::toId(pitch.keeper));

    const entt::entity now = pitch.controlled();
    REQUIRE(pitch.world().registry.valid(now));
    CHECK(World::toId(now) != World::toId(pitch.keeper));
    CHECK(World::toId(now) == World::toId(nearest));
}

TEST_CASE("the keeper's distribution hands control to the receiver") {
    KeeperPitch pitch;
    REQUIRE(pitch.world().registry.valid(pitch.keeper));

    // The keeper (an AI, always) plays it out to a field player. Control had
    // been sitting wherever the last handover left it; the outlet pass is the
    // moment it rejoins the game.
    entt::entity receiver = entt::null;
    for (auto [entity, team] : pitch.world().registry.view<CTeam>().each()) {
        if (team.team == 0 && team.role == Role::Striker) receiver = entity;
    }
    REQUIRE(pitch.world().registry.valid(receiver));
    REQUIRE(World::toId(pitch.controlled()) != World::toId(receiver));

    pitch.passEvent(World::toId(pitch.keeper), World::toId(receiver));

    CHECK(World::toId(pitch.controlled()) == World::toId(receiver));
}
