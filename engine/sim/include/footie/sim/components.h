#pragma once

// Simulation components (DESIGN.md 3.3).
//
// HARD CONSTRAINT: every component here must be trivially copyable, with no
// heap indirection and no pointers. Registry snapshots are a memcpy per pool
// (DESIGN.md 3.7), which is what makes per-tick rollback affordable in Phase 8;
// a std::vector member in a component silently breaks that. The static_asserts
// at the bottom of this file enforce it at compile time — do not weaken them.
//
// Presentation-only state (models, skeletons, particle emitters) does NOT live
// here. It belongs in the presentation layer keyed by entity id, so that
// engine/sim links no rendering code at all.

#include <cstdint>

#include "footie/core/event_catalog.h"
#include "footie/core/math.h"
#include "footie/core/snapshot.h"
#include "footie/core/time.h"
#include "footie/sim/ball_trajectory.h"
#include "footie/sim/input.h"
#include "footie/sim/jolt_world.h"

namespace fb {

// --- identity & spatial ---------------------------------------------------------

struct CTransform {
    Vec3 pos{};
    Quat rot{};
};

struct CVelocity {
    Vec3 linear{};
};

// Tags the entity for the renderer. Data, not behaviour: SysSnapshot copies it
// into the frame snapshot and the presentation layer decides what that means.
struct CRenderable {
    RenderKind kind = RenderKind::DebugCapsule;
    float radius = 0.5f;
    float height = 1.8f;
};

// --- team & character -------------------------------------------------------------

enum class Role : std::uint8_t { Keeper, Defender, Mid, Striker };

struct CTeam {
    TeamId team = kTeamNone;
    Role role = Role::Mid;
    std::uint8_t rosterSlot = 0;
};

// Character stats on a 0..10 designer scale, resolved from content definitions
// (which in Phase 7 come from mods). Systems convert to physical units through
// tuning curves rather than using these raw.
struct CStats {
    float speed = 5.0f;
    float power = 5.0f;
    float defense = 5.0f;
    float chargeRate = 5.0f;
    float mass = 5.0f;
};

// Character state machine (DESIGN.md 4.2). Declared in full now so the snapshot
// format and animation mapping are stable from Phase 1; states not yet reachable
// are implemented in Phases 2-5.
enum class CharState : std::uint8_t {
    Idle = 0,
    Run,
    Sprint,
    Dodge,
    TackleHeavy,
    SlideTackle,
    Trapping,
    Pass,
    Lob,
    Charge,
    Shoot,
    SuperWindup,
    SuperMeter,
    Recover,
    Stunned,
    KnockedDown,
    FenceSlammed,
    GetUp,
    Celebrate,
    // Appended rather than slotted next to Trapping on purpose: charState is
    // serialised as an integer into snapshots and replays, so this enum is
    // append-only for the same reason the event catalog is.
    Receiving,   // a pass is on its way to this player; hold position for it
    Count,
};

const char* charStateName(CharState state);

struct CCharState {
    CharState state = CharState::Idle;
    TickCount ticksInState = 0;
    std::uint32_t stateArg = 0;  // meaning is per-state (e.g. tackle direction index)
};

// Written by the input layer for human slots and by the AI for everyone else;
// nothing downstream can tell which (DESIGN.md 3.6).
struct CPlayerInput {
    InputFrame frame{};
    InputBuffer buffer{};
    TickCount chargeHeldTicks = 0;
};

// What the AI has decided to do. Discrete, so the choice is inspectable — when
// the AI does something baffling, the first question is which action it picked.
enum class AIAction : std::uint8_t {
    ReturnToZone,
    ChaseBall,
    Tackle,
    Shoot,
    Pass,
    Dribble,
    MakeRun,
    CollectItem,   // appended: the enum is serialised, so order is fixed
};

const char* aiActionName(AIAction action);

// Field AI state (DESIGN.md 4.8). The brain writes CPlayerInput and nothing
// else, so the AI is bound by exactly the same state machine and frame data as a
// human — difficulty cannot smuggle in stat cheats.
struct CAIBrain {
    AIAction action = AIAction::ReturnToZone;
    EntityId actionTarget = kNoEntity;
    float actionScore = 0.0f;

