#pragma once

// The v1 event catalog (DESIGN.md 3.4).
//
// This is simultaneously the internal notification surface (presentation and
// juice react to these) and the modding subscription surface. Every payload is
// a plain trivially-copyable struct so events can be recorded into replays and
// re-emitted during rollback re-simulation without allocation.
//
// Entities are referenced by EntityId, not entt::entity, so this header stays
// free of EnTT and the same ids can be handed to Lua as opaque handles.
//
// Adding an event is an API-version-visible change: append to the end of the
// variant, never reorder, so recorded replays keep their meaning.

#include <array>
#include <cstdint>
#include <string_view>
#include <variant>

#include "footie/core/math.h"
#include "footie/core/time.h"

namespace fb {

using EntityId = std::uint32_t;
inline constexpr EntityId kNoEntity = 0xFFFFFFFFu;

// Interned id for content defined in data/mods (items, statuses, characters,
// arenas, hazards). Produced by hashing the fully-qualified content name.
using ContentId = std::uint64_t;
inline constexpr ContentId kNoContent = 0;

using TeamId = std::uint8_t;
inline constexpr TeamId kTeamNone = 0xFFu;

// --- shared enums -------------------------------------------------------------

enum class BallMode : std::uint8_t { Free, Carried, PassInFlight, ShotInFlight };

enum class ShotKind : std::uint8_t { Normal, Charged, Super, OneTimer };

enum class PassKind : std::uint8_t { Ground, Lob };

// Which challenge was made. They are different moves, not degrees of the same
// one: a slide takes the ball, a heavy takes the player.
enum class TackleKind : std::uint8_t { Heavy, Slide };

enum class StunKind : std::uint8_t { Soft, Knockdown, FenceSlam };

enum class PossessionReason : std::uint8_t { Trap, Steal, Pickup, Loose, Kickoff, KeeperCatch };

enum class ShotOutcome : std::uint8_t { Goal, Save, Parry, Miss, Blocked };

// Ordered best to worst, so comparing two clicks with std::max yields the worse
// of them — a Super Strike is only as good as its sloppier half.
enum class SuperMeterResult : std::uint8_t { Perfect, Good, Ok, Fail };

enum class MatchPeriod : std::uint8_t { First, Second, Overtime };

// --- match / rules ------------------------------------------------------------

struct OnMatchStart {
    ContentId arenaId = kNoContent;
    std::uint64_t seed = 0;
};

struct OnMatchEnd {
    std::array<std::uint8_t, 2> score{};
    TeamId winnerTeam = kTeamNone;  // kTeamNone on a draw
    bool wasGoldenGoal = false;
};

struct OnPeriodStart { MatchPeriod period = MatchPeriod::First; };
struct OnPeriodEnd   { MatchPeriod period = MatchPeriod::First; };

struct OnKickoff {
    TeamId takingTeam = kTeamNone;
    Tick tick = 0;
};

struct OnClockExpired { MatchPeriod period = MatchPeriod::First; };

struct OnGoldenGoalStart {};

struct OnGoal {
    TeamId scoringTeam = kTeamNone;
    EntityId scorer = kNoEntity;
    EntityId assister = kNoEntity;
    ShotKind shotKind = ShotKind::Normal;
    float shotSpeed = 0.0f;
};

// --- ball / possession ----------------------------------------------------------

struct OnBallTouch {
    EntityId player = kNoEntity;
    EntityId prevToucher = kNoEntity;
    BallMode ballMode = BallMode::Free;
};

struct OnPossessionChange {
    EntityId newCarrier = kNoEntity;
    EntityId prevCarrier = kNoEntity;
    PossessionReason reason = PossessionReason::Loose;
};

struct OnPass {
    EntityId passer = kNoEntity;
    EntityId targetPlayer = kNoEntity;
    PassKind kind = PassKind::Ground;
    Vec3 aimPos{};
    bool perfect = false;
};

struct OnPassComplete {
    EntityId passer = kNoEntity;
    EntityId receiver = kNoEntity;
    bool wasOneTimer = false;
};

struct OnPassIntercepted {
    EntityId passer = kNoEntity;
    EntityId interceptor = kNoEntity;
};

// Fires when a teammate becomes eligible to receive a Perfect Pass; drives the
// "I'm open!" voice call and the over-head indicator (DESIGN.md 4.5).
struct OnPerfectPassWindow {
    EntityId player = kNoEntity;
    Tick expiresTick = 0;
};

struct OnPerfectPass {
    EntityId passer = kNoEntity;
    EntityId receiver = kNoEntity;
};

// --- shooting -------------------------------------------------------------------

struct OnShot {
    EntityId shooter = kNoEntity;
    ShotKind kind = ShotKind::Normal;
    float charge = 0.0f;
    Vec3 aimPos{};
    bool perfect = false;
};

struct OnShotResolved {
    EntityId shooter = kNoEntity;
    EntityId keeper = kNoEntity;
    ShotOutcome outcome = ShotOutcome::Miss;
};

struct OnChargeStart   { EntityId player = kNoEntity; };
struct OnChargeRelease { EntityId player = kNoEntity; float charge = 0.0f; };

struct OnSuperStrikeStart {
    EntityId shooter = kNoEntity;
    ContentId characterId = kNoContent;
};

struct OnSuperStrikeMeter {
    EntityId shooter = kNoEntity;
    SuperMeterResult cursorResult = SuperMeterResult::Fail;
    std::uint8_t orbCount = 0;
    // How close this click was (0..1) and where on the bar it landed, so
    // presentation can light up the band that was actually hit.
    float accuracy = 0.0f;
    float cursor = 0.0f;
};

// --- contact / combat -------------------------------------------------------------

struct OnTackle {
    EntityId tackler = kNoEntity;
    EntityId victim = kNoEntity;
    TackleKind kind = TackleKind::Heavy;
    bool hit = false;
};

struct OnKnockdown {
    EntityId victim = kNoEntity;
    EntityId source = kNoEntity;       // player, hazard or item entity
    ContentId sourceContent = kNoContent;
    TickCount stunTicks = 0;
};

struct OnFenceSlam {
    EntityId victim = kNoEntity;
    EntityId slammer = kNoEntity;
    std::uint16_t fenceSegment = 0;
};

struct OnGetUp { EntityId player = kNoEntity; };

struct OnDodge {
    EntityId player = kNoEntity;
    EntityId dodgedTackler = kNoEntity;
};

// Entity-scoped gameplay freeze. Sim-side and deterministic (DESIGN.md 4.3.4);
// presentation pairs shake and impact frames off it.
struct OnHitstop {
    static constexpr std::size_t kMaxEntities = 16;
    std::array<EntityId, kMaxEntities> entities{};
    std::uint8_t count = 0;
    TickCount ticks = 0;
};

// A tackle that landed on someone who was not carrying the ball. The original's
// substitute for a referee: play never stops, but the victim's team is awarded an
// item, which is what stops off-ball tackling being free (DESIGN.md 4.3.1).
struct OnOffBallTackle {
    EntityId tackler = kNoEntity;
    EntityId victim = kNoEntity;
    TeamId awardedTeam = kTeamNone;
};

// --- keeper -----------------------------------------------------------------------

struct OnSave {
    EntityId keeper = kNoEntity;
    EntityId shooter = kNoEntity;
    ShotKind shotKind = ShotKind::Normal;
};

struct OnParry {
    EntityId keeper = kNoEntity;
    EntityId shooter = kNoEntity;
    ShotKind shotKind = ShotKind::Normal;
};

// --- items / hazards / statuses -----------------------------------------------------

struct OnItemSpawn {
    EntityId pickupEntity = kNoEntity;
    ContentId itemDefId = kNoContent;
    Vec3 pos{};
};

struct OnItemPickup {
    EntityId player = kNoEntity;
    ContentId itemDefId = kNoContent;
};

struct OnItemUse {
    EntityId player = kNoEntity;
    ContentId itemDefId = kNoContent;
    Vec3 aimPos{};
};

struct OnHazardActivate {
    EntityId hazardEntity = kNoEntity;
    ContentId hazardDefId = kNoContent;
};

struct OnHazardDeactivate {
    EntityId hazardEntity = kNoEntity;
    ContentId hazardDefId = kNoContent;
};

struct OnHazardHit {
    EntityId hazardEntity = kNoEntity;
    EntityId victim = kNoEntity;
    ContentId hazardDefId = kNoContent;
    // Where and how fast, at the moment of contact. Carried in the event because
    // the handler that reads them is content-keyed and shared by every projectile
    // of that kind: what used to be captured in a per-spawn closure ("which way
    // was this one thrown") has to arrive with the hit instead.
    EntityId owner = kNoEntity;
    Vec3 at{};
    Vec3 velocity{};
};

struct OnStatusApplied {
    EntityId target = kNoEntity;
    ContentId statusId = kNoContent;
    ContentId sourceModId = kNoContent;
};

struct OnStatusExpired {
    EntityId target = kNoEntity;
    ContentId statusId = kNoContent;
    ContentId sourceModId = kNoContent;
};

// --- the variant ---------------------------------------------------------------------
// Order is part of the replay format: append only.

using Event = std::variant<
    OnMatchStart, OnMatchEnd, OnPeriodStart, OnPeriodEnd, OnKickoff, OnClockExpired,
    OnGoldenGoalStart, OnGoal,
    OnBallTouch, OnPossessionChange, OnPass, OnPassComplete, OnPassIntercepted,
    OnPerfectPassWindow, OnPerfectPass,
    OnShot, OnShotResolved, OnChargeStart, OnChargeRelease,
    OnSuperStrikeStart, OnSuperStrikeMeter,
    OnTackle, OnKnockdown, OnFenceSlam, OnGetUp, OnDodge, OnHitstop,
    OnSave, OnParry,
    OnItemSpawn, OnItemPickup, OnItemUse,
    OnHazardActivate, OnHazardDeactivate, OnHazardHit,
    OnStatusApplied, OnStatusExpired,
    // Appended: the variant order is part of the replay format.
    OnOffBallTackle
>;

inline constexpr std::size_t kEventTypeCount = std::variant_size_v<Event>;

// Compile-time index of an event type within the variant; the event bus uses it
// to bucket subscribers without any RTTI.
namespace detail {
template <typename T, typename Variant>
struct VariantIndex;

template <typename T, typename... Ts>
struct VariantIndex<T, std::variant<Ts...>> {
    static constexpr std::size_t value = [] {
        constexpr bool matches[] = {std::is_same_v<T, Ts>...};
        for (std::size_t i = 0; i < sizeof...(Ts); ++i) {
            if (matches[i]) return i;
        }
        return sizeof...(Ts);
    }();
    static_assert(value < sizeof...(Ts), "event type is not part of the Event variant");
};
}  // namespace detail

template <typename T>
inline constexpr std::size_t eventIndex = detail::VariantIndex<T, Event>::value;

// Human-readable name, used by logs, the debug event tap and (Phase 6) the Lua
// subscription API.
const char* eventName(std::size_t index);
std::size_t eventIndexFromName(std::string_view name);  // kEventTypeCount if unknown

inline const char* eventName(const Event& e) { return eventName(e.index()); }

}  // namespace fb
