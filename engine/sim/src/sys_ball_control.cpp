// The hybrid ball model (DESIGN.md 4.1) and Perfect Passes (DESIGN.md 4.5).
//
// The ball is one entity that changes control mode. Jolt integrates it only
// while it is Free; in every other mode an analytic trajectory or a dribble
// offset owns its position and Jolt's body is dragged along for queries.
//
// Transitions between physical and scripted control always carry velocity
// across (trajectoryVelocity), which is what makes the seam invisible.

#include <algorithm>
#include <vector>

#include <cmath>

#include "footie/core/log.h"
#include "footie/sim/ball_trajectory.h"
#include "footie/sim/combat.h"
#include "footie/core/det_math.h"
#include "footie/sim/systems.h"
#include "footie/sim/world.h"

namespace fb {
namespace {

struct Candidate {
    entt::entity entity{};
    EntityId id = kNoEntity;
    float distance = 0.0f;
};

Vec3 facingOf(const CCharController& controller) {
    return Vec3{detSin(controller.yaw), 0.0f, detCos(controller.yaw)};
}

// Where the ball rides while carried: a fixed offset in front of the carrier.
// The authoritative position is this offset — any visual wobble is cosmetic, so
// possession never depends on the spring settling.
Vec3 dribblePosition(const World& w, const CTransform& carrier,
                     const CCharController& controller, const BallTuning& tuning) {
    const Vec3 forward = facingOf(controller);
    const Vec3 offset =
        carrier.pos + forward * tuning.dribbleDistance + Vec3{0.0f, tuning.radius, 0.0f};

    // Clamped, because the offset alone puts the ball outside the pitch whenever
    // the carrier faces a fence. That was invisible while carried, but a tackle
    // in a corner then handed a dynamic body to physics from *outside* the walls
    // with outward velocity, and the ball left the world for good.
    if (w.arena.contains(offset, -tuning.radius)) return offset;
    return w.arena.clampInside(offset, tuning.radius);
}

void setBallMode(World& w, CBall& ball, BallMode mode) {
    if (ball.mode == mode) return;
    ball.mode = mode;
    if (w.physics && ball.body != kNoBody) {
        // Jolt owns the ball only when it is Free.
        w.physics->setBallSimulated(ball.body, mode == BallMode::Free);
    }
}

// Hands the ball back to physics with an explicit velocity. Always called with
// the trajectory's own derivative so motion is continuous across the handoff.
void releaseToPhysics(World& w, CBall& ball, CTransform& transform, Vec3 position,
                      Vec3 velocity) {
    // Never hand physics a position outside the world. Every route into Free
    // mode goes through here, so this is the one place that has to hold.
    if (!w.arena.contains(position, -w.tuning.ball.radius * 0.5f)) {
        position = w.arena.clampInside(position, w.tuning.ball.radius);
    }
    transform.pos = position;
    setBallMode(w, ball, BallMode::Free);
    ball.intendedReceiver = kNoEntity;
    ball.trajTick = 0;
    if (w.physics && ball.body != kNoBody) {
        w.physics->teleportBody(ball.body, position, velocity);
    }
}

void giveToCarrier(World& w, CBall& ball, EntityId carrier, PossessionReason reason) {
    const EntityId previous = ball.carrier;
    ball.carrier = carrier;
    ball.intendedReceiver = kNoEntity;
    ball.trajTick = 0;
    ball.captureCooldown = w.tuning.ball.possessionCooldownTicks;
    setBallMode(w, ball, BallMode::Carried);

    if (const auto* team = w.registry.try_get<CTeam>(World::fromId(carrier))) {
        ball.lastTouchTeam = team->team;
    }
    ball.lastToucher = carrier;

    w.bus.emit(OnBallTouch{carrier, previous, BallMode::Carried});
    w.bus.emit(OnPossessionChange{carrier, previous, reason});
}

// Picks the teammate to pass to. Shared by humans and (from Phase 4) the AI, so
// both obey identical rules.
//
// This ALWAYS returns a teammate when the passer has one. It used to reject
// anyone outside a 60 degree cone and the caller then kicked the ball into
// space, which from the player's side looked like the pass button randomly
// booting the ball in the direction they were facing. A pass button should pass;
// aim decides who to, not whether.
EntityId resolvePassTarget(World& w, entt::entity passer, Vec3 origin, Vec3 direction,
                           TeamId team) {
    const bool hasAim = lengthSq(direction) > 1e-4f;
    const Vec3 aim = hasAim ? normalized(direction) : Vec3{};

    EntityId best = kNoEntity;
    float bestScore = 0.0f;

    std::vector<Candidate> candidates;
    for (auto [entity, transform, other] : w.registry.view<CTransform, CTeam>().each()) {
        if (entity == passer || other.team != team) continue;
        candidates.push_back(Candidate{entity, World::toId(entity),
                                       distance(origin, transform.pos)});
    }
    // Deterministic order before scoring, so ties resolve identically every run.
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        return a.id < b.id;
    });

