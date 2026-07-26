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

#include "footie/sim/ball_trajectory.h"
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
    return Vec3{std::sin(controller.yaw), 0.0f, std::cos(controller.yaw)};
}

// Where the ball rides while carried: a fixed offset in front of the carrier.
// The authoritative position is this offset — any visual wobble is cosmetic, so
// possession never depends on the spring settling.
Vec3 dribblePosition(const CTransform& carrier, const CCharController& controller,
                     const BallTuning& tuning) {
    const Vec3 forward = facingOf(controller);
    return carrier.pos + forward * tuning.dribbleDistance + Vec3{0.0f, tuning.radius, 0.0f};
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
    const Vec3 origin = dribblePosition(*transform, *controller, t);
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

        float speed = lerpf(t.shotSpeedMin, t.shotSpeedMax, chargeAmount) +
                      stats->power * t.shotSpeedPerPower;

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

        const ShotKind kind = chargeAmount > 0.15f ? ShotKind::Charged : ShotKind::Normal;
        w.bus.emit(OnChargeRelease{World::toId(carrierEntity), chargeAmount});
        w.bus.emit(OnShot{World::toId(carrierEntity), kind, chargeAmount, aimPos, ball.perfect});

        ball.perfect = false;
    }
}

// One-timers (DESIGN.md 4.5): striking a pass first time, skipping the trap and
// the charge entirely.
//
// This is the finish that Perfect Passes exist to set up, and it has to bypass
// the normal shot path: the receiver is either still waiting for the ball or is
// inside the committed Trapping state, and in both cases the ordinary
// hold-to-charge route is unavailable. Returns true if a shot was fired.
bool tryOneTimer(World& w, CBall& ball, CTransform& ballTransform) {
    const BallTuning& t = w.tuning.ball;

    // Two windows: just before the ball arrives, and just after it is taken
    // down. The first is the clean first-time strike; the second forgives a
    // player who was fractionally late.
    entt::entity shooter = entt::null;

    if (ball.mode == BallMode::PassInFlight && ball.intendedReceiver != kNoEntity) {
        const TickCount elapsed = std::min(ball.trajTick, ball.trajectory.flightTicks);
        const TickCount remaining = ball.trajectory.flightTicks - elapsed;
        if (remaining <= t.oneTimerFlightWindow) shooter = World::fromId(ball.intendedReceiver);
    } else if (ball.mode == BallMode::Carried) {
        const entt::entity carrier = World::fromId(ball.carrier);
        const auto* state = w.registry.try_get<CCharState>(carrier);
        const auto* possession = w.registry.try_get<CPossession>(carrier);
        // Only a player who has just received a pass. Trapping a loose ball and
        // pressing shoot must start a charge instead, or charging becomes
        // impossible whenever you pick the ball up.
        if (state && possession && possession->trappedFromPass &&
            state->state == CharState::Trapping &&
            state->ticksInState <= t.oneTimerTrapWindow) {
            shooter = carrier;
        }
    }

    if (!w.registry.valid(shooter)) return false;

    auto* input = w.registry.try_get<CPlayerInput>(shooter);
    auto* state = w.registry.try_get<CCharState>(shooter);
    const auto* stats = w.registry.try_get<CStats>(shooter);
    const auto* team = w.registry.try_get<CTeam>(shooter);
    if (!input || !state || !stats || !team) return false;

    // A deliberate press, not merely holding the button. Accepting a hold meant
    // that charging a shot and then passing instead produced a one-timer from
    // the receiver on arrival — the player pressed pass and the ball went at
    // goal. The window is forgiving without it: the flight and post-trap windows
    // plus the input buffer's lookback total roughly half a second to tap in.
    if (!input->buffer.hasBufferedPress(Button::Shoot)) return false;

    input->buffer.consume(Button::Shoot);

    // A one-timer cannot be charged — there is no time — so its power comes
    // from the pass it redirects plus the striker's own power. That is what
    // makes it a parallel scoring path to the charged shot rather than a
    // strictly worse one (DESIGN.md 4.5).
    const float incoming = length(trajectoryVelocity(ball.trajectory, ball.trajTick));
    float speed = std::max(t.shotSpeedMin, incoming * 0.85f) + stats->power * t.shotSpeedPerPower;
    if (ball.perfect) speed *= t.perfectPassSpeedScale;

    const float goalX = (team->team == 0) ? w.arena.halfExtents.x : -w.arena.halfExtents.x;
    const Vec2 stick = input->frame.move;
    Vec3 aimPos{goalX, 1.0f, 0.0f};
    if (lengthSq(stick) > 0.01f) aimPos.z += stickToWorld(stick).x * 3.0f;

    const Vec3 origin = ballTransform.pos;
    const bool wasPerfect = ball.perfect;
    const EntityId passer = ball.lastToucher;

    ball.trajectory = solveShot(origin, aimPos, speed, 0.0f, t.radius);
    ball.trajTick = 0;
    ball.intendedReceiver = kNoEntity;
    ball.carrier = kNoEntity;
    ball.lastToucher = World::toId(shooter);
    ball.lastTouchTeam = team->team;
    ball.captureCooldown = t.possessionCooldownTicks;
    ball.perfect = false;
    setBallMode(w, ball, BallMode::ShotInFlight);

    state->state = CharState::Shoot;
    state->ticksInState = 0;

    // The pass did reach its man, even though he never controlled it.
    if (passer != kNoEntity && passer != World::toId(shooter)) {
        w.bus.emit(OnPassComplete{passer, World::toId(shooter), true});
    }
    w.bus.emit(OnBallTouch{World::toId(shooter), passer, BallMode::ShotInFlight});
    w.bus.emit(OnShot{World::toId(shooter), ShotKind::OneTimer, 0.0f, aimPos, wasPerfect});
    return true;
}