    // Re-decide on a stagger keyed to entity id, so cost spreads across ticks and
    // the schedule is identical run to run.
    TickCount decideIntervalTicks = 10;
    TickCount actionCooldown = 0;
    // Tackling has its own clock. It used to share actionCooldown with shooting
    // and passing, which quietly meant that raising the tackle cooldown — a
    // difficulty knob about how often a defender lunges — also stopped that
    // player shooting for the same three seconds. A captain who made a challenge
    // could not then charge a Super Strike, and at the shipped difficulty
    // captains started no charges at all.
    TickCount tackleCooldown = 0;
    TickCount shotHeldTicks = 0;
    // How long this wind-up was always going to be, decided when it started.
    // Re-reading the situation every tick meant a player who began a shot in
    // space and was then closed down abandoned it instantly, which is how the
    // AI could never complete a charge under any real pressure.
    TickCount shotHoldTicks = 0;
    TickCount itemCooldown = 0;   // stops an item being spammed the tick it is picked up

    bool makingRun = false;
    std::int8_t wideSide = 1;  // which flank this player holds

    // Difficulty is decision quality only, never the rules (DESIGN.md 4.8), and
    // the values live in tuning/difficulty.lua rather than here: they are shared
    // by the whole team and switchable mid-match, so per-entity copies would only
    // be a second place for them to disagree. What stays per-entity is the state
    // the delay needs.
    TickCount reactionDelay = 0;    // ticks left before a deferred switch lands
    bool reactionPending = false;    // a better option is known but not adopted yet
};

// A deliberately minimal opponent: run at the ball, challenge when close.
//
// Superseded by CAIBrain. Kept only because the Phase 3 contact scene is a useful
// isolated fixture for tackling, where a full AI would make what happens harder
// to read.
struct CChaseBrain {
    float tackleRange = 2.0f;
    TickCount cooldown = 0;
};

// Present only on characters a local human currently controls.
struct CHumanControlled {
    std::int8_t slot = kNoHumanSlot;

    // True while the AI is playing this slot because its player is gone
    // (DESIGN.md 3.7). The component stays rather than being removed, which is what
    // makes the player's return possible: whoever comes back gets the same
    // character, and every peer reaches that conclusion the same way — by reading
    // simulation state — rather than by re-deriving "whose character was that".
    bool aiDriven = false;
};

// Kinematic character controller (DESIGN.md 4.2). Characters are never dynamic
// bodies: every displacement, including knockback, is explicit code that Jolt
// only resolves against geometry.
struct CCharController {
    BodyHandle body = kNoBody;
    Vec3 velocity{};        // current horizontal velocity, metres/second
    float yaw = 0.0f;       // facing, radians
    bool blocked = false;   // travel fell short this tick — Phase 3 reads this
};

// --- ball -----------------------------------------------------------------------

// The ball's control mode and everything needed to resolve it (DESIGN.md 4.1).
// Exactly one entity carries this.
struct CBall {
    BallMode mode = BallMode::Free;

    EntityId carrier = kNoEntity;           // valid in Carried
    EntityId intendedReceiver = kNoEntity;  // valid in PassInFlight
    EntityId lastToucher = kNoEntity;
    TeamId lastTouchTeam = kTeamNone;

    TrajectoryDef trajectory{};
    TickCount trajTick = 0;

    // Set by a Perfect Pass and carried into the finish, so a one-timer off it
    // is treated as a Perfect Shot (DESIGN.md 4.5).
    bool perfect = false;
    // Whether the perfect pass came off a human's boot, recorded at the kick:
    // auto-switch hands the passer's CHumanControlled to the receiver the
    // moment the ball leaves, so by landing the passer no longer looks human.
    // The item award reads this instead (rewards describe players).
    bool perfectByHuman = false;
    TickCount perfectDecay = 0;

    // What kind of shot is in flight, for the keeper's save model. Recorded on
    // the ball rather than passed through an event so the keeper can read it at
    // any point during the flight.
    ShotKind shotKind = ShotKind::Normal;
    float shotCharge = 0.0f;
    bool shotWasPerfect = false;
    // How well the Super Strike meter was hit, for the keeper's save model. The
    // continuous quality is what the save chance uses; the grade is for display.
    SuperMeterResult shotSuperResult = SuperMeterResult::Fail;
    float shotSuperQuality = 0.0f;