    for (const Candidate& candidate : candidates) {
        const auto& transform = w.registry.get<CTransform>(candidate.entity);
        const Vec3 toTarget = transform.pos - origin;
        if (lengthSq(toTarget) < 1e-4f) continue;

        // Alignment is a preference, not a gate. Remapped to 0..1 and squared so
        // the teammate the player is aiming at wins comfortably, while someone
        // behind them is still a legal option rather than no option at all.
        const float alignment = hasAim ? dot(normalized(toTarget), aim) : 0.0f;
        const float aimScore = (alignment + 1.0f) * 0.5f;
        const float distanceScore = 1.0f / (1.0f + candidate.distance * 0.05f);
        const float score = aimScore * aimScore * distanceScore;

        if (score > bestScore) {
            bestScore = score;
            best = candidate.id;
        }
    }
    return best;
}

// A pass or shot is launched here, from the carrier's buffered intent.
void handleCarrierActions(World& w, CBall& ball, CTransform& ballTransform) {
    const entt::entity carrierEntity = World::fromId(ball.carrier);
    if (!w.registry.valid(carrierEntity)) return;

    auto* input = w.registry.try_get<CPlayerInput>(carrierEntity);
    auto* state = w.registry.try_get<CCharState>(carrierEntity);
    auto* controller = w.registry.try_get<CCharController>(carrierEntity);
    const auto* transform = w.registry.try_get<CTransform>(carrierEntity);
    const auto* stats = w.registry.try_get<CStats>(carrierEntity);
    const auto* team = w.registry.try_get<CTeam>(carrierEntity);
    if (!input || !state || !controller || !transform || !stats || !team) return;

    const BallTuning& t = w.tuning.ball;
    const Vec3 origin = dribblePosition(w, *transform, *controller, t);
    const Vec2 stick = input->frame.move;
    const Vec3 aimDir =
        lengthSq(stick) > 0.01f ? stickToWorld(stick) : facingOf(*controller);

    auto* charge = w.registry.try_get<CChargeMeter>(carrierEntity);

    const bool wantsPass = input->buffer.hasBufferedPress(Button::Pass);
    const bool wantsLob = input->buffer.hasBufferedPress(Button::Lob);

    // The attacking goal. Team 0 attacks +x.
    const float goalX = (team->team == 0) ? w.arena.halfExtents.x : -w.arena.halfExtents.x;

    if (wantsPass || wantsLob) {
        input->buffer.consume(wantsPass ? Button::Pass : Button::Lob);

        const EntityId target = resolvePassTarget(w, carrierEntity, origin, aimDir, team->team);

        // resolvePassTarget only fails when the passer has no teammates at all
        // (a test scene, or the last player standing). Nudge it a short way
        // rather than hoofing it downfield.
        Vec3 targetPos = origin + normalized(aimDir) * 4.0f;
        if (target != kNoEntity) {
            targetPos = w.registry.get<CTransform>(World::fromId(target)).pos;
        }

        // A Perfect Pass is one played to a teammate whose window is open
        // (DESIGN.md 4.5): faster, and harder to intercept.
        bool perfect = false;
        if (target != kNoEntity) {
            if (const auto* window = w.registry.try_get<CPerfectWindow>(World::fromId(target))) {
                perfect = window->active && w.tick <= window->expiresTick;
            }
        }

        const float speed = (t.passSpeed + stats->power * t.passSpeedPerPower) *
                            (perfect ? t.perfectPassSpeedScale : 1.0f);

        ball.trajectory = wantsLob
                              ? solveLob(origin, targetPos, t.lobApexHeight, t.lobFlightSeconds,
                                         t.radius)
                              : solveGroundPass(origin, targetPos, speed, t.radius);
        ball.trajTick = 0;
        ball.intendedReceiver = target;
        ball.perfect = perfect;
        {
            const auto* passerHuman = w.registry.try_get<CHumanControlled>(carrierEntity);
            ball.perfectByHuman = perfect && passerHuman && !passerHuman->aiDriven;
        }
        ball.perfectDecay = 0;
        ball.carrier = kNoEntity;
        ball.lastToucher = World::toId(carrierEntity);
        ball.lastTouchTeam = team->team;
        ball.captureCooldown = t.possessionCooldownTicks;
        setBallMode(w, ball, BallMode::PassInFlight);
        ballTransform.pos = origin;

        state->state = wantsLob ? CharState::Lob : CharState::Pass;
        state->ticksInState = 0;

        w.bus.emit(OnPass{World::toId(carrierEntity), target,
                          wantsLob ? PassKind::Lob : PassKind::Ground, targetPos, perfect});
        if (perfect) {
            w.bus.emit(OnPerfectPass{World::toId(carrierEntity), target});
        }
        return;
    }

    // Shooting fires on release, which sysCharState flags for exactly one tick.
    // A tap is a release with near-zero charge, so there is no separate path.
    if (charge && charge->releasedThisTick) {
        charge->releasedThisTick = false;
        const float chargeAmount = charge->releasedCharge;
        const bool lofted = charge->releasedLofted;
        const bool isSuper = charge->releasedSuper;
        const SuperMeterResult superResult = charge->superResult;
        const float superQuality = charge->superQuality;
        charge->releasedSuper = false;
        charge->superQuality = 0.0f;

        float speed = lerpf(t.shotSpeedMin, t.shotSpeedMax, chargeAmount) +
                      stats->power * t.shotSpeedPerPower;
        if (isSuper) speed = w.tuning.super.shotSpeed;

        // A botched meter fizzles: a weak shot, and the shooter left flat. The
        // punishment is what makes the meter a real decision rather than a
        // formality (DESIGN.md 4.4). Decided here, before the trajectory is
        // solved — reducing the speed afterwards changed nothing at all.
        const bool botched = isSuper && superResult == SuperMeterResult::Fail;
        if (botched) speed = t.shotSpeedMin * 0.6f;

        // Releasing inside the sweet spot rewards timing over simply holding
        // (DESIGN.md 4.4).
        const bool sweet =
            chargeAmount >= t.chargeSweetSpotLow && chargeAmount <= t.chargeSweetSpotHigh;
        if (sweet) speed *= t.chargeSweetSpotBonus;

        const Vec3 goalCentre{goalX, 1.0f, 0.0f};
        Vec3 aimPos = goalCentre;
        if (lengthSq(stick) > 0.01f) {
            // Bias toward where the player is aiming, without letting them
            // shoot backwards into their own half.
            // Nudge the aim across the goal mouth with horizontal stick.
            aimPos = goalCentre + Vec3{0.0f, 0.0f, stickToWorld(stick).x * 3.0f};
        }

        // The only difference between the two shot buttons: a chip arcs over
        // the keeper, a normal shot is driven along the ground. Trajectory shape
        // and ball mode are independent, so a lofted shot is simply a Lob curve
        // in ShotInFlight.
        if (lofted) {
            const float apex = t.lobApexHeight * (1.0f + chargeAmount * 0.5f);
            const float flight = t.lobFlightSeconds * (1.0f - chargeAmount * 0.25f);
            ball.trajectory = solveLob(origin, Vec3{aimPos.x, 0.0f, aimPos.z}, apex, flight,
                                       t.radius);
        } else {
            ball.trajectory = solveShot(origin, aimPos, speed, 0.0f, t.radius);
        }
        ball.trajTick = 0;
        ball.intendedReceiver = kNoEntity;
        ball.carrier = kNoEntity;
        ball.lastToucher = World::toId(carrierEntity);
        ball.lastTouchTeam = team->team;
        ball.captureCooldown = t.possessionCooldownTicks;
        setBallMode(w, ball, BallMode::ShotInFlight);
        ballTransform.pos = origin;

        state->state = lofted ? CharState::Lob : CharState::Shoot;
        state->ticksInState = 0;

        if (botched) applyStun(w, carrierEntity, StunKind::Soft, w.tuning.super.failStunTicks);

        const ShotKind kind = isSuper ? ShotKind::Super
                              : chargeAmount > 0.15f ? ShotKind::Charged
                                                     : ShotKind::Normal;
        ball.shotKind = kind;
        ball.shotCharge = chargeAmount;
        ball.shotWasPerfect = ball.perfect;
        ball.shotSuperResult = isSuper ? superResult : SuperMeterResult::Fail;
        ball.shotSuperQuality = isSuper ? superQuality : 0.0f;
        w.bus.emit(OnChargeRelease{World::toId(carrierEntity), chargeAmount});
        w.bus.emit(OnShot{World::toId(carrierEntity), kind, chargeAmount, aimPos, ball.perfect});

        ball.perfect = false;
        ball.perfectByHuman = false;
    }
}

