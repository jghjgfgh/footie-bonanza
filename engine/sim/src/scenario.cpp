#include "footie/sim/scenario.h"

#include "footie/core/log.h"

namespace fb {

entt::entity spawnDriftCapsule(World& w, Vec3 pos, Vec3 velocity) {
    const entt::entity e = w.registry.create();
    w.registry.emplace<CTransform>(e, CTransform{pos, Quat{}});
    w.registry.emplace<CVelocity>(e, CVelocity{velocity});
    w.registry.emplace<CRenderable>(e, CRenderable{RenderKind::DebugCapsule, 0.5f, 1.8f});
    return e;
}

entt::entity spawnPlayerCapsule(World& w, int humanSlot, Vec3 pos, TeamId team) {
    const entt::entity e = w.registry.create();
    w.registry.emplace<CTransform>(e, CTransform{pos, Quat{}});
    w.registry.emplace<CVelocity>(e);
    w.registry.emplace<CRenderable>(e, CRenderable{RenderKind::Character, 0.5f, 1.8f});
    w.registry.emplace<CTeam>(e, CTeam{team, Role::Mid, static_cast<std::uint8_t>(humanSlot)});
    w.registry.emplace<CStats>(e);
    w.registry.emplace<CCharState>(e);
    w.registry.emplace<CPlayerInput>(e);
    w.registry.emplace<CHumanControlled>(e, CHumanControlled{static_cast<std::int8_t>(humanSlot)});
    return e;
}

entt::entity spawnDebugScene(World& w, int humanSlots, int driftingCapsules) {
    entt::entity first = entt::null;

    const int humans = humanSlots < 0 ? 0 : (humanSlots > kMaxHumanSlots ? kMaxHumanSlots : humanSlots);
    for (int i = 0; i < humans; ++i) {
        // Spread players across the halfway line, alternating sides so a 1v1 or
        // 2v2 couch split lines up sensibly without any team-select UI yet.
        const float x = -6.0f + 4.0f * static_cast<float>(i);
        const TeamId team = static_cast<TeamId>(i % 2);
        const entt::entity e = spawnPlayerCapsule(w, i, Vec3{x, 0.0f, 0.0f}, team);
        if (first == entt::null) first = e;
    }

    for (int i = 0; i < driftingCapsules; ++i) {
        const float t = static_cast<float>(i);
        spawnDriftCapsule(w,
                          Vec3{-12.0f + 6.0f * t, 0.0f, -8.0f + 3.0f * t},
                          Vec3{1.5f + 0.4f * t, 0.0f, 2.0f - 0.3f * t});
    }

    logInfo("debug scene: {} human capsule(s), {} drifting capsule(s)", humans, driftingCapsules);
    return first;
}

}  // namespace fb
