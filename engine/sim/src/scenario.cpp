#include "footie/sim/scenario.h"

#include <algorithm>

#include "footie/core/log.h"
#include "footie/sim/rules.h"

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

entt::entity spawnBall(World& w, Vec3 pos) {
    const entt::entity e = w.registry.create();
    const BallTuning& t = w.tuning.ball;

    w.registry.emplace<CTransform>(e, CTransform{pos, Quat{}});
    w.registry.emplace<CRenderable>(e, CRenderable{RenderKind::Ball, t.radius, t.radius * 2.0f});

    CBall ball;
    if (w.physics) {
        ball.body = w.physics->createBall(pos, t.radius, t.restitution, t.rollingFriction);
    }
    w.registry.emplace<CBall>(e, ball);

    w.ball = e;
    return e;
}

void resetBallToCentre(World& w) {
    if (!w.registry.valid(w.ball)) return;
    auto& ball = w.registry.get<CBall>(w.ball);
    auto& transform = w.registry.get<CTransform>(w.ball);

    const Vec3 spot{0.0f, w.tuning.ball.radius, 0.0f};
    transform.pos = spot;
    // Keep the physics handle: the body outlives possession state, and dropping
    // the handle would orphan it inside Jolt.
    const BodyHandle body = ball.body;
    ball = CBall{};
    ball.body = body;
    ball.captureCooldown = w.tuning.ball.possessionCooldownTicks;

    if (w.physics && body != kNoBody) {
        w.physics->setBallSimulated(body, true);
        w.physics->teleportBody(body, spot, Vec3{});
    }
    // Anyone mid-reception is no longer receiving anything.
    for (auto [entity, state] : w.registry.view<CCharState>().each()) {
        if (state.state == CharState::Receiving) {
            state.state = CharState::Idle;
            state.ticksInState = 0;
        }
    }
    w.ballPreviousPos = spot;
    logInfo("ball reset to centre");
}

entt::entity spawnCharacter(World& w, int humanSlot, Vec3 pos, TeamId team, Role role) {
    const entt::entity e = w.registry.create();

    w.registry.emplace<CTransform>(e, CTransform{pos, Quat{}});
    w.registry.emplace<CRenderable>(e, CRenderable{RenderKind::Character, 0.5f, 1.8f});
    w.registry.emplace<CTeam>(e, CTeam{team, role, static_cast<std::uint8_t>(humanSlot < 0 ? 0 : humanSlot)});
    w.registry.emplace<CStats>(e);
    w.registry.emplace<CCharState>(e);
    w.registry.emplace<CPlayerInput>(e);
    w.registry.emplace<CPossession>(e);
    w.registry.emplace<CChargeMeter>(e);
    // Every player can hold an item and carry statuses. Both are empty until a mod
    // puts something in them, and both are plain data so they snapshot like the rest.
    w.registry.emplace<CItemHolder>(e);
    w.registry.emplace<CStatusEffects>(e);
    w.registry.emplace<CPerfectWindow>(e);

    CCharController controller;
    if (w.physics) {
        controller.body = w.physics->createCharacter(pos, 0.5f, 1.8f);
    }
    // Face down the pitch toward the opposing goal.
    controller.yaw = (team == 0) ? kPi * 0.5f : -kPi * 0.5f;
    w.registry.emplace<CCharController>(e, controller);

    if (humanSlot >= 0) {
        w.registry.emplace<CHumanControlled>(e, CHumanControlled{static_cast<std::int8_t>(humanSlot)});
    }
    return e;
}

BallScene spawnBallScene(World& w, int humanSlots) {
    if (!w.physics) w.initPhysics();

    BallScene scene;

    const int humans = std::clamp(humanSlots, 1, kMaxHumanSlots);
    for (int i = 0; i < humans; ++i) {
        const float x = -6.0f + 4.0f * static_cast<float>(i);
        const entt::entity e =
            spawnCharacter(w, i, Vec3{x, 0.0f, -4.0f}, static_cast<TeamId>(i % 2), Role::Mid);
        if (scene.player == entt::null) scene.player = e;
    }

    // Two stationary teammates to pass to, positioned so one of them can enter
    // a perfect-pass window near the attacking goal.
    spawnCharacter(w, kNoHumanSlot, Vec3{6.0f, 0.0f, 5.0f}, 0, Role::Striker);
    spawnCharacter(w, kNoHumanSlot, Vec3{13.0f, 0.0f, -6.0f}, 0, Role::Striker);

    scene.ball = spawnBall(w, Vec3{0.0f, w.tuning.ball.radius, 0.0f});

    logInfo("ball scene: {} human(s), ball + 2 teammates", humans);
    return scene;
}