    // Blocks immediate re-capture, so a passer cannot instantly reclaim their
    // own pass and a trap cannot re-fire on the tick it completes.
    TickCount captureCooldown = 0;

    // A receiver who has committed to striking this pass first time
    // (DESIGN.md 4.5). Declaring intent early is what turns a reception into a
    // kick: capture is suppressed for this player, so the ball is never trapped
    // and then kicked, and the strike happens as soon as the ball is playable
    // for the kind of shot asked for.
    EntityId oneTimerArmedBy = kNoEntity;
    bool oneTimerLofted = false;

    BodyHandle body = kNoBody;
};

// Per-character possession state.
struct CPossession {
    TickCount trapTicksRemaining = 0;
    TickCount sinceLastTouch = 1000;

    // True when the current possession came from a pass aimed at this player.
    // Only that opens the post-trap one-timer window: trapping a loose ball and
    // pressing shoot should charge a shot, not fire a weak first-timer
    // (DESIGN.md 4.5).
    bool trappedFromPass = false;
};

// Shot charge (DESIGN.md 4.4). The Super Strike states arrive in Phase 5.
//
// Shots fire on RELEASE, never on press. A tap is simply a release with
// near-zero charge. Firing on press would mean a shot could go off before the
// charge had a chance to start — which it did, whenever the character was in a
// committed state such as Trapping.
struct CChargeMeter {
    float charge = 0.0f;
    TickCount heldTicks = 0;
    bool charging = false;

    // Which of the two shot buttons is being charged. Both charge identically;
    // only the resulting trajectory differs.
    bool lofted = false;

    // Set for exactly one tick by sysCharState and consumed by sysBallControl,
    // which owns the ball and therefore owns actually launching the shot.
    bool releasedThisTick = false;
    float releasedCharge = 0.0f;
    bool releasedLofted = false;

    // A Super Strike released this tick, and how well the meter was hit: the
    // grade is what the player is told, the quality is what decides the shot.
    bool releasedSuper = false;
    SuperMeterResult superResult = SuperMeterResult::Fail;
    float superQuality = 0.0f;
};

// Which character definition this player was spawned from (DESIGN.md 6.5). Absent
// on an unmodded build, where every player is the same anonymous default.
struct CCharacterId {
    ContentId id = kNoContent;
};

// Marks a character able to perform a Super Strike (DESIGN.md 4.4).
//
// A component rather than a flag on the team, because "captain" is a property of
// the character definition, not the squad slot. Nothing limits a team to one:
// an all-captain squad is simply five characters that all have this, which is
// how the robot team works with no engine special-casing (DESIGN.md decision 18).
struct CCaptain {
    ContentId superId = kNoContent;  // which super, once characters are content
};

// The two-click timing meter, live only during CharState::SuperMeter.
struct CSuperMeter {
    float cursor = 0.0f;        // 0..1 across the bar
    float direction = 1.0f;     // sweeping out, then back
    std::uint8_t clicks = 0;
    SuperMeterResult results[2]{SuperMeterResult::Fail, SuperMeterResult::Fail};
    // Where each click landed and how close it was (0..1). Kept per click rather
    // than folded into a running total so the HUD can show the player exactly
    // where they hit — being told "good" without being shown where teaches
    // nothing about how to do better.
    float clickAt[2]{};
    float accuracy[2]{};
    TickCount elapsed = 0;
};

// Tracks a player's eligibility to receive a Perfect Pass (DESIGN.md 4.5).
struct CPerfectWindow {
    bool active = false;
    Tick expiresTick = 0;
    Tick rearmTick = 0;
};

// --- goalkeeper (DESIGN.md 4.6) ------------------------------------------------------

enum class KeeperState : std::uint8_t {
    Positioning,   // holding the arc
    Tracking,      // a shot is incoming; the outcome is already decided
    Diving,        // playing out the decided outcome
    Smothering,    // flattening a carrier who has got too close
    HoldingBall,
    Beaten,
};

struct CKeeper {
    KeeperState state = KeeperState::Positioning;
    TickCount ticksInState = 0;

    // The outcome of the shot currently incoming, decided once when it was struck
    // rather than contested per tick (DESIGN.md 4.6). Playing out a known result
    // is what lets the animation commit.
    ShotOutcome decided = ShotOutcome::Miss;
    bool hasDecision = false;
    EntityId shooter = kNoEntity;