// One-timers (DESIGN.md 4.5): striking a pass first time, never trapping it.
//
// A receiver declares intent by pressing a shot button while the ball is on its
// way. That arms the strike, and an armed receiver is skipped by capture — the
// ball is never taken down and then kicked, which is what made a first-time
// shot feel like two separate actions.
//
// The four pass/shot combinations differ only in when the ball becomes playable
// for the shot asked for, so any delay is the ball falling rather than an
// animation:
//
//   lob pass  -> chip   struck high, almost immediately
//   ground    -> drive  struck low, immediately
//   ground    -> chip   scooped off the deck
//   lob pass  -> drive  waits for the ball to drop to boot height
void updateOneTimerArming(World& w, CBall& ball) {
    if (ball.mode != BallMode::PassInFlight || ball.intendedReceiver == kNoEntity) {
        ball.oneTimerArmedBy = kNoEntity;
        return;
    }
    if (ball.oneTimerArmedBy != kNoEntity) return;  // already committed

    const entt::entity receiver = World::fromId(ball.intendedReceiver);
    auto* input = w.registry.try_get<CPlayerInput>(receiver);
    if (!input) return;

    // A press, never a hold: holding a shot button through a pass must not
    // silently commit the receiver to shooting. The lofted option wins a tie,
    // being the more specific intent.
    if (input->buffer.hasBufferedPress(Button::LobShot)) {
        input->buffer.consume(Button::LobShot);
        ball.oneTimerArmedBy = ball.intendedReceiver;
        ball.oneTimerLofted = true;
    } else if (input->buffer.hasBufferedPress(Button::Shoot)) {
        input->buffer.consume(Button::Shoot);
        ball.oneTimerArmedBy = ball.intendedReceiver;
        ball.oneTimerLofted = false;
    }
}