// Magnetized capture (DESIGN.md 4.1): a loose or in-flight ball is claimed by
// the nearest eligible player who is facing it and not closing too fast.
void tryCapture(World& w, CBall& ball, const CTransform& ballTransform, Vec3 ballVelocity) {
    if (ball.captureCooldown > 0) return;

    const BallTuning& t = w.tuning.ball;
    const float cosCone = std::cos(t.captureConeDegrees * 0.5f * (kPi / 180.0f));

    std::vector<Candidate> claimants;
    for (auto [entity, transform, controller, state] :
         w.registry.view<CTransform, CCharController, CCharState>().each()) {
        // A player cannot re-trap a ball they only just released.
        if (World::toId(entity) == ball.lastToucher && ball.captureCooldown > 0) continue;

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
        const Vec3 relative = ballVelocity - controller.velocity;
        const float threshold = isIntendedReceiver ? t.trapSpeedThreshold * 2.0f
                                                   : t.trapSpeedThreshold;
        if (length(relative) > threshold) continue;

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
    const bool wasIntendedReceiver =
        ball.mode == BallMode::PassInFlight && ball.intendedReceiver == winner.id;

    if (auto* state = w.registry.try_get<CCharState>(winner.entity)) {
        state->state = CharState::Trapping;
        state->ticksInState = 0;
    }
    if (auto* possession = w.registry.try_get<CPossession>(winner.entity)) {
        possession->trapTicksRemaining = t.trappingTicks;
        possession->trappedFromPass = wasIntendedReceiver;
    }

    const PossessionReason reason =
        wasIntendedReceiver ? PossessionReason::Trap : PossessionReason::Loose;
    giveToCarrier(w, ball, winner.id, reason);

    if (wasIntendedReceiver) {
        w.bus.emit(OnPassComplete{ball.lastToucher, winner.id, false});
    } else if (ball.mode == BallMode::PassInFlight) {
        w.bus.emit(OnPassIntercepted{ball.lastToucher, winner.id});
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

void sysBallControl(World& w) {
    if (!w.registry.valid(w.ball)) return;

    auto* ball = w.registry.try_get<CBall>(w.ball);
    auto* transform = w.registry.try_get<CTransform>(w.ball);
    if (!ball || !transform) return;

    const BallTuning& t = w.tuning.ball;
    if (ball->captureCooldown > 0) --ball->captureCooldown;

    // Checked before the mode switch: a one-timer can fire either while the
    // pass is still arriving or during the receiver's trap, and in both cases it
    // replaces whatever that mode would otherwise have done this tick.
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
            transform->pos = dribblePosition(carrierTransform, controller, t);

            // A Perfect Pass that is trapped rather than first-timed loses its
            // status after a moment, so the bonus rewards the quick finish.
            if (ball->perfect && ++ball->perfectDecay >= t.perfectCarryDecayTicks) {
                ball->perfect = false;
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
