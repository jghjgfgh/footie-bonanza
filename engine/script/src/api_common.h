#pragma once

// Shared plumbing for the Lua bindings.
//
// Two rules run through all of it. Mods never see an engine pointer or a raw
// entity — handles are integers and are validated on every use — and enums cross
// the boundary as strings, because a mod comparing against 3 is a mod that breaks
// the day the enum gains a member.

#include <sol/sol.hpp>

#include <string>
#include <string_view>

#include "footie/core/event_catalog.h"
#include "footie/core/math.h"

namespace fb {

class World;

// A player handle is exactly the sim's EntityId: EnTT already packs index and
// generation into it, which is the (index, generation) pair the API promises, and
// a stale handle fails registry.valid() rather than aliasing a new entity.
using PlayerHandle = std::uint32_t;

sol::table pushVec3(sol::state_view lua, Vec3 v);
Vec3 readVec3(const sol::table& table);

// Enum names. Kept here rather than next to the enums because they are part of the
// mod-facing contract: renaming one is an API break, and that is easier to notice
// when they all sit in one list.
std::string_view teamName(TeamId team);
std::string_view periodName(MatchPeriod period);
std::string_view ballModeName(BallMode mode);
std::string_view shotKindName(ShotKind kind);
std::string_view shotOutcomeName(ShotOutcome outcome);
std::string_view possessionReasonName(PossessionReason reason);
std::string_view passKindName(PassKind kind);
std::string_view tackleKindName(TackleKind kind);
std::string_view stunKindName(StunKind kind);
std::string_view superResultName(SuperMeterResult result);
bool stunKindFromName(std::string_view name, StunKind& out);

// Builds the read-only table a mod's event callback receives.
sol::table eventToTable(sol::state_view lua, const Event& event);

}  // namespace fb
