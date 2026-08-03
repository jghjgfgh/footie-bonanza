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
#include <utility>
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
    // Cutting out a pass is its own case, and it needs its own number. This was
    // once trapSpeedThreshold, which is 18 — exactly the speed a pass leaves at,
    // so the "too fast to control" test was true for every pass ever played and
    // an interception was arithmetically impossible. Across a hundred and forty
    // AI matches, OnPassIntercepted fired zero times. Harder than receiving a
    // ball you were expecting (which gets twice the trap figure), easier than
    // never.
    float interceptSpeedThreshold = 26.0f;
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
    // Two challenges that do different jobs, chosen by which button you press
    // rather than by stats or by whether you happened to be sprinting.
    //
    // Heavy: always a knockdown, and the ball spills into a scramble rather than
    // arriving at your feet. Short reach and a long recovery, so it is the
    // committed read — including the answer to a charging captain.
    TickCount heavyWindupTicks = 8;
    TickCount heavyActiveTicks = 8;
    TickCount heavyRecoverTicks = 22;
    // A dodge-speed burst up front rather than a constant shove through the whole
    // swing. At 11 m/s spread over the move it covered nearly three metres and
    // still read as a step, because a running player is already doing 6-9; the
    // launch has to be visibly faster than running to read as a lunge at all.
    // The heavy covers the ground the slide used to (about 4.1 m): it travels
    // its whole state, and the swing happens on the move.
    float heavySpeed = 15.4f;
    TickCount heavyLungeTicks = 16;
    float heavyReach = 1.15f;

    // Light slide: takes the ball cleanly if it connects, and only staggers the
    // victim. Longer reach and a faster approach, paid for with the worst whiff
    // in the game — you are on the floor while play carries on.
    TickCount slideWindupTicks = 3;
    TickCount slideActiveTicks = 14;
    TickCount slideRecoverTicks = 30;
    float slideSpeed = 14.5f;
    // How long the slide actually travels. Shorter than the active window on
    // purpose: the burst covers ~2.2 m and then the slide grinds to a stop
    // while the leg is still out — the hit window stays the full active span,
    // the ground covered does not.
    TickCount slideTravelTicks = 9;
    float slideReach = 1.6f;
    // The cost of sprinting with the ball: run it into an opponent and they
    // take it. The steal is keyed to the CARRIER's speed — a defender who
    // simply steps into the sprinting carrier's path wins the ball, no button,
    // no tackle. An earlier version keyed it to the defender's sprint instead,
    // which read as a cheap tackle; the point of the mechanic is that turbo is
    // reckless, not that chasing is armed.
    bool sprintStealEnabled = true;
    float sprintStealRadius = 1.1f;
    // The carrier speed above which contact loses the ball. Between run (about
    // 6 with an ordinary speed stat) and sprint (about 8 carrying), so a
    // carrier who slows to a run can shield through traffic.
    float sprintStealMinSpeed = 7.0f;
    // How much "in the way" the defender must be: the dot of the carrier's
    // travel direction against the direction to the defender. Zero would count
    // a defender exactly alongside; one would demand a head-on collision. The
    // first shipped value (0.25, a 150-degree cone) made sprinting anywhere
    // near traffic a loss, which from the carrier's seat read as the ball
    // being kicked away by the sprint button itself.
    float sprintStealFrontDot = 0.5f;
    TickCount sprintStealStaggerTicks = 12;
    TickCount sprintStealCooldownTicks = 30;

    // A slide that WINS the ball gets up almost at once: the long recovery is
    // the price of missing, and for a while it was charged either way — you
    // took the ball cleanly and then lay on it, which defeats the move.
    TickCount slideRecoverHitTicks = 6;

    // Long enough that a landed challenge is worth making. At 22/50 a knockdown
    // was over in under a second including getting up, which read as a flinch
    // rather than a hit — and a tackle that costs the victim almost nothing makes
    // the whole risk/reward loop pointless.
    TickCount softStunTicks = 50;
    TickCount knockdownTicks = 100;
    TickCount fenceSlamStunTicks = 150;
    TickCount getUpTicks = 22;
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
    // How long after one pickup appears before that team may be granted another.
    // Cadence is a match property, not an item property: it has to stay owned by
    // the engine so that installing an item mod cannot change item pacing.
    TickCount itemSpawnCooldownTicks = 300;
    // How many power-ups one player can carry. The component holds up to four;
    // this is the number a match allows.
    int maxHeldItems = 3;
    // A completed Perfect Pass pays the passing team an item: the second tap of
    // the item economy, added when playtest found the first (off-ball fouls)
    // never opens in human-vs-AI play. Rewarding the game's flagship pass keeps
    // the reward keyed to skill rather than to a timer.
    bool awardItemOnPerfectPass = true;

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

