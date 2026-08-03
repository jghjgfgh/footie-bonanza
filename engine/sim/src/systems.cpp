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


void sysJoltStep(World& w) {
    // Steps the physics world. Only the free ball and any loose dynamic bodies
    // are integrated here; characters were already moved by sysMovement through
    // their kinematic controllers.
    if (w.physics) w.physics->step();
}
void sysScriptTick(World& w) {
    // Mod timers and per-tick callbacks, at a fixed point in the order so they
    // land identically every run. Everything else a mod does arrives through the
    // event bus (DESIGN.md 6.4).
    if (w.mods) w.mods->tick(w);
}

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
            e.charStateTicks = static_cast<std::uint8_t>(std::min<TickCount>(state->ticksInState, 255));
        }
        if (w.registry.all_of<CCaptain>(entity)) e.set(SnapshotFlag::Captain);
        if (const auto* statuses = w.registry.try_get<CStatusEffects>(entity)) {
            for (const auto& slot : statuses->slots) {
                if (slot.id != kNoContent && slot.remaining > 0 && slot.color != 0) {
                    e.auraColor = slot.color;
                    break;
                }
            }
        }
        if (const auto* marker = w.registry.try_get<CModMarker>(entity)) {
            e.auraColor = marker->color;
        }
        if (const auto* projectile = w.registry.try_get<CModProjectile>(entity)) {
            e.auraColor = projectile->color;
        }
        out.entities.push_back(e);
    }

    std::sort(out.entities.begin(), out.entities.end(),
              [](const EntitySnapshot& a, const EntitySnapshot& b) { return a.id < b.id; });

    w.snapshots.commit();
}

}  // namespace fb
