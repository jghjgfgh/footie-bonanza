// The world-facing half of the API (DESIGN.md 6.4): reads, validated mutations,
// spawning, and content registration.
//
// Every function here is written from the same suspicion — that the mod calling it
// is wrong about something. Handles are checked against the registry, positions are
// clamped into the arena, and anything that would let content reach past the
// contract (a raw entity, an engine pointer, a save-roll override) simply is not
// offered. A mod cannot crash the match through this surface; the worst it can do
// is get an error in its own log.

#include "api_world.h"

#include <algorithm>
#include <cmath>

#include "api_common.h"
#include "footie/core/det_math.h"
#include "footie/core/log.h"
#include "footie/script/mod_host.h"
#include "footie/sim/combat.h"
#include "footie/sim/world.h"
#include "mod_internal.h"

namespace fb {
namespace {

// Resolves a handle to a live entity, or raises in the calling mod. Raising is the
// right answer rather than returning nil: a stale handle means the mod is holding
// something it should have dropped, and silently doing nothing hides that.
entt::entity resolve(World& world, PlayerHandle handle, const char* what) {
    const entt::entity entity = World::fromId(handle);
    if (!world.registry.valid(entity)) {
        throw sol::error(std::string(what) + ": stale handle");
    }
    return entity;
}

Vec3 clampToArena(const World& world, Vec3 position) {
    const Vec3 half = world.arena.halfExtents;
    return Vec3{std::clamp(position.x, -half.x + 0.5f, half.x - 0.5f),
                std::clamp(position.y, 0.0f, half.y),
                std::clamp(position.z, -half.z + 0.5f, half.z - 0.5f)};
}

std::string roleName(Role role) {
    switch (role) {
        case Role::Keeper:   return "keeper";
        case Role::Defender: return "defender";
        case Role::Mid:      return "mid";
        case Role::Striker:  return "striker";
    }
    return "mid";
}

}  // namespace

void installWorldApi(Mod& mod, WorldApiContext context) {
    lua_State* const L = mod.vm.state();
    sol::table strikers = sol::state_view(L)["strikers"];

    Mod* self = &mod;
    const auto worldOf = [context]() -> World* { return *context.world; };

    // --- match ---------------------------------------------------------------
    sol::table match = strikers.create_named("match");
    match.set_function("state", [worldOf, L]() -> sol::object {
        sol::state_view lua(L);
        World* w = worldOf();
        if (!w) return sol::lua_nil;
        sol::table out = lua.create_table();
        out["phase"] = matchPhaseName(w->match.phase);
        out["period"] = periodName(w->match.period);
        out["clock_ticks"] = static_cast<double>(w->match.clockRemaining);
        out["score"] = lua.create_table_with(1, w->match.score[0], 2, w->match.score[1]);
        out["live"] = w->match.isLive();
        return out;
    });
    match.set_function("players", [worldOf, L](sol::optional<int> team) {
        sol::state_view lua(L);
        sol::table out = lua.create_table();
        World* w = worldOf();
        if (!w) return out;

        // Sorted by handle, and returned as an array: iteration order is part of
        // the deterministic contract, so a hash map here would be a desync.
        std::vector<PlayerHandle> handles;
        for (auto [entity, teamComponent, state] : w->registry.view<CTeam, CCharState>().each()) {
            (void)state;
            if (team && teamComponent.team != static_cast<TeamId>(*team)) continue;
            handles.push_back(World::toId(entity));
        }
        std::sort(handles.begin(), handles.end());
        for (std::size_t i = 0; i < handles.size(); ++i) out[i + 1] = handles[i];
        return out;
    });

    // --- player reads ---------------------------------------------------------
    sol::table player = strikers.create_named("player");
    player.set_function("info", [worldOf, L](PlayerHandle handle) -> sol::object {
        sol::state_view lua(L);
        World* w = worldOf();
        if (!w) return sol::lua_nil;
        const entt::entity entity = resolve(*w, handle, "player.info");

        sol::table out = lua.create_table();
        out["pos"] = pushVec3(lua, w->registry.get<CTransform>(entity).pos);
        if (const auto* controller = w->registry.try_get<CCharController>(entity)) {
            out["vel"] = pushVec3(lua, controller->velocity);
            // Unit vector on the pitch plane, from the deterministic tables:
            // info feeds sim-side mod logic, so std::sin would be a desync.
            float sinYaw = 0.0f;
            float cosYaw = 1.0f;
            detSinCos(controller->yaw, sinYaw, cosYaw);
            out["facing"] = pushVec3(lua, Vec3{sinYaw, 0.0f, cosYaw});
        }
        if (const auto* team = w->registry.try_get<CTeam>(entity)) {
            out["team"] = static_cast<int>(team->team);
        }
        if (const auto* team = w->registry.try_get<CTeam>(entity)) {
            out["role"] = roleName(team->role);
        }
        if (const auto* state = w->registry.try_get<CCharState>(entity)) {
            out["state"] = charStateName(state->state);
        }
        out["stunned"] = w->registry.all_of<CStun>(entity);
        out["has_iframes"] = w->registry.all_of<CIFrames>(entity);
        out["is_captain"] = w->registry.all_of<CCaptain>(entity);
        out["is_keeper"] = w->registry.all_of<CKeeper>(entity);

        const auto* memberTeam = w->registry.try_get<CTeam>(entity);
        const ContentId teamItem = memberTeam && memberTeam->team < 2
                                       ? w->teamItems[memberTeam->team].activeItem()
                                       : kNoContent;
        out["held_item"] = teamItem != kNoContent
                               ? sol::make_object(lua, ModHost::contentName(teamItem))
                               : sol::object(sol::lua_nil);

        const auto* ball = w->registry.valid(w->ball) ? w->registry.try_get<CBall>(w->ball)
                                                      : nullptr;
        out["carrying"] = ball && ball->mode == BallMode::Carried &&
                          ball->carrier == static_cast<EntityId>(handle);
        return out;
    });
    player.set_function("stats", [worldOf, L](PlayerHandle handle) -> sol::object {
        sol::state_view lua(L);
        World* w = worldOf();
        if (!w) return sol::lua_nil;
        const entt::entity entity = resolve(*w, handle, "player.stats");
        const auto* stats = w->registry.try_get<CStats>(entity);
        if (!stats) return sol::lua_nil;

        sol::table out = lua.create_table();
        out["speed"] = stats->speed;
        out["power"] = stats->power;
        out["defense"] = stats->defense;
        return out;
    });

    // --- player mutations -----------------------------------------------------
    // All of them route through the same contact helpers the engine uses, so a
    // knockdown from a mod means exactly what a knockdown from a tackle means.
    player.set_function("stun", [worldOf](PlayerHandle handle, const std::string& kind,
                                          double ticks) {
        World* w = worldOf();
        if (!w) return;
        const entt::entity entity = resolve(*w, handle, "player.stun");
        StunKind stunKind = StunKind::Soft;
        if (!stunKindFromName(kind, stunKind)) {
            throw sol::error("player.stun: kind must be 'soft', 'knockdown' or 'fence_slam'");
        }
        applyStun(*w, entity, stunKind, static_cast<TickCount>(std::max(0.0, ticks)));
    });
    player.set_function("apply_knockback", [worldOf](PlayerHandle handle, sol::table direction,
                                                     double strength) {
        World* w = worldOf();
        if (!w) return;
        const entt::entity entity = resolve(*w, handle, "player.apply_knockback");
        Vec3 dir = readVec3(direction);
        dir.y = 0.0f;
        if (lengthSq(dir) < 1e-4f) throw sol::error("player.apply_knockback: direction is zero");

        // Strength is 0..1 across the engine's own soft-to-hard range rather than a
        // raw speed: a mod should not be able to invent a knockback bigger than the
        // game has an animation for.
        const float clamped = static_cast<float>(std::clamp(strength, 0.0, 1.0));
        const CombatTuning& t = w->tuning.combat;
        const float speed = lerpf(t.knockbackSoftSpeed, t.knockbackHardSpeed, clamped);
        applyKnockback(*w, entity, normalized(dir), speed, clamped > 0.6f);
    });
    player.set_function("apply_status", [worldOf, self, L](PlayerHandle handle,
                                                        const std::string& statusId,
                                                        sol::table options) {
        sol::state_view lua(L);
        World* w = worldOf();
        if (!w) return false;
        const entt::entity entity = resolve(*w, handle, "player.apply_status");
        auto& statuses = w->registry.get_or_emplace<CStatusEffects>(entity);

        const ContentId id = ModHost::internContent(statusId);
        const auto ticks = static_cast<TickCount>(std::max(0.0, options.get_or("ticks", 60.0)));

        CStatusEffects::Slot slot;
        slot.id = id;
        slot.remaining = ticks;
        slot.speedScale = options.get_or("speed_scale", 1.0f);
        slot.saveChanceScale = options.get_or("save_chance_scale", 1.0f);
        slot.preventsAction = options.get_or("prevents_action", false);
        if (sol::optional<sol::table> color = options["color"]) {
            const auto channel = [&](const char* key) {
                return static_cast<std::uint32_t>(
                    std::clamp(color->get_or(key, 0.0), 0.0, 255.0));
            };
            slot.color = (channel("r") << 16) | (channel("g") << 8) | channel("b");
        }

        // A status that stops a player acting also takes the ball off them.
        // Without this, freezing the carrier handed the frozen team a perfect
        // shield: the ball sat locked in unmovable hands, and the orb was a
        // gift to its victim. The pop mirrors a tackle's loose ball.
        if (slot.preventsAction && w->registry.valid(w->ball)) {
            auto* ball = w->registry.try_get<CBall>(w->ball);
            const auto* ballTransform = w->registry.try_get<CTransform>(w->ball);
            if (ball && ballTransform && ball->mode == BallMode::Carried &&
                ball->carrier == World::toId(entity)) {
                const EntityId previous = ball->carrier;
                ball->carrier = kNoEntity;
                ball->intendedReceiver = kNoEntity;
                ball->trajTick = 0;
                ball->mode = BallMode::Free;
                ball->captureCooldown = w->tuning.ball.possessionCooldownTicks * 2;
                if (w->physics && ball->body != kNoBody) {
                    w->physics->setBallSimulated(ball->body, true);
                    w->physics->teleportBody(
                        ball->body, ballTransform->pos,
                        Vec3{0.0f, w->tuning.combat.looseBallPopLift, 0.0f});
                }
                w->bus.emit(OnPossessionChange{kNoEntity, previous, PossessionReason::Loose});
            }
        }

        // Refreshing an existing status rather than stacking a second copy: four
        // slots is not many, and two boots should not make you twice as fast.
        for (CStatusEffects::Slot& existing : statuses.slots) {
            if (existing.id != id) continue;
            existing = slot;
            w->bus.emit(OnStatusApplied{World::toId(entity), id, kNoContent});
            return true;
        }
        for (CStatusEffects::Slot& existing : statuses.slots) {
            if (existing.id != kNoContent) continue;
            existing = slot;
            w->bus.emit(OnStatusApplied{World::toId(entity), id, kNoContent});
            return true;
        }
        logWarn("[{}] apply_status: no free status slot on that player", self->manifest.id);
        return false;
    });
    player.set_function("clear_status", [worldOf](PlayerHandle handle,
                                                  const std::string& statusId) {
        World* w = worldOf();
        if (!w) return false;
        const entt::entity entity = resolve(*w, handle, "player.clear_status");
        auto* statuses = w->registry.try_get<CStatusEffects>(entity);
        if (!statuses) return false;

        const ContentId id = ModHost::internContent(statusId);
        for (CStatusEffects::Slot& slot : statuses->slots) {
            if (slot.id != id) continue;
            slot = CStatusEffects::Slot{};
            w->bus.emit(OnStatusExpired{World::toId(entity), id, kNoContent});
            return true;
        }
        return false;
    });
    player.set_function("has_status", [worldOf](PlayerHandle handle,
                                                const std::string& statusId) {
        World* w = worldOf();
        if (!w) return false;
        const entt::entity entity = resolve(*w, handle, "player.has_status");
        const auto* statuses = w->registry.try_get<CStatusEffects>(entity);
        if (!statuses) return false;
        const ContentId id = ModHost::internContent(statusId);
        for (const CStatusEffects::Slot& slot : statuses->slots) {
            if (slot.id == id) return true;
        }
        return false;
    });

    // --- ball ------------------------------------------------------------------
    sol::table ball = strikers.create_named("ball");
    ball.set_function("state", [worldOf, L]() -> sol::object {
        sol::state_view lua(L);
        World* w = worldOf();
        if (!w || !w->registry.valid(w->ball)) return sol::lua_nil;
        const auto& b = w->registry.get<CBall>(w->ball);

        sol::table out = lua.create_table();
        out["mode"] = ballModeName(b.mode);
        out["pos"] = pushVec3(lua, w->registry.get<CTransform>(w->ball).pos);
        out["carrier"] = b.carrier == kNoEntity ? sol::object(sol::lua_nil)
                                                : sol::make_object(lua, b.carrier);
        out["last_touch_team"] = static_cast<int>(b.lastTouchTeam);
        out["perfect"] = b.perfect;
        return out;
    });
    ball.set_function("force_loose", [worldOf]() {
        World* w = worldOf();
        if (!w || !w->registry.valid(w->ball)) return false;
        auto& b = w->registry.get<CBall>(w->ball);
        if (b.mode != BallMode::Carried) return false;

        // Through the same path a tackle uses, so "the ball came loose" has one
        // meaning regardless of what caused it.
        return forceBallLoose(*w);
    });

    // --- queries -----------------------------------------------------------------
    sol::table query = strikers.create_named("query");
    query.set_function("players_in_radius", [worldOf, L](sol::table centre, double radius) {
        sol::state_view lua(L);
        sol::table out = lua.create_table();
        World* w = worldOf();
        if (!w) return out;

        const Vec3 at = readVec3(centre);
        const auto range = static_cast<float>(std::max(0.0, radius));

        // Sorted by distance then handle, because "nearest" has to be the same
        // nearest on every machine when two players are equidistant.
        std::vector<std::pair<float, PlayerHandle>> found;
        for (auto [entity, transform, state] : w->registry.view<CTransform, CCharState>().each()) {
            const float d = distance(transform.pos, at);
            if (d > range) continue;
            found.emplace_back(d, World::toId(entity));
        }
        std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) {
            if (a.first != b.first) return a.first < b.first;
            return a.second < b.second;
        });
        for (std::size_t i = 0; i < found.size(); ++i) out[i + 1] = found[i].second;
        return out;
    });

    sol::table arena = strikers.create_named("arena");
    arena.set_function("info", [worldOf, L]() -> sol::object {
        sol::state_view lua(L);
        World* w = worldOf();
        if (!w) return sol::lua_nil;
        sol::table out = lua.create_table();
        out["half_extents"] = pushVec3(lua, w->arena.halfExtents);
        out["goal_half_width"] = w->arena.goalHalfWidth;
        out["goal_height"] = w->arena.goalHeight;

        const World::ArenaDef* active = w->arenaTable.find(w->arenaTable.chosen);
        out["id"] = active ? sol::make_object(lua, ModHost::contentName(active->id))
                           : sol::object(sol::lua_nil);

        // The hazards this arena asked for, so a hazard mod can sit installed and
        // silent in an arena that never wanted it.
        sol::table hazards = lua.create_table();
        if (active) {
            for (int i = 0; i < active->hazardCount; ++i) {
                hazards[i + 1] = ModHost::contentName(active->hazards[static_cast<std::size_t>(i)]);
            }
        }
        out["hazards"] = hazards;
        return out;
    });
    arena.set_function("has_hazard", [worldOf](const std::string& hazardId) {
        World* w = worldOf();
        return w && w->arenaHasHazard(ModHost::internContent(hazardId));
    });

    // --- spawning ------------------------------------------------------------------
    sol::table spawn = strikers.create_named("spawn");
    spawn.set_function("item_pickup", [worldOf, self, L](const std::string& itemId,
                                                      sol::table position) -> sol::object {
        sol::state_view lua(L);
        World* w = worldOf();
        if (!w) return sol::lua_nil;
        const ContentId id = ModHost::internContent(itemId);

        const entt::entity entity = w->registry.create();
        w->registry.emplace<CTransform>(entity,
                                        CTransform{clampToArena(*w, readVec3(position)), Quat{}});
        w->registry.emplace<CRenderable>(entity, CRenderable{RenderKind::ItemPickup});
        w->registry.emplace<CItemPickup>(entity, CItemPickup{id, 15});
        w->registry.emplace<CModOwned>(entity,
                                       CModOwned{ModHost::internContent(self->manifest.id)});

        self->ledger.entities.push_back(World::toId(entity));
        w->bus.emit(OnItemSpawn{World::toId(entity), id});
        return sol::make_object(lua, World::toId(entity));
    });

    spawn.set_function("marker", [worldOf, self, L](sol::table spec) -> sol::object {
        sol::state_view lua(L);
        World* w = worldOf();
        if (!w) return sol::lua_nil;

        const entt::entity entity = w->registry.create();
        w->registry.emplace<CTransform>(
            entity, CTransform{clampToArena(*w, readVec3(spec["pos"])), Quat{}});
        w->registry.emplace<CRenderable>(entity, CRenderable{RenderKind::Marker});

        CModMarker marker;
        if (sol::optional<sol::table> color = spec["color"]) {
            const auto channel = [&](const char* key) {
                return static_cast<std::uint32_t>(
                    std::clamp(color->get_or(key, 0.0), 0.0, 255.0));
            };
            marker.color = (channel("r") << 16) | (channel("g") << 8) | channel("b");
        }
        marker.radius = spec.get_or("radius", 0.35f);
        marker.remaining =
            static_cast<TickCount>(std::max(0.0, spec.get_or("lifetime_ticks", 0.0)));
        if (sol::optional<sol::table> slideFrom = spec["slide_from"]) {
            marker.slideTo = clampToArena(*w, readVec3(spec["pos"]));
            marker.slideRemaining =
                static_cast<TickCount>(std::max(1.0, spec.get_or("slide_ticks", 12.0)));
            w->registry.get<CTransform>(entity).pos = clampToArena(*w, readVec3(*slideFrom));
        }
        w->registry.emplace<CModMarker>(entity, marker);
        w->registry.emplace<CModOwned>(entity,
                                       CModOwned{ModHost::internContent(self->manifest.id)});

        self->ledger.entities.push_back(World::toId(entity));
        return sol::make_object(lua, World::toId(entity));
    });

    spawn.set_function("projectile", [worldOf, self, L](sol::table spec) -> sol::object {
        sol::state_view lua(L);
        World* w = worldOf();
        if (!w) return sol::lua_nil;

        sol::optional<sol::table> position = spec["pos"];
        sol::optional<sol::table> velocity = spec["vel"];
        if (!position || !velocity) throw sol::error("spawn.projectile needs pos and vel");

        // What this projectile *is* comes from a registered kind rather than from
        // callbacks passed in here. A per-spawn closure was host-side state keyed
        // by entity, and that could survive neither a rollback nor a rejoin; a
        // registered kind is content, which survives both by construction.
        const std::string kind = spec.get_or("kind", std::string{});
        if (kind.empty()) {
            throw sol::error("spawn.projectile needs a kind (register_projectile first)");
        }
        const ContentId kindId = ModHost::internContent(self->manifest.id + "/" + kind);
        if (self->projectileKinds.find(kindId) == self->projectileKinds.end()) {
            throw sol::error("spawn.projectile: '" + kind +
                             "' is not a registered projectile of this mod");
        }

        CModProjectile projectile;
        projectile.velocity = readVec3(*velocity);
        projectile.radius = spec.get_or("radius", 0.4f);
        projectile.gravity = spec.get_or("gravity", true);
        projectile.source = kindId;
        if (sol::optional<sol::table> color = spec["color"]) {
            const auto channel = [&](const char* key) {
                return static_cast<std::uint32_t>(
                    std::clamp(color->get_or(key, 0.0), 0.0, 255.0));
            };
            projectile.color = (channel("r") << 16) | (channel("g") << 8) | channel("b");
        }

        sol::optional<PlayerHandle> owner = spec["owner"];
        if (owner) {
            const entt::entity ownerEntity = World::fromId(*owner);
            if (w->registry.valid(ownerEntity)) {
                projectile.owner = *owner;
                if (const auto* team = w->registry.try_get<CTeam>(ownerEntity)) {
                    projectile.ownerTeam = team->team;
                }
            }
        }

        const entt::entity entity = w->registry.create();
        w->registry.emplace<CTransform>(entity,
                                        CTransform{clampToArena(*w, readVec3(*position)), Quat{}});
        w->registry.emplace<CRenderable>(entity, CRenderable{RenderKind::Hazard});
        w->registry.emplace<CModProjectile>(entity, projectile);
        w->registry.emplace<CModOwned>(entity,
                                       CModOwned{ModHost::internContent(self->manifest.id)});

        const auto lifetime = static_cast<TickCount>(spec.get_or("lifetime_ticks", 300.0));
        w->registry.emplace<CLifetime>(entity, CLifetime{w->tick + lifetime});

        const EntityId handle = World::toId(entity);
        self->ledger.entities.push_back(handle);
        return sol::make_object(lua, handle);
    });

    sol::table entity = strikers.create_named("entity");
    entity.set_function("despawn", [worldOf, self, L](PlayerHandle handle) {
        sol::state_view lua(L);
        World* w = worldOf();
        if (!w) return false;
        // Only its own: the ledger is the authority on what this mod may remove.
        const auto found = std::find(self->ledger.entities.begin(), self->ledger.entities.end(),
                                     static_cast<EntityId>(handle));
        if (found == self->ledger.entities.end()) {
            throw sol::error("entity.despawn: not an entity this mod spawned");
        }
        const entt::entity target = World::fromId(handle);
        if (w->registry.valid(target)) w->registry.destroy(target);
        self->ledger.entities.erase(found);
        return true;
    });

    // --- content registration -------------------------------------------------------
    sol::table content = strikers.create_named("content");
    content.set_function("register_item", [worldOf, self, L](sol::table definition) {
        sol::state_view lua(L);
        World* w = worldOf();
        sol::optional<std::string> id = definition["id"];
        if (!id || id->empty()) throw sol::error("register_item needs an id");

        // Ids are namespaced by mod, so two mods can both ship a "bomb".
        const std::string fullId = self->manifest.id + "/" + *id;
        const ContentId contentId = ModHost::internContent(fullId);

        ModItem item;
        item.id = contentId;
        item.name = definition.get_or("name", *id);
        ModHost::internDisplayName(contentId, item.name);
        item.spawnWeight = static_cast<std::uint32_t>(
            std::max(0.0, definition.get_or("spawn_weight", 10.0)));
        item.onUse = definition["on_use"];
        item.aiUtility = definition["ai_utility"];

        self->items[contentId] = std::move(item);
        self->ledger.content.push_back(contentId);
        if (w) w->itemTable.add(contentId, self->items[contentId].spawnWeight);
        return fullId;
    });
    content.set_function("register_projectile", [self](sol::table definition) {
        sol::optional<std::string> id = definition["id"];
        if (!id || id->empty()) throw sol::error("register_projectile needs an id");
        const std::string fullId = self->manifest.id + "/" + *id;
        const ContentId contentId = ModHost::internContent(fullId);

        Mod::ProjectileKind kind;
        kind.onHitPlayer = definition["on_hit_player"];
        kind.onHitGround = definition["on_hit_ground"];
        self->projectileKinds[contentId] = std::move(kind);
        self->ledger.content.push_back(contentId);
        return fullId;
    });
    content.set_function("register_status", [self](sol::table definition) {
        sol::optional<std::string> id = definition["id"];
        if (!id || id->empty()) throw sol::error("register_status needs an id");
        const std::string fullId = self->manifest.id + "/" + *id;
        const ContentId contentId = ModHost::internContent(fullId);
        self->ledger.content.push_back(contentId);
        return fullId;
    });
    content.set_function("register_character", [worldOf, self](sol::table definition) {
        World* w = worldOf();
        sol::optional<std::string> id = definition["id"];
        if (!id || id->empty()) throw sol::error("register_character needs an id");

        const std::string fullId = self->manifest.id + "/" + *id;
        const ContentId contentId = ModHost::internContent(fullId);

        World::CharacterDef character;
        character.id = contentId;
        character.isCaptain = definition.get_or("is_captain", false);
        character.canKeep = definition.get_or("can_keep", false);

        // Stats are on the designer's 0..10 scale and clamped to it. A mod that
        // asks for speed 40 is not getting a fast character, it is getting a bug
        // report about a player who cannot be caught.
        sol::optional<sol::table> stats = definition["stats"];
        if (stats) {
            const auto stat = [&](const char* key, float fallback) {
                return std::clamp(stats->get_or(key, fallback), 0.0f, 10.0f);
            };
            character.stats.speed = stat("speed", 5.0f);
            character.stats.power = stat("power", 5.0f);
            character.stats.defense = stat("defense", 5.0f);
            character.stats.chargeRate = stat("charge_rate", 5.0f);
            character.stats.mass = stat("mass", 5.0f);
        }

        if (w && !w->roster.addCharacter(character)) {
            throw sol::error("register_character: the roster is full");
        }
        self->ledger.content.push_back(contentId);
        return fullId;
    });

    content.set_function("register_team_preset", [worldOf, self](sol::table definition) {
        World* w = worldOf();
        sol::optional<std::string> id = definition["id"];
        if (!id || id->empty()) throw sol::error("register_team_preset needs an id");

        sol::optional<sol::table> members = definition["characters"];
        if (!members) throw sol::error("register_team_preset needs a characters array");

        const std::string fullId = self->manifest.id + "/" + *id;
        World::TeamPreset preset;
        preset.id = ModHost::internContent(fullId);
        ModHost::internDisplayName(preset.id, definition.get_or("name", std::string{}));

        // Squad order is keeper first, then the field. An array rather than a map,
        // because which player stands where is exactly the kind of ordering a hash
        // map would quietly scramble.
        for (std::size_t i = 1; i <= members->size(); ++i) {
            sol::optional<std::string> member = (*members)[i];
            if (!member) continue;
            if (preset.count >= World::TeamPreset::kMaxMembers) break;

            // Bare names resolve inside the registering mod, so a preset does not
            // have to repeat its own id on every line.
            const std::string memberId =
                member->find('/') == std::string::npos ? self->manifest.id + "/" + *member
                                                       : *member;
            preset.members[static_cast<std::size_t>(preset.count++)] =
                ModHost::internContent(memberId);
        }

        if (w && !w->roster.addPreset(preset)) {
            throw sol::error("register_team_preset: too many presets");
        }
        self->ledger.content.push_back(preset.id);
        return fullId;
    });

    content.set_function("register_arena", [worldOf, self](sol::table definition) {
        World* w = worldOf();
        sol::optional<std::string> id = definition["id"];
        if (!id || id->empty()) throw sol::error("register_arena needs an id");

        const std::string fullId = self->manifest.id + "/" + *id;
        World::ArenaDef definitionOut;
        definitionOut.id = ModHost::internContent(fullId);
        ModHost::internDisplayName(definitionOut.id, definition.get_or("name", std::string{}));

        // Geometry is clamped to what the rest of the game can cope with: the
        // camera fit, the keeper's arc and the AI's zones are all expressed in
        // fractions of these, and a 400-metre pitch would break all three quietly.
        sol::optional<sol::table> extents = definition["half_extents"];
        if (extents) {
            const Vec3 half = readVec3(*extents);
            definitionOut.desc.halfExtents = Vec3{std::clamp(half.x, 10.0f, 60.0f),
                                          std::clamp(half.y, 2.0f, 12.0f),
                                          std::clamp(half.z, 7.0f, 40.0f)};
        }
        definitionOut.desc.goalHalfWidth =
            std::clamp(definition.get_or("goal_half_width", definitionOut.desc.goalHalfWidth), 1.5f,
                       definitionOut.desc.halfExtents.z * 0.8f);
        definitionOut.desc.goalHeight = std::clamp(definition.get_or("goal_height", definitionOut.desc.goalHeight),
                                           1.5f, definitionOut.desc.halfExtents.y);
        definitionOut.desc.fenceRestitution =
            std::clamp(definition.get_or("fence_restitution", definitionOut.desc.fenceRestitution), 0.0f,
                       0.95f);

        // Hazards are named, not defined: what one does belongs to whichever mod
        // registered it, and an arena only says which it wants.
        sol::optional<sol::table> hazards = definition["hazards"];
        if (hazards) {
            for (std::size_t i = 1; i <= hazards->size(); ++i) {
                sol::optional<std::string> hazard = (*hazards)[i];
                if (!hazard) continue;
                if (definitionOut.hazardCount >= World::ArenaDef::kMaxHazards) break;
                const std::string hazardId = hazard->find('/') == std::string::npos
                                                 ? self->manifest.id + "/" + *hazard
                                                 : *hazard;
                definitionOut.hazards[static_cast<std::size_t>(definitionOut.hazardCount++)] =
                    ModHost::internContent(hazardId);
            }
        }

        if (w && !w->arenaTable.add(definitionOut)) throw sol::error("register_arena: too many arenas");
        self->ledger.content.push_back(definitionOut.id);
        return fullId;
    });

    content.set_function("disable", [worldOf, self, L](const std::string& contentId) {
        sol::state_view lua(L);
        World* w = worldOf();
        const ContentId id = ModHost::internContent(contentId);
        if (w) w->itemTable.remove(id);
        self->items.erase(id);
        return true;
    });

    // --- fx / audio (fire and forget) --------------------------------------------
    // Command emitters: they must never be readable by the simulation, so for now
    // they only log. When the particle and audio systems land they will enqueue onto
    // the presentation lane, and mods will not have to change.
    const auto enqueue = [worldOf, context](const std::string& path, sol::optional<sol::table> options,
                                            bool isAudio) {
        World* w = worldOf();
        ModHost::FxCommand command;
        command.path = path;
        command.tick = w ? w->tick : 0;
        command.isAudio = isAudio;
        if (options) {
            // The mods' idiom is fx.play(name, pos) — a bare position table.
            // Detect that shape, and accept pos as a field too.
            sol::optional<double> bareX = (*options)["x"];
            if (bareX) {
                command.pos = readVec3(*options);
                command.hasPos = true;
            } else {
                command.volume = options->get_or("volume", 1.0f);
                command.pitch = options->get_or("pitch", 1.0f);
                if (sol::optional<sol::table> pos = (*options)["pos"]) {
                    command.pos = readVec3(*pos);
                    command.hasPos = true;
                }
            }
        }
        context.commands->push_back(std::move(command));
    };

    sol::table fx = strikers.create_named("fx");
    fx.set_function("play", [enqueue](const std::string& path, sol::optional<sol::table> options) {
        enqueue(path, options, /*isAudio=*/false);
    });
    sol::table audio = strikers.create_named("audio");
    audio.set_function("play",
                       [enqueue](const std::string& path, sol::optional<sol::table> options) {
                           enqueue(path, options, /*isAudio=*/true);
                       });
    audio.set_function("stinger", [enqueue](const std::string& path) {
        enqueue(path, sol::nullopt, /*isAudio=*/true);
    });
}

}  // namespace fb