// Fires the strike. `lofted` picks the outgoing trajectory; `airborne` says
// whether it was taken out of the air, which only affects how clean the contact
// is.
void strikeOneTimer(World& w, CBall& ball, CTransform& ballTransform, entt::entity shooter,
                    bool lofted, bool airborne) {
    const BallTuning& t = w.tuning.ball;
    auto* state = w.registry.try_get<CCharState>(shooter);
    const auto* stats = w.registry.try_get<CStats>(shooter);
    const auto* team = w.registry.try_get<CTeam>(shooter);
    const auto* input = w.registry.try_get<CPlayerInput>(shooter);
    if (!state || !stats || !team) return;

    // Power comes from the pass being redirected plus the striker, never from a
    // charge — there is no time to charge a first-time shot. Technique costs a
    // little: a flat drive out of the air, or a scoop off the ground, is less
    // clean than meeting the ball as it already travels.
    const float incoming = length(trajectoryVelocity(ball.trajectory, ball.trajTick));
    float speed = std::max(t.shotSpeedMin, incoming * 0.85f) + stats->power * t.shotSpeedPerPower;
    if (airborne && !lofted) speed *= t.oneTimerVolleyPowerScale;
    if (!airborne && lofted) speed *= t.oneTimerScoopPowerScale;
    if (ball.perfect) speed *= t.perfectPassSpeedScale;

    const float goalX = (team->team == 0) ? w.arena.halfExtents.x : -w.arena.halfExtents.x;
    const Vec2 stick = input ? input->frame.move : Vec2{};
    Vec3 aimPos{goalX, lofted ? 0.0f : 1.0f, 0.0f};
    if (lengthSq(stick) > 0.01f) aimPos.z += stickToWorld(stick).x * 3.0f;

    const Vec3 origin = ballTransform.pos;
    const bool wasPerfect = ball.perfect;
    const bool wasPerfectByHuman = ball.perfectByHuman;
    const EntityId passer = ball.lastToucher;

    if (lofted) {
        ball.trajectory = solveLob(origin, Vec3{aimPos.x, 0.0f, aimPos.z}, t.lobApexHeight,
                                   t.lobFlightSeconds, t.radius);
    } else {
        ball.trajectory = solveShot(origin, aimPos, speed, 0.0f, t.radius);
    }
    ball.trajTick = 0;
    ball.intendedReceiver = kNoEntity;
    ball.oneTimerArmedBy = kNoEntity;
    ball.carrier = kNoEntity;
    ball.lastToucher = World::toId(shooter);
    ball.lastTouchTeam = team->team;
    ball.captureCooldown = t.possessionCooldownTicks;
    ball.perfect = false;
    ball.perfectByHuman = false;
    setBallMode(w, ball, BallMode::ShotInFlight);

    state->state = lofted ? CharState::Lob : CharState::Shoot;
    state->ticksInState = 0;
    ball.shotKind = ShotKind::OneTimer;
    ball.shotCharge = 0.0f;
    ball.shotWasPerfect = wasPerfect;

    // The pass reached its man, even though he never controlled it.
    if (passer != kNoEntity && passer != World::toId(shooter)) {
        w.bus.emit(OnPassComplete{passer, World::toId(shooter), true});
        if (wasPerfect && wasPerfectByHuman && w.tuning.rules.awardItemOnPerfectPass) {
            w.awardItem(team->team);
        }
    }
    w.bus.emit(OnBallTouch{World::toId(shooter), passer, BallMode::ShotInFlight});
    w.bus.emit(OnShot{World::toId(shooter), ShotKind::OneTimer, 0.0f, aimPos, wasPerfect});
}

