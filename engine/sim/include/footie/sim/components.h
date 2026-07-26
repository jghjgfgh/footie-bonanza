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
    TackleLunge,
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

// A deliberately minimal opponent: run at the ball, challenge when close.
//
// Not the AI. The real thing — role zones, ball-relative offsets, utility action
// selection — is Phase 4 (DESIGN.md 4.8). This exists only so contact has
// something to happen against before then, and is replaced wholesale.
struct CChaseBrain {
    float tackleRange = 2.0f;
    TickCount cooldown = 0;
};

// Present only on characters a local human currently controls.
struct CHumanControlled {
    std::int8_t slot = kNoHumanSlot;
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
    TickCount perfectDecay = 0;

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
};

// Tracks a player's eligibility to receive a Perfect Pass (DESIGN.md 4.5).
struct CPerfectWindow {
    bool active = false;
    Tick expiresTick = 0;
    Tick rearmTick = 0;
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

}  // namespace fb
