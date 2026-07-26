#pragma once

// Tuning tables (DESIGN.md 7.3).
//
// Every feel-critical constant lives in tuning/*.lua and is loaded into these
// typed structs at boot, then reloaded whenever the file changes. This is the
// primary mitigation for the project's biggest risk — "ball feel is wrong" —
// because it turns a tuning pass from an edit/compile/relaunch cycle into an
// edit/save cycle with the game still running.
//
// Lua arrives here in Phase 2, well before the modding API in Phase 6. That is
// deliberate: it makes the tuning loop good early and de-risks the Lua
// integration long before mods depend on it.
//
// Determinism note: tuning values are inputs to the simulation, so two peers
// with different tuning files will diverge. Phase 8's parity handshake hashes
// these files along with the mod set for exactly that reason.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "footie/core/math.h"
#include "footie/core/time.h"

namespace fb {

struct MovementTuning {
    float walkSpeed = 6.0f;         // m/s at stat 5
    float sprintSpeed = 9.0f;
    float speedPerStatPoint = 0.45f;  // added per point of CStats::speed above 5
    float acceleration = 45.0f;     // m/s^2
    float deceleration = 60.0f;
    float turnRateDegrees = 720.0f; // deg/s
    float carrierSpeedScale = 0.92f;  // carrying the ball is slower than chasing it
    float chargeSpeedScale = 0.40f;   // charging is slow and therefore risky

    // How much a player can move while a pass is travelling to them. Zero by
    // default: a pass is solved to where the receiver stood when it was played,
    // so a receiver who runs simply moves out of their own pass. Holding the
    // spot is what makes the pass connect (DESIGN.md 3.6).
    float receivingMoveScale = 0.0f;

    TickCount dodgeTicks = 18;
    float dodgeSpeed = 14.0f;
    TickCount dodgeIFrames = 10;
    TickCount dodgeCooldownTicks = 24;
};

struct BallTuning {
    float radius = 0.22f;
    float restitution = 0.55f;
    float rollingFriction = 0.55f;
    float gravity = -22.0f;          // exaggerated: arcade arcs, not real football

    // Possession magnet (DESIGN.md 4.1).
    float captureRadius = 1.2f;
    float captureConeDegrees = 120.0f;
    float trapSpeedThreshold = 18.0f;  // relative speed above which a trap fails
    TickCount trappingTicks = 6;
    float dribbleDistance = 0.9f;      // how far in front of the carrier it sits
    float dribbleSpring = 18.0f;
    float dribbleDamping = 7.0f;
    TickCount possessionCooldownTicks = 12;  // stops instant re-capture after a pass

    // Passing.
    float passSpeed = 18.0f;
    float passSpeedPerPower = 0.8f;
    float lobApexHeight = 3.2f;
    float lobFlightSeconds = 0.9f;
    float perfectPassSpeedScale = 1.35f;

    // Shooting.
    float shotSpeedMin = 20.0f;       // tap shot
    float shotSpeedMax = 38.0f;       // fully charged
    float shotSpeedPerPower = 1.1f;
    float chargeSweetSpotLow = 0.80f;
    float chargeSweetSpotHigh = 0.95f;
    float chargeSweetSpotBonus = 1.15f;
    TickCount chargeFullTicks = 50;
    TickCount overchargeGraceTicks = 30;
    float overchargeReleaseCharge = 0.7f;

    // One-timers and Perfect Passes (DESIGN.md 4.5).
    TickCount oneTimerFlightWindow = 12;  // ticks before arrival that count
    TickCount oneTimerTrapWindow = 10;    // ticks after contact that still count

    // How the four pass/shot combinations play out (DESIGN.md 4.5). None of them
    // trap first; the difference is how soon the ball is playable and how clean
    // the contact is.
    //
    // A lofted strike can meet the ball high, so a lob into a chip goes almost
    // immediately. A flat strike needs the ball down near boot height, so a lob
    // into a ground shot waits for it to drop — the delay is the ball falling,
    // not an animation.
    float oneTimerReachHeight = 2.6f;      // highest a player can strike at all
    float oneTimerFlatMaxHeight = 1.3f;    // highest a flat drive can be struck
    // Reaching for an aerial strike covers more ground than a boot-height one,
    // as a multiple of captureRadius. This is what makes a lob into a chip the
    // quickest finish in the game: the striker meets the ball on its way down
    // instead of waiting for it to arrive at their feet.
    float oneTimerLoftedReachScale = 1.9f;
    float oneTimerVolleyPowerScale = 0.85f;  // airborne ball struck flat
    float oneTimerScoopPowerScale = 0.90f;   // grounded ball lofted
    TickCount perfectWindowTicks = 45;
    TickCount perfectRearmTicks = 120;
    TickCount perfectCarryDecayTicks = 30;
};

// Contact and combat (DESIGN.md 4.3). Tackling is costed in time rather than
// fouls — there are none — so the frame counts here are the whole risk/reward
// balance of committing to a challenge.
struct CombatTuning {
    // Lunge: quick, short reach, cheap to whiff.
    TickCount lungeWindupTicks = 6;
    TickCount lungeActiveTicks = 8;
    TickCount lungeRecoverTicks = 10;
    float lungeSpeed = 11.0f;
    float lungeReach = 1.15f;

