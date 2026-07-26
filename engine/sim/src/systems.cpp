// Phase 1 system bodies.
//
// Most systems are intentionally empty: the value delivered in Phase 1 is the
// fixed ordering and the plumbing around it (input latching, event dispatch,
// snapshot publication), not gameplay. Later phases fill these in, and several
// will move to their own translation units as they grow (sys_combat.cpp,
// sys_ball_control.cpp, ...).

#include "footie/sim/systems.h"

#include <algorithm>
#include <vector>

#include "footie/sim/world.h"

namespace fb {

void sysInputCollect(World& w) {
    // Copy this tick's processed device input onto the entities humans control.
    // AI-controlled entities are skipped entirely: sysAI writes their
    // CPlayerInput, and from here down nothing distinguishes the two.
    for (auto [entity, input, human] : w.registry.view<CPlayerInput, CHumanControlled>().each()) {
        if (human.slot < 0 || human.slot >= kMaxHumanSlots) continue;

        const std::uint32_t previousHeld = input.frame.held;
        input.frame = w.humanInput[static_cast<std::size_t>(human.slot)];
        input.frame.deriveEdges(previousHeld);
        input.buffer.update(input.frame);
    }
}


void sysAI(World& w) {
    // Placeholder opponent behaviour, not the AI (DESIGN.md 4.8 lands in Phase
    // 4). It exists so that contact has something to happen against, and it
    // writes CPlayerInput exactly like a human's device would — which is the
    // point of the input layer being device-agnostic: nothing downstream can
    // tell the difference, so tackles behave identically either way.
    if (!w.registry.valid(w.ball)) return;
    const auto* ball = w.registry.try_get<CBall>(w.ball);
    const auto* ballTransform = w.registry.try_get<CTransform>(w.ball);
    if (!ball || !ballTransform) return;

    for (auto [entity, brain, transform, input, team] :
         w.registry.view<CChaseBrain, CTransform, CPlayerInput, CTeam>().each()) {
        if (brain.cooldown > 0) --brain.cooldown;

        const std::uint32_t previousHeld = input.frame.held;
        InputFrame frame;

        // Chase the carrier if an opponent has it, otherwise chase the ball.
        Vec3 target = ballTransform->pos;
        bool opponentCarrying = false;
        if (ball->mode == BallMode::Carried) {
            const entt::entity carrier = World::fromId(ball->carrier);
            if (w.registry.valid(carrier)) {
                const auto* carrierTeam = w.registry.try_get<CTeam>(carrier);
                if (carrierTeam && carrierTeam->team != team.team) {
                    opponentCarrying = true;
                    target = w.registry.get<CTransform>(carrier).pos;
                }
            }
        }

        const Vec3 toTarget = target - transform.pos;
        const float distance = length(Vec3{toTarget.x, 0.0f, toTarget.z});
        if (distance > 0.2f) {
            const Vec3 dir = normalized(Vec3{toTarget.x, 0.0f, toTarget.z});
            // stickToWorld negates z, so invert to express a world direction.
            frame.move = Vec2{dir.x, -dir.z};
            if (distance > 4.0f) frame.held |= bit(Button::Sprint);
        }

        if (opponentCarrying && distance < brain.tackleRange && brain.cooldown == 0) {
            frame.held |= bit(Button::Tackle);
            // Long enough that a whiff is not immediately retried, which would
            // read as spasming rather than challenging.
            brain.cooldown = 45;
        }

        frame.deriveEdges(previousHeld);
        input.frame = frame;
        input.buffer.update(frame);
    }
}
void sysJoltStep(World& w) {
    // Steps the physics world. Only the free ball and any loose dynamic bodies
    // are integrated here; characters were already moved by sysMovement through
    // their kinematic controllers.
    if (w.physics) w.physics->step();
}
void sysKeeper(World&) {}           // Phase 4
void sysItemsHazards(World&) {}     // Phase 6
void sysScriptTick(World&) {}       // Phase 6

void sysStatus(World& w) {
    // Every countdown lives here, so "how long does this last" has exactly one
    // owner. Components whose presence *is* the condition (CStun, CIFrames,
    // CHitstop) are removed when they run out, which means no flag can fall out
    // of step with its timer.

    // Hitstop first, and deliberately not gated on itself: a frozen entity still
    // has to thaw.
    {
        std::vector<entt::entity> thawed;
        for (auto [entity, hitstop] : w.registry.view<CHitstop>().each()) {
            if (hitstop.remaining > 0) --hitstop.remaining;
            if (hitstop.remaining == 0) thawed.push_back(entity);
        }
        std::sort(thawed.begin(), thawed.end());
        for (const entt::entity e : thawed) w.registry.remove<CHitstop>(e);
    }

    // Stuns. Expiring hands the character to GetUp for the harder kinds; a soft
    // flinch just ends.
    {
        std::vector<entt::entity> recovered;
        for (auto [entity, stun] : w.registry.view<CStun>().each()) {
            if (w.registry.all_of<CHitstop>(entity)) continue;
            if (stun.remaining > 0) --stun.remaining;
            if (stun.remaining == 0) recovered.push_back(entity);
        }
        std::sort(recovered.begin(), recovered.end());
        for (const entt::entity e : recovered) {
            const StunKind kind = w.registry.get<CStun>(e).kind;
            w.registry.remove<CStun>(e);
            if (auto* state = w.registry.try_get<CCharState>(e)) {
                if (kind == StunKind::Soft) {
                    state->state = CharState::Idle;
                    state->ticksInState = 0;
                    w.bus.emit(OnGetUp{World::toId(e)});
                } else {
                    state->state = CharState::GetUp;
                    state->ticksInState = 0;
                }
            }
        }
    }

    // I-frames.
    {
        std::vector<entt::entity> lapsed;
        for (auto [entity, iframes] : w.registry.view<CIFrames>().each()) {
            if (w.registry.all_of<CHitstop>(entity)) continue;
            if (iframes.remaining > 0) --iframes.remaining;
            if (iframes.remaining == 0) lapsed.push_back(entity);
        }
        std::sort(lapsed.begin(), lapsed.end());
        for (const entt::entity e : lapsed) w.registry.remove<CIFrames>(e);
    }

    // Lifetimes. Collect-then-destroy, because destroying during iteration
    // invalidates the view; every countdown above uses the same shape.
    //
    // A local vector rather than a reused static: the common case is that
    // nothing expires, so it never allocates, and simulation state stays
    // reachable only through World.
    std::vector<entt::entity> expired;

    for (auto [entity, life] : w.registry.view<CLifetime>().each()) {
        if (w.tick >= life.despawnTick) expired.push_back(entity);
    }

    std::sort(expired.begin(), expired.end());
    for (const entt::entity e : expired) w.registry.destroy(e);
}

void sysEventDispatch(World& w) {
    // Delivers everything emitted this tick to sim-lane subscribers (the rules
    // layer, and mods from Phase 6) and moves it into the presentation queue.
    w.bus.dispatchSim();
}

void sysSnapshot(World& w) {
    // Latched here, at the end of the tick, so the rules layer's line-crossing
    // test next tick compares two consecutive settled positions.
    if (w.registry.valid(w.ball)) {
        w.ballPreviousPos = w.registry.get<CTransform>(w.ball).pos;
    }

    // Publish the frame's drawable state. Sorted by entity id because the
    // renderer's interpolation pairs the two most recent snapshots with a linear
    // merge, and because a stable order keeps the state hash stable.
    SimSnapshot& out = w.snapshots.writeTarget();
    out.tick = w.tick;

    for (auto [entity, transform, renderable] : w.registry.view<CTransform, CRenderable>().each()) {
        EntitySnapshot e;
        e.id = World::toId(entity);
        e.pos = transform.pos;
        e.rot = transform.rot;
        e.kind = renderable.kind;

        if (const auto* team = w.registry.try_get<CTeam>(entity)) e.team = team->team;
        if (const auto* state = w.registry.try_get<CCharState>(entity)) {
            e.charState = static_cast<std::uint8_t>(state->state);
        }
        out.entities.push_back(e);
    }

    std::sort(out.entities.begin(), out.entities.end(),
              [](const EntitySnapshot& a, const EntitySnapshot& b) { return a.id < b.id; });

    w.snapshots.commit();
}

}  // namespace fb