// The goalkeeper (DESIGN.md 4.6). A scripted agent with a save-probability
// model, not a physics contest: the outcome is decided by a single roll at the
// moment of the shot and then played out.
//
// Deciding early is what lets the animation commit fully — a keeper who has
// already "decided" to be beaten dives and misses convincingly, where a
// per-tick physical contest produces flailing. It also makes the outcome
// deterministic and gives items a clean place to interfere (status effects scale
// the roll's inputs before the shot).
struct KeeperTuning {
    float baseSaveChance = 0.72f;
    // Standing reach, and how far a committed dive extends it.
    float reach = 1.6f;
    float diveReach = 3.6f;

    // Shots into the corners are harder than shots at the keeper.
    float cornerPenalty = 0.55f;   // multiplier at full stretch
    // Pace matters: this is the multiplier at shotSpeedReference and it scales
    // inversely with speed.
    float speedReference = 30.0f;
    float speedPenalty = 0.75f;
    float chargePenalty = 0.5f;    // multiplier applied as (1 - charge * this)

    // Finish quality (DESIGN.md 4.5). A first-time strike gives the keeper far
    // less to work with, and one off a Perfect Pass less still.
    float oneTimerPenalty = 0.6f;
    float perfectOneTimerPenalty = 0.25f;

    // Sustained pressure tells. Each save inside the window stacks a penalty, so
    // camping a lead behind a keeper does not work.
    float fatiguePerSave = 0.12f;
    TickCount fatigueWindowTicks = 300;
    float fatigueFloor = 0.45f;    // never worse than this from fatigue alone

    float minSaveChance = 0.02f;
    float maxSaveChance = 0.98f;

    // Positioning: the keeper holds a point on an arc in front of goal, biased
    // toward the ball rather than mirroring it, so shots always have some angle.
    float arcRadius = 3.2f;
    float ballBias = 0.55f;
    float speed = 7.0f;

    // A parry pushes the ball out toward a wing rather than straight back at the
    // shooter, because a rebound to the striker's feet is not a save.
    float parrySpeed = 9.0f;
    float parryWideBias = 0.75f;

    TickCount diveTicks = 24;
    TickCount holdTicks = 90;      // must distribute within this
    TickCount distributeCooldown = 30;

    // Smothering. Get too close with the ball and the keeper flattens you and
    // takes it — the original's answer to walking the ball into the net, and the
    // reason the last few metres are a real decision.
    //
    // The radius is deliberately small. A wide one does not punish getting too
    // close, it denies attacking altogether: at 5.5m the keeper hoovered up every
    // attack and a whole match produced one shot. This has to be a zone you can
    // see and choose to shoot from outside of.
    float smotherRadius = 3.4f;
    // Capped so he is never stranded upfield leaving an open goal.
    float smotherMaxDistance = 7.0f;
    TickCount smotherCooldownTicks = 45;
    float smotherLungeSpeed = 12.0f;
    // A knockdown, not a flinch: this is meant to hurt, so it matches an ordinary
    // hard challenge rather than undercutting it.
    TickCount smotherStunTicks = 100;
    float smotherKnockbackSpeed = 8.0f;
};

// Match camera (DESIGN.md 5.1). Pure feel, so it is hot-reloadable like the
// ball: framing is something you judge by looking at it, not by reasoning.
struct CameraTuning {
    float pitchDegrees = 36.0f;
    float fovY = 45.0f;

    float margin = 1.25f;
    float minDistance = 26.0f;
    float maxDistance = 52.0f;

    // Time to close most of the gap. Position tracks faster than zoom: a camera
    // that lags the ball reads as broken, while a zoom that lags reads as
    // deliberate.
    float positionSmoothing = 0.18f;
    float zoomSmoothing = 0.45f;

    // Seconds of ball velocity to lead by, so a shot does not outrun the frame.
    float lookAhead = 0.35f;

    // Players within this of the ball are kept on screen too. Without it the
    // camera frames only the ball and whoever is on it, and the teammate you
    // want to pass to is off the edge of the screen.
    float includePlayersWithin = 17.0f;

    // How far the look-at may stray from the centre, as a fraction of the
    // arena. Stops the camera drifting off the end of the pitch and showing
    // mostly empty space when play reaches a corner.
    float targetClampX = 0.55f;
    float targetClampZ = 0.35f;
};

// Super Strike (DESIGN.md 4.4). A captain who reaches full charge enters a
// cinematic windup, then a two-click timing meter that decides how good the shot
// is — up to unsavable.
//
// The defence against a super is preventing the charge, not reacting to the
// meter: once the cinematic starts everyone else is frozen. That is why charging
// is slow and vulnerable, and why interrupting a charge is always a hard hit.
struct SuperTuning {
    TickCount windupTicks = 45;      // cinematic before the meter appears
    TickCount meterTimeoutTicks = 150;  // failing to click at all is a Fail