    // Who last touched the ball when the decision was taken. The decision belongs
    // to *that* touch and is not re-rolled until somebody else plays the ball:
    // without this the keeper re-decided every time its read of the flight
    // flickered, taking a fresh roll each time, and a single shot was contested
    // three times over. It was quietly the most generous term in the save model and
    // it was not in the tuning file.
    EntityId decidedForTouch = kNoEntity;
    // Where the keeper expects to meet the ball, so the dive commits to a spot.
    Vec3 interceptPoint{};

    // Consecutive saves stack a penalty, so sustained pressure tells.
    std::uint8_t recentSaves = 0;
    Tick lastSaveTick = 0;

    // Stops a keeper spamming smothers, and lets him reset onto his line between
    // them.
    TickCount smotherCooldown = 0;
};

// --- contact & combat (DESIGN.md 4.3) ------------------------------------------------

// Present while the character is stunned; its presence is the condition, so
// there is no "is stunned" flag to fall out of step with a counter.
struct CStun {
    TickCount remaining = 0;
    StunKind kind = StunKind::Soft;
};

// Present while immune to tackles. Hazards and items decide for themselves
// whether to respect it (DESIGN.md 4.3.3).
struct CIFrames {
    TickCount remaining = 0;
};

// Entity-scoped gameplay freeze. Sim-side and therefore deterministic: hitstop
// changes when things happen, so it cannot live in presentation (DESIGN.md
// 4.3.4). Systems skip entities carrying it.
struct CHitstop {
    TickCount remaining = 0;
};

// An explicit displacement curve rather than a physics impulse. Characters are
// kinematic, so knockback is fed through the controller and collides with the
// fence like any other motion — which is how a fence slam is detected at all.
struct CKnockback {
    Vec3 direction{};
    float speed = 0.0f;
    TickCount remaining = 0;
    TickCount total = 0;
    bool hard = false;
};

// The active window of a tackle. Kept on the tackler rather than spawned as a
// separate hitbox entity: it is swept from the tackler either way, and this
// avoids per-tackle entity churn in the registry that rollback would have to
// snapshot.
struct CTackle {
    bool slide = false;
    TickCount windup = 0;
    TickCount active = 0;
    TickCount recover = 0;
    float reach = 1.0f;
    bool hasHit = false;   // one tackle connects at most once
};

// --- lifetime ----------------------------------------------------------------------

struct CLifetime {
    Tick despawnTick = 0;
};

// Everything a mod spawns is tagged, so disabling or hot-reloading a mod can
// remove exactly its entities and nothing else (DESIGN.md 6.7).
struct CModOwned {
    ContentId modId = kNoContent;
};

// --- items (DESIGN.md 6.5) -----------------------------------------------------------

// What a player is carrying. One slot, as in the original: holding a second item
// would turn item use into inventory management.
// Held power-ups, oldest first, one of them active. A fixed-capacity queue
// rather than a vector for the same reason every sim component is: this is
// snapshotted every tick under rollback, so it has to be memcpy and nothing
// else. How many of the slots a match actually allows is tuning
// (rules.max_held_items); the array is merely the ceiling.
struct CItemHolder {
    static constexpr int kCapacity = 4;

    std::array<ContentId, kCapacity> items{kNoContent, kNoContent, kNoContent, kNoContent};
    std::uint8_t count = 0;
    std::uint8_t active = 0;

    ContentId activeItem() const {
        return count == 0 ? kNoContent : items[active];
    }

    bool add(ContentId item) {
        if (count >= kCapacity) return false;
        items[count++] = item;
        return true;
    }

    // Removes the active item and closes the gap, keeping pickup order. The
    // active slot stays put — after using the second of three, you are looking
    // at what was third — except when that would point past the end.
    ContentId useActive() {
        if (count == 0) return kNoContent;
        const ContentId used = items[active];
        for (int i = active; i + 1 < count; ++i) {
            items[static_cast<std::size_t>(i)] = items[static_cast<std::size_t>(i) + 1];
        }
        --count;
        items[count] = kNoContent;
        if (active >= count) active = 0;
        return used;
    }