// Returns true if a strike was fired this tick.
bool tryOneTimer(World& w, CBall& ball, CTransform& ballTransform) {
    const BallTuning& t = w.tuning.ball;

    // An armed receiver, waiting for the ball to become playable.
    if (ball.mode == BallMode::PassInFlight && ball.oneTimerArmedBy != kNoEntity) {
        const entt::entity shooter = World::fromId(ball.oneTimerArmedBy);
        const auto* transform = w.registry.try_get<CTransform>(shooter);
        if (!transform) {
            ball.oneTimerArmedBy = kNoEntity;
            return false;
        }

        const Vec3 toBall = ballTransform.pos - transform->pos;
        const float reach = length(Vec3{toBall.x, 0.0f, toBall.z});
        const float height = ballTransform.pos.y;

        // Going up for the ball covers more ground than poking at it along the
        // floor, so an aerial strike connects earlier in the flight — the
        // striker meets a lob on its way down rather than waiting for it to
        // arrive.
        const float maxReach = ball.oneTimerLofted ? t.captureRadius * t.oneTimerLoftedReachScale
                                                   : t.captureRadius;
        if (reach > maxReach || height > t.oneTimerReachHeight) return false;
        // A flat drive needs the ball near boot height. This is the whole of the
        // "lob into a ground shot takes a moment": the player is waiting for the
        // ball to come down, not for a trap to finish.
        if (!ball.oneTimerLofted && height > t.oneTimerFlatMaxHeight) return false;

        const bool airborne = height > t.radius * 3.0f;
        strikeOneTimer(w, ball, ballTransform, shooter, ball.oneTimerLofted, airborne);
        return true;
    }

    // Late press: the ball was already taken down, so this is a quick shot out
    // of the trap rather than a true first-timer. Still no charge.
    if (ball.mode == BallMode::Carried) {
        const entt::entity carrier = World::fromId(ball.carrier);
        const auto* state = w.registry.try_get<CCharState>(carrier);
        const auto* possession = w.registry.try_get<CPossession>(carrier);
        auto* input = w.registry.try_get<CPlayerInput>(carrier);
        if (!state || !possession || !input) return false;
        // Only a player who has just received a pass. Trapping a loose ball and
        // pressing shoot must start a charge instead.
        if (!possession->trappedFromPass || state->state != CharState::Trapping ||
            state->ticksInState > t.oneTimerTrapWindow) {
            return false;
        }

        bool lofted = false;
        if (input->buffer.hasBufferedPress(Button::LobShot)) {
            input->buffer.consume(Button::LobShot);
            lofted = true;
        } else if (input->buffer.hasBufferedPress(Button::Shoot)) {
            input->buffer.consume(Button::Shoot);
        } else {
            return false;
        }

        strikeOneTimer(w, ball, ballTransform, carrier, lofted, /*airborne=*/false);
        return true;
    }

    return false;
}

