#include "footie/core/event_catalog.h"

#include <array>
#include <string_view>

namespace fb {
namespace {

// Index-aligned with the Event variant. The static_asserts below make a
// mismatch a compile error rather than a mislabelled log line.
constexpr std::array<std::string_view, kEventTypeCount> kEventNames{
    "OnMatchStart", "OnMatchEnd", "OnPeriodStart", "OnPeriodEnd", "OnKickoff",
    "OnClockExpired", "OnGoldenGoalStart", "OnGoal",
    "OnBallTouch", "OnPossessionChange", "OnPass", "OnPassComplete",
    "OnPassIntercepted", "OnPerfectPassWindow", "OnPerfectPass",
    "OnShot", "OnShotResolved", "OnChargeStart", "OnChargeRelease",
    "OnSuperStrikeStart", "OnSuperStrikeMeter",
    "OnTackle", "OnKnockdown", "OnFenceSlam", "OnGetUp", "OnDodge", "OnHitstop",
    "OnSave", "OnParry",
    "OnItemSpawn", "OnItemPickup", "OnItemUse",
    "OnHazardActivate", "OnHazardDeactivate", "OnHazardHit",
    "OnStatusApplied", "OnStatusExpired",
    "OnOffBallTackle",
};

static_assert(kEventNames[eventIndex<OnMatchStart>] == "OnMatchStart");
static_assert(kEventNames[eventIndex<OnGoal>] == "OnGoal");
static_assert(kEventNames[eventIndex<OnPerfectPass>] == "OnPerfectPass");
static_assert(kEventNames[eventIndex<OnHitstop>] == "OnHitstop");
static_assert(kEventNames[eventIndex<OnStatusExpired>] == "OnStatusExpired");
static_assert(kEventNames[eventIndex<OnOffBallTackle>] == "OnOffBallTackle");

}  // namespace

const char* eventName(std::size_t index) {
    if (index >= kEventTypeCount) return "UnknownEvent";
    return kEventNames[index].data();
}

std::size_t eventIndexFromName(std::string_view name) {
    for (std::size_t i = 0; i < kEventTypeCount; ++i) {
        if (kEventNames[i] == name) return i;
    }
    return kEventTypeCount;
}

}  // namespace fb