    // The cursor sweeps out and back; each sweep is one click.
    float cursorSpeed = 1.6f;        // full sweeps per second

    // How fast the rest of the world runs during the windup and meter. It used
    // to be a hard freeze; now a defender who was already close can still
    // arrive with the tackle, at a crawl.
    float worldSlowScale = 0.35f;

    // Half-widths around the centre. Perfect is narrow enough to be a real
    // skill test, and these are the game's main accessibility knob.
    float perfectWindow = 0.055f;
    float goodWindow = 0.14f;
    float okWindow = 0.28f;

    // Keeper interaction. Strike quality is continuous (see super_meter.h), so
    // this is a curve rather than a scale per bucket: anything short of perfect
    // leaves the keeper a chance, and that chance shrinks the closer the strike
    // got to perfect on *both* clicks.
    float perfectSaveScale = 0.0f;   // unsavable: the keeper goes in with it
    // Exponent on (1 - quality). Above 1 means near-perfect strikes are nearly
    // unsavable while a scruffy one stays very stoppable.
    float saveScaleCurve = 1.7f;
    // Missing the meter entirely is not a weak shot, it is a gift: the keeper
    // takes it every time. Applied as a final chance, not a multiplier, so it
    // does not depend on where the keeper happened to be standing.
    float botchedSaveChance = 1.0f;

    float shotSpeed = 46.0f;
    TickCount failStunTicks = 30;    // botching the meter leaves you flat

    // Ticks before the same team may attempt another. Zero by default, per the
    // design's open question about all-captain teams: with four super-capable
    // players a cooldown may be the only governor.
    TickCount teamCooldownTicks = 0;
};

// One difficulty level's worth of AI behaviour (DESIGN.md 4.8).
//
// Difficulty changes decision quality only — how eagerly the AI commits, how
// noisy its scoring is, how accurately it aims — and never the rules. A game
// that cheats to be hard stops teaching you anything.
//
// The lowest level exists as much for development as for players: with pressing
// and tackling switched off you can actually practise a Super Strike, which is
// otherwise nearly impossible to reach against a competent defence.
struct AIDifficulty {
    // How hard the nearest, second-nearest and remaining players commit to
    // chasing a loose ball and to pressing a carrier.
    float chaseNearest = 1.35f;
    float chaseSecond = 0.55f;
    float chaseOther = 0.10f;
    float pressNearest = 0.95f;
    float pressSecond = 0.35f;
    float pressOther = 0.10f;

    bool allowTackle = true;
    // Whether AI defenders win the ball from a sprinting carrier by standing in
    // the path. Separate from allowTackle because the lowest level must not
    // take the ball off you by *either* route, or a Super Strike still cannot
    // be rehearsed. Humans are never gated — difficulty describes opponents.
    bool allowSprintSteal = true;
    TickCount tackleCooldownTicks = 75;
    // How readily this level commits a deliberate off-ball hit per decision
    // window, when an opposing non-carrier is close. Fouls fund the victim's
    // team's items, so this is the AI giving powerups away — the way the
    // original's AI did — and the reason items exist in a solo match at all.
    float offBallFoulChance = 0.0f;
    // How long after playing the ball before this player will play it again.
    // Separate from the tackle cooldown since the fix that split them: while the
    // two shared a field, raising one silently throttled shooting and passing
    // too, and the AI's whole rate of play was a side effect of a defensive knob.
    TickCount ballActionCooldownTicks = 45;

    // How readily this level shoots a pass first time instead of taking it down.
    // Reading a ball onto your boot is a skill, so a weak AI mostly does not.
    float oneTimerChance = 0.35f;

    // How readily a captain commits to a full charge, which is what opens a Super
    // Strike. Holding the button for a full second with the ball at your feet is
    // a read — is nobody going to reach me — and reading it is the skill. Without
    // this the answer came out of the *opponent's* difficulty rather than the
    // captain's: against a level that does not press, every captain charged
    // unmolested, and a gentle difficulty answered with nineteen Super Strikes a
    // match.
    float fullChargeChance = 0.8f;

    float utilityNoise = 0.15f;   // random spread on scores: more is worse play
    float aimError = 0.6f;        // metres of pass-lead error
    TickCount reactionDelayTicks = 0;

    // Scales the keeper's smother radius, so a gentle difficulty does not have a
    // keeper who flattens you the moment you approach.
    float keeperSmotherScale = 1.0f;
};

