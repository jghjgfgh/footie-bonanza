#include "footie/sim/world.h"

#include <algorithm>
#include <vector>

#include "footie/core/hash.h"

namespace fb {

const char* charStateName(CharState state) {
    switch (state) {
        case CharState::Idle:         return "Idle";
        case CharState::Run:          return "Run";
        case CharState::Sprint:       return "Sprint";
        case CharState::Dodge:        return "Dodge";
        case CharState::TackleHeavy:  return "TackleHeavy";
        case CharState::SlideTackle:  return "SlideTackle";
        case CharState::Trapping:     return "Trapping";
        case CharState::Pass:         return "Pass";
        case CharState::Lob:          return "Lob";
        case CharState::Charge:       return "Charge";
        case CharState::Shoot:        return "Shoot";
        case CharState::SuperWindup:  return "SuperWindup";
        case CharState::SuperMeter:   return "SuperMeter";
        case CharState::Recover:      return "Recover";
        case CharState::Stunned:      return "Stunned";
        case CharState::KnockedDown:  return "KnockedDown";
        case CharState::FenceSlammed: return "FenceSlammed";
        case CharState::GetUp:        return "GetUp";
        case CharState::Celebrate:    return "Celebrate";
        case CharState::Receiving:    return "Receiving";
        case CharState::Count:        break;
    }
    return "?";
}

const char* aiActionName(AIAction action) {
    switch (action) {
        case AIAction::ReturnToZone: return "ReturnToZone";
        case AIAction::ChaseBall:    return "ChaseBall";
        case AIAction::Tackle:       return "Tackle";
        case AIAction::Shoot:        return "Shoot";
        case AIAction::Pass:         return "Pass";
        case AIAction::Dribble:      return "Dribble";
        case AIAction::CollectItem: return "CollectItem";
        case AIAction::MakeRun:      return "MakeRun";
    }
    return "?";
}

std::uint64_t World::stateHash() const {
    StateHasher h;

    h.value(tick);
    h.value(rng.seed());
    for (int i = 1; i <= 7; ++i) {
        const Pcg32& s = rng.stream(static_cast<RngStream>(i));
        h.value(s.state());
        h.value(s.increment());
    }

    // Entity iteration order in EnTT depends on the create/destroy history. That
    // history IS deterministic, but relying on it is fragile under refactoring,
    // so the hash sorts by id first (DESIGN.md 3.5 rule 3).
    std::vector<entt::entity> entities;
    entities.reserve(registry.storage<entt::entity>()->size());
    for (const auto e : registry.view<entt::entity>()) entities.push_back(e);
    std::sort(entities.begin(), entities.end());

    for (const entt::entity e : entities) {
        h.value(toId(e));

        if (const auto* t = registry.try_get<CTransform>(e)) {
            h.real(t->pos.x); h.real(t->pos.y); h.real(t->pos.z);
            h.real(t->rot.x); h.real(t->rot.y); h.real(t->rot.z); h.real(t->rot.w);
        }
        if (const auto* v = registry.try_get<CVelocity>(e)) {
            h.real(v->linear.x); h.real(v->linear.y); h.real(v->linear.z);
        }
        if (const auto* cs = registry.try_get<CCharState>(e)) {
            h.value(cs->state);
            h.value(cs->ticksInState);
            h.value(cs->stateArg);
        }
        if (const auto* team = registry.try_get<CTeam>(e)) {
            h.value(team->team);
            h.value(team->role);
            h.value(team->rosterSlot);
        }
        if (const auto* in = registry.try_get<CPlayerInput>(e)) {
            h.real(in->frame.move.x);
            h.real(in->frame.move.y);
            h.value(in->frame.held);
            h.value(in->chargeHeldTicks);
        }
        if (const auto* human = registry.try_get<CHumanControlled>(e)) {
            h.value(human->slot);
            h.value(human->aiDriven);
        }
        if (const auto* life = registry.try_get<CLifetime>(e)) {
            h.value(life->despawnTick);
        }
    }

    // Mods are part of the simulation, so their state is part of its identity. A
    // mod that diverges is then caught by the same tripwire as everything else,
    // instead of two peers agreeing about the pitch and disagreeing about the
    // hazard standing on it.
    if (mods != nullptr) h.value(mods->modStateHash());

    return h.digest();
}

void World::initPhysics() {
    physics = std::make_unique<JoltWorld>();
    physics->buildArena(arena);
    physics->setGravity(tuning.ball.gravity);
}

void World::reset(std::uint64_t seed) {
    registry.clear();
    bus.reset();
    rng.reseed(seed);
    tick = 0;
    humanInput = {};

    // The physics world goes with them. Clearing the registry destroys the
    // entities but not the Jolt bodies they owned, so a restarted match would have
    // played inside the collision shapes of the last one — invisible, and exactly
    // the kind of thing that reads as "the ball bounced off nothing".
    // spawnMatchScene rebuilds it on demand.
    physics.reset();

    // Match state and the per-team pools are part of a match, not of the world.
    // The item TABLE is neither: like the roster and arena tables, it is
    // content, registered by mods at load and owned by the mod host's ledger —
    // only the *chosen* halves reset here. This line used to clear the whole
    // table, and since the setup screen's match start is the one path that
    // resets the world after mods load, every real match ran with zero
    // registered items: awards banked forever, pockets stayed empty, and the
    // use button answered honestly that there was nothing to use. Every test
    // loaded mods after resetting, so only a player could meet it.
    match = MatchState{};
    pendingItemAwards = {};
    teamItems = {};
    itemSpawnCooldown = {};
    roster.chosen = {};
    arenaTable.chosen = kNoContent;
    ball = entt::null;
    ballPreviousPos = Vec3{};
    humanSlots = {};
}

bool teamHasHuman(const World& w, TeamId team) {
    for (auto [entity, human, memberTeam] :
         w.registry.view<CHumanControlled, CTeam>().each()) {
        if (memberTeam.team == team && !human.aiDriven) return true;
    }
    return false;
}

}  // namespace fb
