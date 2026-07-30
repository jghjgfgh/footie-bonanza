#include "api_common.h"

#include "footie/script/mod_host.h"

namespace fb {
namespace {

// EntityId fields become nil rather than 0 when empty: a mod writing
// `if e.scorer then` is the natural reading, and handing out a handle that means
// "nobody" invites it to be passed straight back in.
void setHandle(sol::table& table, const char* key, EntityId id) {
    if (id == kNoEntity) {
        table[key] = sol::lua_nil;
    } else {
        table[key] = static_cast<PlayerHandle>(id);
    }
}

void setContent(sol::table& table, const char* key, ContentId id) {
    if (id == kNoContent) {
        table[key] = sol::lua_nil;
    } else {
        table[key] = ModHost::contentName(id);
    }
}

}  // namespace

sol::table pushVec3(sol::state_view lua, Vec3 v) {
    sol::table table = lua.create_table();
    table["x"] = v.x;
    table["y"] = v.y;
    table["z"] = v.z;
    return table;
}

Vec3 readVec3(const sol::table& table) {
    return Vec3{table.get_or("x", 0.0f), table.get_or("y", 0.0f), table.get_or("z", 0.0f)};
}

std::string_view teamName(TeamId team) {
    switch (team) {
        case 0: return "home";
        case 1: return "away";
        default: return "none";
    }
}

std::string_view periodName(MatchPeriod period) {
    switch (period) {
        case MatchPeriod::First:    return "first";
        case MatchPeriod::Second:   return "second";
        case MatchPeriod::Overtime: return "overtime";
    }
    return "first";
}

std::string_view ballModeName(BallMode mode) {
    switch (mode) {
        case BallMode::Free:          return "free";
        case BallMode::Carried:       return "carried";
        case BallMode::PassInFlight:  return "pass_in_flight";
        case BallMode::ShotInFlight:  return "shot_in_flight";
    }
    return "free";
}

std::string_view shotKindName(ShotKind kind) {
    switch (kind) {
        case ShotKind::Normal:   return "normal";
        case ShotKind::Charged:  return "charged";
        case ShotKind::OneTimer: return "one_timer";
        case ShotKind::Super:    return "super";
    }
    return "normal";
}

std::string_view shotOutcomeName(ShotOutcome outcome) {
    switch (outcome) {
        case ShotOutcome::Goal:    return "goal";
        case ShotOutcome::Save:    return "save";
        case ShotOutcome::Parry:   return "parry";
        case ShotOutcome::Miss:    return "miss";
        case ShotOutcome::Blocked: return "blocked";
    }
    return "miss";
}

std::string_view possessionReasonName(PossessionReason reason) {
    switch (reason) {
        case PossessionReason::Trap:        return "trap";
        case PossessionReason::Steal:       return "steal";
        case PossessionReason::Pickup:      return "pickup";
        case PossessionReason::Loose:       return "loose";
        case PossessionReason::Kickoff:     return "kickoff";
        case PossessionReason::KeeperCatch: return "keeper_catch";
    }
    return "loose";
}

std::string_view passKindName(PassKind kind) {
    switch (kind) {
        case PassKind::Ground: return "ground";
        case PassKind::Lob:    return "lob";
    }
    return "ground";
}

std::string_view tackleKindName(TackleKind kind) {
    switch (kind) {
        case TackleKind::Heavy: return "heavy";
        case TackleKind::Slide: return "slide";
    }
    return "heavy";
}

std::string_view stunKindName(StunKind kind) {
    switch (kind) {
        case StunKind::Soft:      return "soft";
        case StunKind::Knockdown: return "knockdown";
        case StunKind::FenceSlam: return "fence_slam";
    }
    return "soft";
}

std::string_view superResultName(SuperMeterResult result) {
    switch (result) {
        case SuperMeterResult::Perfect: return "perfect";
        case SuperMeterResult::Good:    return "good";
        case SuperMeterResult::Ok:      return "ok";
        case SuperMeterResult::Fail:    return "fail";
    }
    return "fail";
}

bool stunKindFromName(std::string_view name, StunKind& out) {
    if (name == "soft") { out = StunKind::Soft; return true; }
    if (name == "knockdown") { out = StunKind::Knockdown; return true; }
    if (name == "fence_slam") { out = StunKind::FenceSlam; return true; }
    return false;
}

// One visitor over the catalog variant. Every event type gets its fields spelled
// out: a generic fallback that quietly omitted unknown fields would leave mods
// unable to tell "this event has no such field" from "the host forgot it".
sol::table eventToTable(sol::state_view lua, const Event& event) {
    sol::table t = lua.create_table();
    t["type"] = eventName(event.index());

    std::visit(
        [&](const auto& e) {
            using T = std::decay_t<decltype(e)>;

            if constexpr (std::is_same_v<T, OnMatchStart>) {
                setContent(t, "arena_id", e.arenaId);
                t["seed"] = static_cast<double>(e.seed);
            } else if constexpr (std::is_same_v<T, OnMatchEnd>) {
                t["score"] = lua.create_table_with(1, e.score[0], 2, e.score[1]);
                t["winner"] = e.winnerTeam == kTeamNone
                                  ? sol::object(sol::lua_nil)
                                  : sol::make_object(lua, teamName(e.winnerTeam));
                t["golden_goal"] = e.wasGoldenGoal;
            } else if constexpr (std::is_same_v<T, OnPeriodStart> ||
                                 std::is_same_v<T, OnPeriodEnd> ||
                                 std::is_same_v<T, OnClockExpired>) {
                t["period"] = periodName(e.period);
            } else if constexpr (std::is_same_v<T, OnKickoff>) {
                t["team"] = teamName(e.takingTeam);
                t["tick"] = static_cast<double>(e.tick);
            } else if constexpr (std::is_same_v<T, OnGoal>) {
                t["team"] = teamName(e.scoringTeam);
                setHandle(t, "scorer", e.scorer);
                setHandle(t, "assister", e.assister);
                t["shot_kind"] = shotKindName(e.shotKind);
                t["shot_speed"] = e.shotSpeed;
            } else if constexpr (std::is_same_v<T, OnBallTouch>) {
                setHandle(t, "player", e.player);
                setHandle(t, "previous", e.prevToucher);
                t["ball_mode"] = ballModeName(e.ballMode);
            } else if constexpr (std::is_same_v<T, OnPossessionChange>) {
                setHandle(t, "carrier", e.newCarrier);
                setHandle(t, "previous", e.prevCarrier);
                t["reason"] = possessionReasonName(e.reason);
            } else if constexpr (std::is_same_v<T, OnPass>) {
                setHandle(t, "passer", e.passer);
                setHandle(t, "target", e.targetPlayer);
                t["kind"] = passKindName(e.kind);
                t["aim"] = pushVec3(lua, e.aimPos);
                t["perfect"] = e.perfect;
            } else if constexpr (std::is_same_v<T, OnPassComplete>) {
                setHandle(t, "passer", e.passer);
                setHandle(t, "receiver", e.receiver);
                t["one_timer"] = e.wasOneTimer;
            } else if constexpr (std::is_same_v<T, OnPassIntercepted>) {
                setHandle(t, "passer", e.passer);
                setHandle(t, "interceptor", e.interceptor);
            } else if constexpr (std::is_same_v<T, OnPerfectPassWindow>) {
                setHandle(t, "player", e.player);
                t["expires_tick"] = static_cast<double>(e.expiresTick);
            } else if constexpr (std::is_same_v<T, OnPerfectPass>) {
                setHandle(t, "passer", e.passer);
                setHandle(t, "receiver", e.receiver);
            } else if constexpr (std::is_same_v<T, OnShot>) {
                setHandle(t, "shooter", e.shooter);
                t["kind"] = shotKindName(e.kind);
                t["charge"] = e.charge;
                t["aim"] = pushVec3(lua, e.aimPos);
                t["perfect"] = e.perfect;
            } else if constexpr (std::is_same_v<T, OnShotResolved>) {
                setHandle(t, "shooter", e.shooter);
                setHandle(t, "keeper", e.keeper);
                t["outcome"] = shotOutcomeName(e.outcome);
            } else if constexpr (std::is_same_v<T, OnChargeStart>) {
                setHandle(t, "player", e.player);
            } else if constexpr (std::is_same_v<T, OnChargeRelease>) {
                setHandle(t, "player", e.player);
                t["charge"] = e.charge;
            } else if constexpr (std::is_same_v<T, OnSuperStrikeStart>) {
                setHandle(t, "shooter", e.shooter);
                setContent(t, "character_id", e.characterId);
            } else if constexpr (std::is_same_v<T, OnSuperStrikeMeter>) {
                setHandle(t, "shooter", e.shooter);
                t["result"] = superResultName(e.cursorResult);
                t["click"] = e.orbCount;
                t["accuracy"] = e.accuracy;
                t["cursor"] = e.cursor;
            } else if constexpr (std::is_same_v<T, OnTackle>) {
                setHandle(t, "tackler", e.tackler);
                setHandle(t, "victim", e.victim);
                t["kind"] = tackleKindName(e.kind);
                t["hit"] = e.hit;
            } else if constexpr (std::is_same_v<T, OnKnockdown>) {
                setHandle(t, "victim", e.victim);
                setHandle(t, "source", e.source);
                setContent(t, "source_content", e.sourceContent);
                t["stun_ticks"] = static_cast<double>(e.stunTicks);
            } else if constexpr (std::is_same_v<T, OnFenceSlam>) {
                setHandle(t, "victim", e.victim);
                setHandle(t, "slammer", e.slammer);
                t["fence_segment"] = e.fenceSegment;
            } else if constexpr (std::is_same_v<T, OnGetUp>) {
                setHandle(t, "player", e.player);
            } else if constexpr (std::is_same_v<T, OnDodge>) {
                setHandle(t, "player", e.player);
                setHandle(t, "dodged_tackler", e.dodgedTackler);
            } else if constexpr (std::is_same_v<T, OnHitstop>) {
                sol::table players = lua.create_table();
                for (std::uint8_t i = 0; i < e.count && i < OnHitstop::kMaxEntities; ++i) {
                    players[i + 1] = static_cast<PlayerHandle>(e.entities[i]);
                }
                t["players"] = players;
                t["ticks"] = static_cast<double>(e.ticks);
            } else if constexpr (std::is_same_v<T, OnOffBallTackle>) {
                setHandle(t, "tackler", e.tackler);
                setHandle(t, "victim", e.victim);
                t["awarded_team"] = teamName(e.awardedTeam);
            } else if constexpr (std::is_same_v<T, OnSave> || std::is_same_v<T, OnParry>) {
                setHandle(t, "keeper", e.keeper);
                setHandle(t, "shooter", e.shooter);
                t["shot_kind"] = shotKindName(e.shotKind);
            } else if constexpr (std::is_same_v<T, OnItemSpawn>) {
                setHandle(t, "entity", e.pickupEntity);
                setContent(t, "item_id", e.itemDefId);
            } else if constexpr (std::is_same_v<T, OnItemPickup> ||
                                 std::is_same_v<T, OnItemUse>) {
                setHandle(t, "player", e.player);
                setContent(t, "item_id", e.itemDefId);
            } else if constexpr (std::is_same_v<T, OnHazardActivate> ||
                                 std::is_same_v<T, OnHazardDeactivate>) {
                setHandle(t, "entity", e.hazardEntity);
                setContent(t, "hazard_id", e.hazardDefId);
            } else if constexpr (std::is_same_v<T, OnHazardHit>) {
                setHandle(t, "entity", e.hazardEntity);
                setHandle(t, "victim", e.victim);
                setContent(t, "hazard_id", e.hazardDefId);
                setHandle(t, "owner", e.owner);
                t["pos"] = lua.create_table_with("x", e.at.x, "y", e.at.y, "z", e.at.z);
                t["vel"] = lua.create_table_with("x", e.velocity.x, "y", e.velocity.y, "z",
                                                 e.velocity.z);
            } else if constexpr (std::is_same_v<T, OnStatusApplied> ||
                                 std::is_same_v<T, OnStatusExpired>) {
                setHandle(t, "target", e.target);
                setContent(t, "status_id", e.statusId);
                setContent(t, "source_mod", e.sourceModId);
            }
        },
        event);

    return t;
}

}  // namespace fb