// The set of levels, loaded from tuning/difficulty.lua.
//
// Fixed-capacity and trivially copyable so it stays snapshottable like every
// other tuning table; names are inline char arrays for the same reason.
// Feel, as data (DESIGN.md 5.2). Everything here is presentation-side — shake,
// flashes, slow-motion depths, particle counts — so none of it can change a match,
// and all of it is worth iterating on at the same speed as ball feel. It was
// hardcoded in the renderer while every other number in the game was hot-reloadable
// Lua, which is exactly backwards for the numbers you tune by eye.
struct JuiceTuning {
    // Screen shake, as trauma: added on impact, squared when applied, decayed
    // continuously. Squaring is what makes a small knock subtle and a big one
    // violent from the same knob.
    float traumaTackle = 0.35f;
    float traumaKnockdown = 0.25f;
    float traumaFenceSlam = 0.8f;
    float traumaGoal = 1.0f;
    float traumaSave = 0.3f;
    float traumaDecayPerSecond = 1.6f;
    float shakeMaxOffset = 0.55f;   // metres of camera displacement at full trauma

    // Slow motion, in real seconds and depth. Outer loop only.
    float superSlowMoSeconds = 1.1f;
    float superSlowMoScale = 0.25f;
    float perfectShotSlowMoSeconds = 0.45f;
    float perfectShotSlowMoScale = 0.4f;
    float chargedShotSlowMoSeconds = 0.3f;
    float chargedShotSlowMoScale = 0.55f;
    float goalSlowMoSeconds = 0.5f;
    float goalSlowMoScale = 0.45f;

    float goalFlashSeconds = 0.35f;
    float hitstopFlashSeconds = 0.06f;

    // Particles. Counts are per event; a burst is short-lived by design, since a
    // pitch littered with three seconds of debris reads as a bug.
    int dustPerTackle = 14;
    int sparksPerFenceSlam = 26;
    int confettiPerGoal = 90;
    int dustPerSlide = 20;
    float particleGravity = -14.0f;
    float particleDragPerSecond = 1.8f;
    float dustLifeSeconds = 0.5f;
    float sparkLifeSeconds = 0.7f;
    float confettiLifeSeconds = 2.2f;
    int maxParticles = 1200;
};

struct DifficultyTuning {
    static constexpr int kMaxLevels = 6;
    static constexpr int kNameLength = 16;

    int levelCount = 0;
    char names[kMaxLevels][kNameLength]{};
    AIDifficulty levels[kMaxLevels]{};

    const AIDifficulty& level(int index) const {
        static const AIDifficulty fallback{};
        if (levelCount <= 0) return fallback;
        return levels[index < 0 ? 0 : (index >= levelCount ? levelCount - 1 : index)];
    }

    const char* name(int index) const {
        if (levelCount <= 0) return "default";
        return names[index < 0 ? 0 : (index >= levelCount ? levelCount - 1 : index)];
    }
};

struct TuningTables {
    MovementTuning movement;
    JuiceTuning juice;
    BallTuning ball;
    CombatTuning combat;
    RulesTuning rules;
    KeeperTuning keeper;
    CameraTuning camera;
    SuperTuning super;
    DifficultyTuning difficulty;
};

// Loads and watches tuning/*.lua. One instance is owned by the host; the
// simulation reads the tables through a const reference.
// Finds the tuning directory at runtime.
//
// The compile-time path is only the first guess. A build configured from a
// directory that has since moved, a copy of the tree, or a packaged install all
// leave that path pointing at nothing — and the failure is close to invisible,
// because every table has built-in defaults that are deliberately close to the
// shipped values. The one table with no meaningful default is difficulty (an
// empty level list), which is how this surfaced: the HUD sat on "default"
// forever with nothing to say why.
//
// Candidates in order: the compiled-in path, `tuning` beside the current working
// directory, then `tuning` beside the executable and up to three directories
// above it (which covers build/<config>/game/footie in a source tree). A
// candidate counts only if it exists and holds at least one .lua file, so a
// stray empty directory cannot shadow the real one. Returns the compiled path
// when nothing matches, so the caller still reports a sensible location.
std::string resolveTuningDirectory(const std::string& compiledPath,
                                   const std::string& executableDir);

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

    // Where the tables were actually loaded from, for diagnostics.
    const std::string& directory() const { return directory_; }
    int reloadCount() const { return reloadCount_; }

    // Hash over the loaded values. Phase 8's parity handshake compares this
    // between peers, since mismatched tuning desyncs a session.
    std::uint64_t contentHash() const;

    // The same thing itemised, one entry per table, so a refused session can say
    // which file to go and look at rather than quoting the total at somebody.
    // contentHash is built from these, so the two cannot drift apart.
    std::vector<std::pair<std::string, std::uint64_t>> tableHashes() const;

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