// Magnetized capture (DESIGN.md 4.1): a loose or in-flight ball is claimed by
// the nearest eligible player who is facing it and not closing too fast.
void tryCapture(World& w, CBall& ball, const CTransform& ballTransform, Vec3 ballVelocity) {
    if (ball.captureCooldown > 0) return;

    const BallTuning& t = w.tuning.ball;
    const float cosCone = detCos(t.captureConeDegrees * 0.5f * (kPi / 180.0f));

    std::vector<Candidate> claimants;
    for (auto [entity, transform, controller, state] :
         w.registry.view<CTransform, CCharController, CCharState>().each()) {
        // A player cannot re-trap a ball they only just released.
        if (World::toId(entity) == ball.lastToucher && ball.captureCooldown > 0) continue;

        // An armed receiver is going to kick this, not receive it. Without this
        // the trap wins the race and the strike becomes trap-then-kick, which is
        // exactly the delay a first-time shot exists to avoid.
        if (ball.oneTimerArmedBy == World::toId(entity)) continue;

        // The player a pass was aimed at is expecting it and turns to receive.
        // Everyone else is contesting a loose ball and has to be facing it.
        // Without this distinction a pass to a teammate who happens to be
        // facing away is uncatchable, which makes passing unreliable in exactly
        // the situations it matters (DESIGN.md 4.1).
        const bool isIntendedReceiver =
            ball.mode == BallMode::PassInFlight && ball.intendedReceiver == World::toId(entity);

        const Vec3 toBall = ballTransform.pos - transform.pos;
        const float dist = length(Vec3{toBall.x, 0.0f, toBall.z});
        if (dist > t.captureRadius) continue;
        // A ball over head height cannot be trapped underfoot.
        if (ballTransform.pos.y > 2.0f) continue;

        if (!isIntendedReceiver && dist > 0.01f) {
            const float alignment = dot(normalized(Vec3{toBall.x, 0.0f, toBall.z}),
                                        facingOf(controller));
            if (alignment < cosCone) continue;
        }

        // Too fast to control: a rocket cannot be casually trapped. An expected
        // pass is easier to take down than one you are lunging at.
        if (ball.mode == BallMode::PassInFlight && !isIntendedReceiver) {
            // Cutting out a pass is judged on the ball alone, not on the closing
            // speed. Defending *is* running at the ball, and relative speed
            // punishes exactly that: a defender sprinting into the lane added his
            // own pace to the ball's and failed a test that the same defender
            // standing still would have passed.
            //
            // Which leaves the ball's own speed as the thing that decides it, and
            // that is the tier the passing model already describes — an ordinary
            // pass can be read and cut out, a Perfect Pass is struck too hard to
            // (DESIGN.md 4.5).
            if (length(ballVelocity) > t.interceptSpeedThreshold) continue;
        } else {
            const Vec3 relative = ballVelocity - controller.velocity;
            const float threshold =
                isIntendedReceiver ? t.trapSpeedThreshold * 2.0f : t.trapSpeedThreshold;
            if (length(relative) > threshold) continue;
        }

        claimants.push_back(Candidate{entity, World::toId(entity), dist});
    }

    if (claimants.empty()) return;

    // Nearest wins; entity id breaks exact ties so the outcome is deterministic
    // rather than dependent on iteration order (DESIGN.md 3.5 rule 3).
    std::sort(claimants.begin(), claimants.end(), [](const Candidate& a, const Candidate& b) {
        if (a.distance != b.distance) return a.distance < b.distance;
        return a.id < b.id;
    });

    const Candidate& winner = claimants.front();
    // Both of these have to be answered before the ball changes hands, because
    // giving it to the winner sets the mode to Carried. Reading ball.mode after
    // that is how OnPassIntercepted came to be unreachable: the branch that emits
    // it asked whether a pass was in flight, one line after the pass had stopped
    // being in flight, so the answer was always no.
    const bool wasPassInFlight = ball.mode == BallMode::PassInFlight;
    const bool wasIntendedReceiver = wasPassInFlight && ball.intendedReceiver == winner.id;

    if (auto* state = w.registry.try_get<CCharState>(winner.entity)) {
        state->state = CharState::Trapping;
        state->ticksInState = 0;
    }
    if (auto* possession = w.registry.try_get<CPossession>(winner.entity)) {
        possession->trapTicksRemaining = t.trappingTicks;
        possession->trappedFromPass = wasIntendedReceiver;
    }

    // Taking a pass off somebody is a steal, not a loose ball landing at your
    // feet, and the possession log should say which it was.
    const PossessionReason reason = wasIntendedReceiver ? PossessionReason::Trap
                                    : wasPassInFlight   ? PossessionReason::Steal
                                                        : PossessionReason::Loose;
    const EntityId passer = ball.lastToucher;
    const bool wasPerfectFlight = ball.perfect;   // giveToCarrier starts the carry decay
    const bool byHuman = ball.perfectByHuman;
    giveToCarrier(w, ball, winner.id, reason);

    if (wasIntendedReceiver) {
        w.bus.emit(OnPassComplete{passer, winner.id, false});
        // A completed Perfect Pass pays an item (rules.lua) — when a human
        // played it, which the ball itself remembers: by landing, auto-switch
        // has already handed the passer's control to the receiver, so asking
        // the passer entity "are you human" here says no for every human pass.
        // The AI threads windows all match long, and paying its routine
        // passing buried the pitch in pickups (34 a match, measured); the
        // award is for the player's read, the same line allow_sprint_steal
        // draws. AI opponents fund items by fouling instead.
        if (wasPerfectFlight && byHuman && w.tuning.rules.awardItemOnPerfectPass) {
            if (const auto* winnerTeam = w.registry.try_get<CTeam>(World::fromId(winner.id))) {
                w.awardItem(winnerTeam->team);
            }
        }
    } else if (wasPassInFlight) {
        w.bus.emit(OnPassIntercepted{passer, winner.id});
    }
}

// Perfect-pass windows (DESIGN.md 4.5). A teammate near the opponent's goal
// with space becomes eligible to receive; the event drives the voice call and
// the over-head indicator.
void updatePerfectWindows(World& w, const CBall& ball) {
    if (ball.mode != BallMode::Carried) return;
    const BallTuning& t = w.tuning.ball;

    const auto* carrierTeam = w.registry.try_get<CTeam>(World::fromId(ball.carrier));
    if (!carrierTeam) return;

    const float goalX =
        (carrierTeam->team == 0) ? w.arena.halfExtents.x : -w.arena.halfExtents.x;

    for (auto [entity, transform, team, window] :
         w.registry.view<CTransform, CTeam, CPerfectWindow>().each()) {
        if (team.team != carrierTeam->team) continue;
        if (World::toId(entity) == ball.carrier) continue;

        if (window.active && w.tick > window.expiresTick) {
            window.active = false;
            window.rearmTick = w.tick + t.perfectRearmTicks;
        }
        if (window.active || w.tick < window.rearmTick) continue;

        // Inside the attacking third, wide of centre — the goal-box corners the
        // original game taught players to occupy.
        const float distanceToGoal = std::abs(goalX - transform.pos.x);
        const bool inAttackingZone = distanceToGoal < w.arena.halfExtents.x * 0.45f;
        const bool wideEnough = std::abs(transform.pos.z) > 2.0f;
        if (!inAttackingZone || !wideEnough) continue;

        window.active = true;
        window.expiresTick = w.tick + t.perfectWindowTicks;
        w.bus.emit(OnPerfectPassWindow{World::toId(entity), window.expiresTick});
    }
}

}  // namespace

