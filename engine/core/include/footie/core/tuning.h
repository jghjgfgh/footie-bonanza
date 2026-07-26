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

struct TuningTables {
    MovementTuning movement;
    BallTuning ball;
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
