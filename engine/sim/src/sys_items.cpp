// Items, projectiles and statuses (DESIGN.md 6.5).
//
// The split with the modding layer runs through everything here: the simulation
// owns anything that decides a match — where a pickup is, who collected it, where
// a projectile is and what it touched — and content owns what any of it *means*.
// So this file spawns, moves, collides and emits, and never asks what a bomb does.

#include "footie/core/log.h"
#include <algorithm>
#include <vector>

#include "footie/sim/systems.h"
#include "footie/sim/world.h"

namespace fb {
namespace {

// Pickups appear in the attacking half of the team they are owed to, spread across
// the width so two awards in a row do not stack in one spot.
Vec3 pickupPosition(World& w, TeamId team) {
    Pcg32& rng = w.rng.stream(RngStream::Items);
    const float halfX = w.arena.halfExtents.x;
    const float halfZ = w.arena.halfExtents.z;

    const float towardGoal = team == 0 ? 1.0f : -1.0f;
    const float x = rng.rangeFloat(0.15f, 0.6f) * halfX * towardGoal;
    const float z = rng.rangeFloat(-0.7f, 0.7f) * halfZ;
    return Vec3{x, 0.5f, z};
}

}  // namespace

void sysItemsHazards(World& w) {
    const RulesTuning& rules = w.tuning.rules;

    // --- pay out the award pool ---------------------------------------------
    // The pool has been filling since Phase 3 (§4.3.1); this is where it becomes
    // something a player can pick up. Cadence lives here rather than in the mod so
    // that item pacing stays a property of the match, not of whichever item mod
    // happens to be installed.
    if (w.match.isLive()) {
        for (TeamId team = 0; team < 2; ++team) {
            if (w.pendingItemAwards[team] == 0) continue;
            if (w.itemSpawnCooldown[team] > 0) {
                --w.itemSpawnCooldown[team];
                continue;
            }
            if (w.itemTable.count == 0) continue;  // nothing registered to grant

            // Weighted draw from the registered table, from the item RNG stream so
            // adding another consumer elsewhere cannot shift it.
            std::uint32_t total = 0;
            for (int i = 0; i < w.itemTable.count; ++i) total += w.itemTable.weights[i];
            if (total == 0) continue;

            std::uint32_t roll = w.rng.stream(RngStream::Items).nextBelow(total);
            int chosen = 0;
            for (int i = 0; i < w.itemTable.count; ++i) {
                if (roll < w.itemTable.weights[i]) {
                    chosen = i;
                    break;
                }
                roll -= w.itemTable.weights[i];
            }

            const entt::entity pickup = w.registry.create();
            const Vec3 at = pickupPosition(w, team);
            w.registry.emplace<CTransform>(pickup, CTransform{at, Quat{}});
            w.registry.emplace<CRenderable>(pickup, CRenderable{RenderKind::ItemPickup});
            w.registry.emplace<CItemPickup>(pickup,
                                            CItemPickup{w.itemTable.ids[chosen], 30});
            w.registry.emplace<CTeam>(pickup, CTeam{team});

            --w.pendingItemAwards[team];
            w.itemSpawnCooldown[team] = rules.itemSpawnCooldownTicks;
            w.bus.emit(OnItemSpawn{World::toId(pickup), w.itemTable.ids[chosen]});
        }
    }

    // --- collection -----------------------------------------------------------
    // Sorted by entity id like every other cross-entity interaction, so two players
    // arriving on the same tick resolve the same way every run (DESIGN.md 3.5).
    std::vector<std::pair<EntityId, entt::entity>> collectors;
    for (auto [entity, pickup, transform] : w.registry.view<CItemPickup, CTransform>().each()) {
        if (pickup.armDelay > 0) {
            --pickup.armDelay;
            continue;
        }

        // Full pockets walk past: the pickup stays on the pitch for whichever
        // team still has room, rather than vanishing into a pocket that cannot
        // hold it. Anyone on the team collects — including AI teammates, whose
        // job with a human around is exactly this: fetch for the pocket.
        const int allowed = std::clamp(rules.maxHeldItems, 1, ItemPocket::kCapacity);
        collectors.clear();
        for (auto [player, playerTransform, playerState, team] :
             w.registry.view<CTransform, CCharState, CTeam>().each()) {
            if (team.team >= 2 || w.teamItems[team.team].count >= allowed) continue;
            if (w.registry.all_of<CStun>(player)) continue;
            if (distance(playerTransform.pos, transform.pos) > 1.2f) continue;
            collectors.emplace_back(World::toId(player), player);
        }
        if (collectors.empty()) continue;
        std::sort(collectors.begin(), collectors.end());

        const entt::entity taker = collectors.front().second;
        const TeamId takerTeam = w.registry.get<CTeam>(taker).team;
        w.teamItems[takerTeam].add(pickup.item);
        logInfo("item: '{}' banked for team {} ({} in pocket)", w.contentName(pickup.item),
                takerTeam, w.teamItems[takerTeam].count);
        w.bus.emit(OnItemPickup{World::toId(taker), pickup.item});
        w.registry.destroy(entity);
        break;  // one collection per tick keeps the view iteration valid
    }

    // --- choosing and using an item --------------------------------------------
    // Switching is its own action rather than a side effect of using: choosing
    // and committing are different decisions, which is the same reasoning that
    // put the two tackles on two buttons. The engine says only that an item was
    // used; what it does is the mod's, reached by the host subscribing to
    // OnItemUse.
    for (auto [entity, input, state, team] :
         w.registry.view<CPlayerInput, CCharState, CTeam>().each()) {
        if (team.team >= 2) continue;

        // The pocket belongs to the team, but its buttons belong to the human:
        // while a person is on the team, AI teammates neither cycle nor spend
        // it — what they collect waits for the player. A team with no human on
        // it plays its own pocket, so AI matches still throw bombs.
        const auto* human = w.registry.try_get<CHumanControlled>(entity);
        const bool mayUse = (human != nullptr && !human->aiDriven) || !teamHasHuman(w, team.team);
        if (!mayUse) continue;

        ItemPocket& pocket = w.teamItems[team.team];
        if (input.buffer.hasBufferedPress(Button::SwitchItem)) {
            input.buffer.consume(Button::SwitchItem);
            pocket.cycle();
        }

        if (pocket.count == 0) {
            if (input.buffer.hasBufferedPress(Button::UseItem)) {
                input.buffer.consume(Button::UseItem);
                logInfo("item: use pressed but team {} pocket is empty", team.team);
            }
            continue;
        }
        if (!input.buffer.hasBufferedPress(Button::UseItem)) continue;
        if (w.registry.all_of<CStun>(entity) || w.registry.all_of<CHitstop>(entity)) continue;

        input.buffer.consume(Button::UseItem);
        const ContentId used = pocket.useActive();
        logInfo("item: '{}' used by team {}", w.contentName(used), team.team);
        w.bus.emit(OnItemUse{World::toId(entity), used});
    }

    // --- projectiles ------------------------------------------------------------
    std::vector<entt::entity> expired;
    for (auto [entity, projectile, transform] :
         w.registry.view<CModProjectile, CTransform>().each()) {
        if (projectile.gravity) projectile.velocity.y += w.tuning.ball.gravity * kTickDtF;
        transform.pos = transform.pos + projectile.velocity * kTickDtF;

        // Ground and fence are the two things a projectile can hit that are not a
        // player. Both end its flight; the mod decides what that looks like.
        const float halfX = w.arena.halfExtents.x;
        const float halfZ = w.arena.halfExtents.z;
        const bool outOfBounds = std::abs(transform.pos.x) > halfX ||
                                 std::abs(transform.pos.z) > halfZ;
        if (transform.pos.y <= projectile.radius || outOfBounds) {
            transform.pos.y = projectile.radius;
            projectile.hitGround = true;
            w.bus.emit(OnHazardHit{World::toId(entity), kNoEntity, projectile.source,
                                   projectile.owner, transform.pos, projectile.velocity});
            expired.push_back(entity);
            continue;
        }

        // Victims sorted, again for a stable resolution order.
        std::vector<std::pair<EntityId, entt::entity>> hits;
        for (auto [player, playerTransform, team, state] :
             w.registry.view<CTransform, CTeam, CCharState>().each()) {
            (void)state;
            if (World::toId(player) == projectile.owner) continue;
            if (projectile.ownerTeam != kTeamNone && team.team == projectile.ownerTeam) continue;
            if (w.registry.all_of<CIFrames>(player)) continue;

            // A player is a capsule standing on the ground, not a point at their
            // feet: comparing against the transform origin meant anything thrown
            // at chest height sailed straight through everyone.
            const Vec3 flat{playerTransform.pos.x - transform.pos.x, 0.0f,
                            playerTransform.pos.z - transform.pos.z};
            if (length(flat) > projectile.radius + 0.5f) continue;
            const float feet = playerTransform.pos.y;
            if (transform.pos.y < feet - projectile.radius ||
                transform.pos.y > feet + 1.8f + projectile.radius) {
                continue;
            }
            hits.emplace_back(World::toId(player), player);
        }
        if (hits.empty()) continue;
        std::sort(hits.begin(), hits.end());

        w.bus.emit(OnHazardHit{World::toId(entity), hits.front().first, projectile.source,
                               projectile.owner, transform.pos, projectile.velocity});
        expired.push_back(entity);
    }
    for (const entt::entity entity : expired) {
        if (w.registry.valid(entity)) w.registry.destroy(entity);
    }

    // --- statuses ---------------------------------------------------------------
    // Ticked here rather than in sysStatus because a status is content: it is
    // registered by a mod, and it expires into an event a mod listens for.
    for (auto [entity, statuses] : w.registry.view<CStatusEffects>().each()) {
        for (CStatusEffects::Slot& slot : statuses.slots) {
            if (slot.id == kNoContent) continue;
            if (slot.remaining > 0) --slot.remaining;
            if (slot.remaining > 0) continue;

            const ContentId expiring = slot.id;
            slot = CStatusEffects::Slot{};
            w.bus.emit(OnStatusExpired{World::toId(entity), expiring, kNoContent});
        }
    }
}

}  // namespace fb