BallScene spawnMatchScene(World& w, int humanSlots, std::span<const TeamId> slotTeams) {
    // The arena is applied before physics is built, because the collision world is
    // made from it: choosing an arena after initPhysics would leave the game
    // playing on one shape and colliding with another.
    if (const World::ArenaDef* arena = w.arenaTable.find(w.arenaTable.chosen)) {
        w.arena = arena->desc;
    }
    if (!w.physics) w.initPhysics();

    BallScene scene;
    const int humans = std::clamp(humanSlots, 0, kMaxHumanSlots);

    // Four field players and a keeper per side. Positions here barely matter:
    // the rules layer runs a formation reset on kickoff, which is the single
    // place that decides where everyone stands.
    struct Slot {
        Role role;
        float depth;
        float across;
    };
    static constexpr Slot kSquad[] = {
        {Role::Keeper,   0.04f,  0.0f},
        {Role::Defender, 0.28f, -0.42f},
        {Role::Defender, 0.28f,  0.42f},
        {Role::Mid,      0.52f,  0.0f},
        {Role::Striker,  0.74f, -0.28f},
    };

    // Who each team is made of. A preset names its squad in order — keeper first —
    // and a team with no preset falls back to whatever characters are registered,
    // which is what an unmodded build gets: five identical players a side, exactly
    // as before the roster existed.
    const auto memberFor = [&w](TeamId team, std::size_t index) -> const World::CharacterDef* {
        const World::TeamPreset* preset = w.roster.preset(w.roster.chosen[team]);
        if (preset && index < static_cast<std::size_t>(preset->count)) {
            return w.roster.character(preset->members[index]);
        }
        // No preset but characters registered: deal them round-robin, offset by
        // team, so a mod that ships characters and no presets still changes what is
        // on the pitch.
        if (w.roster.characterCount > 0) {
            const auto wrapped = static_cast<int>((index + (team == 0 ? 0u : 1u)) %
                                                  static_cast<std::size_t>(w.roster.characterCount));
            return &w.roster.characters[static_cast<std::size_t>(wrapped)];
        }
        return nullptr;
    };

    // Which side each human slot is on, defaulting to alternating.
    std::array<TeamId, kMaxHumanSlots> teamOfSlot{};
    for (int slot = 0; slot < kMaxHumanSlots; ++slot) {
        teamOfSlot[static_cast<std::size_t>(slot)] =
            slot < static_cast<int>(slotTeams.size())
                ? slotTeams[static_cast<std::size_t>(slot)]
                : static_cast<TeamId>(slot % 2);
    }

    // Walked in slot order per team, so slot 2 sits behind slot 0 on the same side
    // rather than wherever the loop happened to reach.
    const auto nextHumanFor = [&](TeamId team, int& cursor) {
        for (int slot = cursor; slot < humans; ++slot) {
            if (teamOfSlot[static_cast<std::size_t>(slot)] == team) {
                cursor = slot + 1;
                return slot;
            }
        }
        cursor = humans;
        return kNoHumanSlot;
    };

    std::array<int, 2> humanCursor{0, 0};
    std::array<int, 2> humansOnTeam{0, 0};
    int humansPlaced = 0;
    for (const TeamId team : {TeamId{0}, TeamId{1}}) {
        for (std::size_t i = 0; i < std::size(kSquad); ++i) {
            const Slot& slot = kSquad[i];
            const float sign = (team == 0) ? 1.0f : -1.0f;
            const Vec3 pos{-sign * w.arena.halfExtents.x + sign * slot.depth *
                                                               w.arena.halfExtents.x * 2.0f,
                           0.0f, slot.across * w.arena.halfExtents.z};

            // Keepers are never directly controlled (DESIGN.md assumption 2), so
            // humans take outfield slots on whichever side they chose.
            int& cursor = humanCursor[static_cast<std::size_t>(team)];
            const int humanSlot =
                slot.role == Role::Keeper ? kNoHumanSlot : nextHumanFor(team, cursor);
            const bool giveToHuman = humanSlot != kNoHumanSlot;
            if (giveToHuman) {
                ++humansPlaced;
                ++humansOnTeam[static_cast<std::size_t>(team)];
            }

            const entt::entity e = spawnCharacter(w, humanSlot, pos, team, slot.role);
            if (giveToHuman && scene.player == entt::null) scene.player = e;

            const World::CharacterDef* definition = memberFor(team, i);
            if (definition) {
                w.registry.get<CStats>(e) = definition->stats;
                w.registry.emplace<CCharacterId>(e, CCharacterId{definition->id});
            }

            // Captaincy comes from the character rather than the squad slot, which
            // is the whole reason an all-captain team needs no special case: it is
            // five characters that all have it (DESIGN.md decision 18). With no
            // roster registered the striker carries it, so an unmodded match still
            // has one.
            const bool captain = definition ? definition->isCaptain : slot.role == Role::Striker;
            if (captain && slot.role != Role::Keeper) {
                w.registry.emplace<CCaptain>(e);
            }

            if (slot.role == Role::Keeper) {
                w.registry.emplace<CKeeper>(e);
            } else {
                // Every field player gets a brain. It only drives them while no
                // human holds the character, so switching between them needs no
                // bookkeeping at all.
                CAIBrain brain;
                brain.wideSide = slot.across >= 0.0f ? 1 : -1;
                w.registry.emplace<CAIBrain>(e, brain);
            }
        }
    }

    scene.ball = spawnBall(w, Vec3{0.0f, w.tuning.ball.radius, 0.0f});
    startMatch(w, 0);

    logInfo("match scene: 5v5, {} human(s): {} home, {} away", humansPlaced, humansOnTeam[0],
            humansOnTeam[1]);
    return scene;
}

BallScene spawnContactScene(World& w, int humanSlots, int opponents) {
    BallScene scene = spawnBallScene(w, humanSlots);

    for (int i = 0; i < opponents; ++i) {
        const float z = -5.0f + 5.0f * static_cast<float>(i);
        const entt::entity e =
            spawnCharacter(w, kNoHumanSlot, Vec3{8.0f + 3.0f * static_cast<float>(i), 0.0f, z},
                           /*team=*/1, Role::Defender);
        w.registry.emplace<CChaseBrain>(e);
    }

    logInfo("contact scene: {} opponent(s) chasing", opponents);
    return scene;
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
