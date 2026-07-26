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

void sysRules(World&) {}            // Phase 4
void sysAI(World&) {}               // Phase 4
void sysCombat(World&) {}           // Phase 3
void sysJoltStep(World& w) {
    // Steps the physics world. Only the free ball and any loose dynamic bodies
    // are integrated here; characters were already moved by sysMovement through
    // their kinematic controllers.
    if (w.physics) w.physics->step();
}
void sysBallTransitions(World&) {}  // Phase 2
void sysKeeper(World&) {}           // Phase 4
void sysItemsHazards(World&) {}     // Phase 6
void sysScriptTick(World&) {}       // Phase 6

void sysStatus(World& w) {
    // Tick down lifetimes. Stuns, i-frames and status effects join this system
    // in Phase 3; collecting-then-destroying is the pattern they will all use,
    // since destroying during iteration invalidates the view.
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