    // Slide: longer reach and steals cleanly, but a whiff leaves you on the
    // floor for a long time.
    TickCount slideWindupTicks = 3;
    TickCount slideActiveTicks = 14;
    TickCount slideRecoverTicks = 30;
    float slideSpeed = 14.5f;
    float slideReach = 1.6f;

    // A challenge is "hard" when the tackler's power sufficiently outweighs the
    // victim's defense, or when the victim was charging a shot — interrupting a
    // charge is meant to be brutal, since charging is the risk half of the
    // charge/reward loop.
    float hardHitPowerRatio = 1.25f;
    TickCount softStunTicks = 22;
    TickCount knockdownTicks = 50;
    TickCount fenceSlamStunTicks = 90;
    TickCount getUpTicks = 15;
    TickCount getUpIFrames = 30;

    // Knockback is an explicit displacement curve, not an impulse: characters
    // are kinematic, so this is fed through the controller and therefore
    // collides with the fence like anything else.
    float knockbackSoftSpeed = 4.0f;
    float knockbackHardSpeed = 9.0f;
    TickCount knockbackTicks = 14;
    // Knockback still carrying this much speed when the controller is blocked is
    // a fence slam rather than a shove into a wall.
    float fenceSlamSpeedThreshold = 4.5f;

    // Hitstop is sim-side because it changes gameplay timing, so it has to be
    // deterministic (DESIGN.md 4.3.4).
    TickCount hitstopSoftTicks = 3;
    TickCount hitstopHardTicks = 6;

    // How hard the ball pops out of a dispossessed carrier. A slide steals it
    // outright instead.
    float looseBallPopSpeed = 5.5f;
    float looseBallPopLift = 2.5f;

    // Tackling someone who is not carrying awards the opposing team an item —
    // the original's substitute for a referee, and what stops off-ball tackling
    // being free (DESIGN.md 4.3.1).
    bool awardItemOnOffBallTackle = true;
    // Whether that also applies while the ball is loose. Taken literally it
    // does, but two players legitimately contesting a free ball is a different
    // situation from hacking down someone off the play. Open playtest question.
    bool awardItemWhenBallLoose = false;
};

// The rules layer (DESIGN.md 4.7). A flat FSM above the simulation systems that
// gates them — during a celebration, character states are forced and input is
// ignored.
struct RulesTuning {
    // Two halves and golden-goal overtime (DESIGN.md assumption 3).
    TickCount halfLengthTicks = 60 * 180;   // 3:00
    TickCount kickoffCountdownTicks = 100;  // 3-2-1 gate
    // Fixed rather than derived from the celebration animation, so pacing is a
    // tuning decision rather than an art decision.
    TickCount goalCelebrationTicks = 200;
    TickCount halfTimeTicks = 120;
    TickCount matchIntroTicks = 90;

    // Goal dimensions deliberately live in ArenaDesc, not here: collision, goal
    // detection and rendering must all agree, and two sources of truth for the
    // same geometry is how a goal ends up drawn where it cannot be scored.
};

struct TuningTables {
    MovementTuning movement;
    BallTuning ball;
    CombatTuning combat;
    RulesTuning rules;
};

// Loads and watches tuning/*.lua. One instance is owned by the host; the
// simulation reads the tables through a const reference.
class TuningStore {
public:
    TuningStore();
    ~TuningStore();

    TuningStore(const TuningStore&) = delete;
    TuningStore& operator=(const TuningStore&) = delete;

    // Reads every table from `directory`. Returns false and keeps the previous
    // values if a file is missing or malformed — a syntax error while iterating
    // must not wipe a session's tuning or crash the game.
    bool loadAll(const std::string& directory);

    // Re-reads files whose modification time changed. Cheap enough to call every
    // frame; returns true if anything was reloaded.
    bool pollForChanges();

    const TuningTables& tables() const { return tables_; }

    // Fires after a successful reload so systems can recompute derived values.
    void onReload(std::function<void()> callback) { callbacks_.push_back(std::move(callback)); }

    const std::string& lastError() const { return lastError_; }
    int reloadCount() const { return reloadCount_; }

    // Hash over the loaded values. Phase 8's parity handshake compares this
    // between peers, since mismatched tuning desyncs a session.
    std::uint64_t contentHash() const;

private:
    struct WatchedFile {
        std::string path;
        std::int64_t lastWriteTime = 0;
    };

    bool loadFile(const std::string& path);

    TuningTables tables_;
    std::vector<WatchedFile> watched_;
    std::vector<std::function<void()>> callbacks_;
    std::string directory_;
    std::string lastError_;
    int reloadCount_ = 0;
};

}  // namespace fb