// Which goal a team attacks. Team 0 attacks +x.
float attackingGoalX(const World& w, TeamId team) {
    return (team == 0) ? w.arena.halfExtents.x : -w.arena.halfExtents.x;
}

// Did the ball cross a goal line this tick?
//
// Tested as a line crossing between the previous and current position rather
// than by containment: a hard shot covers half a metre per tick and would
// otherwise pass through the goal mouth entirely between two samples.
//
// This lives here, in the post-physics step, rather than in the rules layer.
// The rules layer runs at step 2, before the ball's transform has been read back
// out of Jolt, so it would always be comparing a position against itself and
// could never see a crossing at all.
bool checkGoalCrossing(World& w, TeamId& scoringTeam) {
    if (!w.registry.valid(w.ball)) return false;
    const auto& transform = w.registry.get<CTransform>(w.ball);
    const ArenaDesc& arena = w.arena;

    const Vec3 from = w.ballPreviousPos;
    const Vec3 to = transform.pos;

    for (const TeamId team : {TeamId{0}, TeamId{1}}) {
        // Team 0 attacks +x, so a goal for team 0 is at +halfX.
        const float lineX = attackingGoalX(w, team);
        const float sign = (team == 0) ? 1.0f : -1.0f;

        const float fromBeyond = (from.x - lineX) * sign;
        const float toBeyond = (to.x - lineX) * sign;
        if (fromBeyond >= 0.0f || toBeyond < 0.0f) continue;  // did not cross this tick

        // Interpolate to the crossing point and test the mouth there.
        const float span = toBeyond - fromBeyond;
        const float fraction = span != 0.0f ? (-fromBeyond) / span : 0.0f;
        const Vec3 at = lerp(from, to, clampf(fraction, 0.0f, 1.0f));

        if (std::abs(at.z) > arena.goalHalfWidth) continue;
        if (at.y > arena.goalHeight) continue;

        scoringTeam = team;
        return true;
    }
    return false;
}


// Post-physics safety net (tick step 9).
//
// The causes of a ball escaping are fixed above, but losing the ball is
// unrecoverable — the match simply cannot continue — so it is worth a cheap
// guard that puts it back and says so, rather than trusting that no future
// change reintroduces the problem.
void sysBallTransitions(World& w) {
    if (!w.registry.valid(w.ball)) return;
    auto* ball = w.registry.try_get<CBall>(w.ball);
    auto* transform = w.registry.try_get<CTransform>(w.ball);
    if (!ball || !transform) return;

    if (ball->mode == BallMode::Free && w.physics && ball->body != kNoBody) {
        transform->pos = w.physics->bodyPosition(ball->body);
    }

    // Goal detection, now that the ball has actually moved this tick. A ball
    // in the keeper's hands is out of play: the carried ball rides in front of
    // the carrier, so a keeper who caught a shot and then turned to face their
    // own net was carrying it over the line — an own goal for doing the job.
    bool keeperHolds = false;
    if (ball->mode == BallMode::Carried) {
        const entt::entity carrier = World::fromId(ball->carrier);
        keeperHolds = w.registry.valid(carrier) && w.registry.all_of<CKeeper>(carrier);
    }
    if (w.match.isLive() && !keeperHolds) {
        TeamId scoringTeam = kTeamNone;
        if (checkGoalCrossing(w, scoringTeam)) {
            const float speed = w.physics && ball->body != kNoBody
                                    ? length(w.physics->bodyVelocity(ball->body))
                                    : 0.0f;
            w.bus.emit(OnGoal{scoringTeam, ball->lastToucher, kNoEntity, ShotKind::Normal,
                              speed});
        }
    }

    const float radius = w.tuning.ball.radius;
    const bool lost = !w.arena.contains(transform->pos, radius * 2.0f) ||
                      !std::isfinite(transform->pos.x) || !std::isfinite(transform->pos.y) ||
                      !std::isfinite(transform->pos.z);
    if (!lost) return;

    const Vec3 recovered = w.arena.clampInside(
        std::isfinite(transform->pos.x) ? transform->pos : Vec3{}, radius);
    logWarn("ball escaped the arena at ({:.2f}, {:.2f}, {:.2f}); recovering to "
            "({:.2f}, {:.2f}, {:.2f})",
            transform->pos.x, transform->pos.y, transform->pos.z, recovered.x, recovered.y,
            recovered.z);

    transform->pos = recovered;
    ball->carrier = kNoEntity;
    ball->intendedReceiver = kNoEntity;
    ball->oneTimerArmedBy = kNoEntity;
    ball->trajTick = 0;
    setBallMode(w, *ball, BallMode::Free);
    if (w.physics && ball->body != kNoBody) {
        w.physics->teleportBody(ball->body, recovered, Vec3{});
    }
}