    void cycle() {
        if (count > 1) active = static_cast<std::uint8_t>((active + 1) % count);
    }
};

// A pickup lying on the pitch, waiting to be run into.
struct CItemPickup {
    ContentId item = kNoContent;
    TickCount armDelay = 0;  // cannot be collected for a moment after spawning
};

// A projectile a mod spawned. The simulation owns the motion and the collision —
// they change the match, so they cannot live in Lua — and the mod owns what
// happens on contact, reached through OnHazardHit (DESIGN.md 6.4).
struct CModProjectile {
    EntityId owner = kNoEntity;
    ContentId source = kNoContent;   // item or hazard that spawned it
    TeamId ownerTeam = kTeamNone;    // never hits its own thrower's team
    Vec3 velocity{};
    float radius = 0.4f;
    bool gravity = true;
    bool hitGround = false;
};

// A status effect. Fixed-size and inline on the player rather than a container per
// entity: statuses are snapshotted every tick under rollback, and an allocation
// per player per tick is not a cost worth carrying for four slots.
struct CStatusEffects {
    static constexpr int kMaxStatuses = 4;

    struct Slot {
        ContentId id = kNoContent;
        TickCount remaining = 0;
        // What the engine understands a status to do. Anything richer is the mod's
        // own business, driven from OnStatusApplied.
        float speedScale = 1.0f;
        float saveChanceScale = 1.0f;
        bool preventsAction = false;
    };

    std::array<Slot, kMaxStatuses> slots{};

    float speedScale() const {
        float scale = 1.0f;
        for (const Slot& slot : slots) {
            if (slot.id != kNoContent) scale *= slot.speedScale;
        }
        return scale;
    }
};

// --- compile-time guarantees ---------------------------------------------------------
// These are the Phase 8 rollback prerequisite, enforced from Phase 1 because
// retrofitting copyability onto a grown component set is brutal.

#define FOOTIE_ASSERT_COMPONENT(T)                                               \
    static_assert(std::is_trivially_copyable_v<T>,                               \
                  #T " must be trivially copyable: sim components are snapshotted " \
                     "by memcpy for rollback (DESIGN.md 3.7)");                  \
    static_assert(std::is_default_constructible_v<T>, #T " must be default constructible")

FOOTIE_ASSERT_COMPONENT(CTransform);
FOOTIE_ASSERT_COMPONENT(CVelocity);
FOOTIE_ASSERT_COMPONENT(CRenderable);
FOOTIE_ASSERT_COMPONENT(CTeam);
FOOTIE_ASSERT_COMPONENT(CStats);
FOOTIE_ASSERT_COMPONENT(CCharState);
FOOTIE_ASSERT_COMPONENT(CPlayerInput);
FOOTIE_ASSERT_COMPONENT(CHumanControlled);
FOOTIE_ASSERT_COMPONENT(CLifetime);
FOOTIE_ASSERT_COMPONENT(CModOwned);
FOOTIE_ASSERT_COMPONENT(CCharacterId);
FOOTIE_ASSERT_COMPONENT(CItemHolder);
FOOTIE_ASSERT_COMPONENT(CItemPickup);
FOOTIE_ASSERT_COMPONENT(CModProjectile);
FOOTIE_ASSERT_COMPONENT(CStatusEffects);
FOOTIE_ASSERT_COMPONENT(CCharController);
FOOTIE_ASSERT_COMPONENT(CBall);
FOOTIE_ASSERT_COMPONENT(CPossession);
FOOTIE_ASSERT_COMPONENT(CChargeMeter);
FOOTIE_ASSERT_COMPONENT(CPerfectWindow);
FOOTIE_ASSERT_COMPONENT(CStun);
FOOTIE_ASSERT_COMPONENT(CIFrames);
FOOTIE_ASSERT_COMPONENT(CHitstop);
FOOTIE_ASSERT_COMPONENT(CKnockback);
FOOTIE_ASSERT_COMPONENT(CTackle);
FOOTIE_ASSERT_COMPONENT(CChaseBrain);
FOOTIE_ASSERT_COMPONENT(CKeeper);
FOOTIE_ASSERT_COMPONENT(CAIBrain);
FOOTIE_ASSERT_COMPONENT(CCaptain);
FOOTIE_ASSERT_COMPONENT(CSuperMeter);

}  // namespace fb