void sysBallControl(World& w) {
    if (!w.registry.valid(w.ball)) return;

    auto* ball = w.registry.try_get<CBall>(w.ball);
    auto* transform = w.registry.try_get<CTransform>(w.ball);
    if (!ball || !transform) return;

    const BallTuning& t = w.tuning.ball;
    if (ball->captureCooldown > 0) --ball->captureCooldown;

    // Arming first, then the strike: a receiver can commit at any point during
    // the flight, and the strike lands on the first tick the ball is playable
    // for the shot they asked for.
    updateOneTimerArming(w, *ball);
    if (tryOneTimer(w, *ball, *transform)) return;

    switch (ball->mode) {
        case BallMode::Carried: {
            const entt::entity carrier = World::fromId(ball->carrier);
            if (!w.registry.valid(carrier)) {
                // Carrier vanished: drop the ball rather than leaving it
                // attached to nothing.
                releaseToPhysics(w, *ball, *transform, transform->pos, Vec3{});
                break;
            }
            const auto& carrierTransform = w.registry.get<CTransform>(carrier);
            const auto& controller = w.registry.get<CCharController>(carrier);
            transform->pos = dribblePosition(w, carrierTransform, controller, t);

            // A Perfect Pass that is trapped rather than first-timed loses its
            // status after a moment, so the bonus rewards the quick finish.
            if (ball->perfect && ++ball->perfectDecay >= t.perfectCarryDecayTicks) {
                ball->perfect = false;
                ball->perfectByHuman = false;
            }

            handleCarrierActions(w, *ball, *transform);
            break;
        }

        case BallMode::PassInFlight:
        case BallMode::ShotInFlight: {
            ++ball->trajTick;
            const Vec3 previous = transform->pos;
            const Vec3 next = evaluateTrajectory(ball->trajectory, ball->trajTick);

            // Sweep between ticks rather than testing the endpoint: a hard shot
            // covers half a metre per tick and would otherwise pass through a
            // defender standing in its path.
            if (w.physics) {
                // Two adjustments, both about not mistaking the pitch for an
                // obstacle:
                //
                // The sweep radius carries a small skin margin. A ground pass
                // travels at exactly ball-radius height, so a full-radius sphere
                // is in permanent grazing contact with the floor and every pass
                // would "deflect" on its first tick.
                //
                // Upward-facing hits are then ignored outright. The trajectory
                // owns the ball's vertical motion for the whole flight, so the
                // floor is never something a pass or shot can bounce off — only
                // walls and bodies are.
                const ShapeCastHit hit =
                    w.physics->sweepSphere(previous, next, t.radius * 0.9f, ball->body);
                if (hit.hit && hit.normal.y < 0.7f) {
                    // Reflect off geometry and hand control back to Jolt with
                    // the trajectory's own velocity, damped.
                    const Vec3 incoming = trajectoryVelocity(ball->trajectory, ball->trajTick);
                    const Vec3 reflected =
                        incoming - hit.normal * (2.0f * dot(incoming, hit.normal));
                    releaseToPhysics(w, *ball, *transform, hit.position, reflected * 0.6f);
                    break;
                }
            }

            transform->pos = next;
            if (w.physics && ball->body != kNoBody) {
                w.physics->teleportBody(ball->body, next, Vec3{});
            }

            if (ball->trajectory.complete(ball->trajTick)) {
                // Arrived uncaught: become loose, carrying the trajectory's
                // final velocity so it rolls on naturally.
                const Vec3 velocity = trajectoryVelocity(ball->trajectory, ball->trajTick);
                releaseToPhysics(w, *ball, *transform, next, velocity * 0.5f);
            }
            break;
        }

        case BallMode::Free: {
            if (w.physics && ball->body != kNoBody) {
                transform->pos = w.physics->bodyPosition(ball->body);
            }
            break;
        }
    }

    // Capture is tested after motion so a ball is claimed at the position it
    // actually reached this tick.
    if (ball->mode == BallMode::Free || ball->mode == BallMode::PassInFlight) {
        const Vec3 velocity =
            (ball->mode == BallMode::Free && w.physics && ball->body != kNoBody)
                ? w.physics->bodyVelocity(ball->body)
                : trajectoryVelocity(ball->trajectory, ball->trajTick);
        tryCapture(w, *ball, *transform, velocity);
    }

    updatePerfectWindows(w, *ball);
}

}  // namespace fb
