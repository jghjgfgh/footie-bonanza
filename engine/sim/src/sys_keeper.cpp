// The goalkeeper (DESIGN.md 4.6).
//
// A scripted agent with a save-probability model, not a physics contest. The
// outcome of a shot is decided by a single seeded roll at the moment it is
// struck, and the keeper then plays that outcome out.
//
// Deciding early buys three things. The dive animation can commit fully — a
// keeper who has already lost dives and misses convincingly, where a per-tick
// physical contest just flails. The result is deterministic, so replays and
// rollback hold. And items get a clean place to interfere: a status effect scales
// the roll's inputs *before* the shot, rather than needing to override an
// outcome after the fact.

#include <algorithm>
#include <cmath>
#include <vector>

#include "footie/core/log.h"
#include "footie/core/super_meter.h"
#include "footie/sim/ball_trajectory.h"
#include "footie/sim/combat.h"
#include "footie/sim/systems.h"
#include "footie/sim/world.h"

namespace fb {
namespace {

// Which goal this keeper defends. Team 0 attacks +x, so team 0's keeper is at -x.
float ownGoalX(const World& w, TeamId team) {
    return (team == 0) ? -w.arena.halfExtents.x : w.arena.halfExtents.x;
}

void enterState(CKeeper& keeper, KeeperState state) {
    if (keeper.state == state) return;
    keeper.state = state;
    keeper.ticksInState = 0;
}

// Where the keeper wants to stand: on an arc in front of goal, biased toward the
// ball rather than mirroring it, so a shot always has some angle available.
Vec3 arcPosition(const World& w, TeamId team, Vec3 ballPos) {
    const KeeperTuning& t = w.tuning.keeper;
    const float goalX = ownGoalX(w, team);
    const float inward = (team == 0) ? 1.0f : -1.0f;

    const float across = clampf(ballPos.z * t.ballBias, -w.arena.goalHalfWidth,
                                w.arena.goalHalfWidth);
    // Come off the line more when the ball is far away, less when it is close —
    // narrowing the angle late is what a keeper is for.
    const float distance = std::abs(ballPos.x - goalX);
    const float depth = t.arcRadius * clampf(distance / w.arena.halfExtents.x, 0.25f, 1.0f);
    return Vec3{goalX + inward * depth, 0.0f, across};
}

// The save-probability model. Every factor is a multiplier so a mod can reason
// about them individually, and the whole thing is clamped so nothing is ever a
// certainty in either direction.
float saveChance(const World& w, const CKeeper& keeper, const CStats& stats, const CBall& ball,
                 Vec3 keeperPos, Vec3 interceptPoint, float shotSpeed) {
    const KeeperTuning& t = w.tuning.keeper;

    // Missing the Super Strike meter outright is not a weak shot but a gift, so it
    // is caught wherever the keeper happens to be standing. Tested before reach
    // and pace deliberately: those terms exist to model a keeper being beaten,
    // and nothing about a fizzled strike should beat anyone.
    if (ball.shotKind == ShotKind::Super && ball.shotSuperQuality <= 0.0f) {
        return clampf(w.tuning.super.botchedSaveChance, 0.0f, 1.0f);
    }

    // Base, scaled by the keeper's own defensive stat around the 5 midpoint.
    float chance = t.baseSaveChance * (0.7f + stats.defense * 0.06f);

    // Reach: comfortable within standing reach, falling away to full stretch.
    const float distance = length(interceptPoint - keeperPos);
    const float stretch =
        clampf((distance - t.reach) / std::max(0.1f, t.diveReach - t.reach), 0.0f, 1.0f);
    chance *= lerpf(1.0f, t.cornerPenalty, stretch);
    // Beyond a dive, it is simply out of reach.
    if (distance > t.diveReach) return t.minSaveChance;

    const bool isSuper = ball.shotKind == ShotKind::Super;

    // Pace, charge and finish quality (DESIGN.md 4.5): a first-time strike leaves
    // the keeper much less to work with, and one off a Perfect Pass less still.
    //
    // None of it applies to a Super Strike. A super is always full charge and
    // always fired at the super's own speed, so these terms are constants for it —
    // and together they cut the chance so far that the meter stopped mattering:
    // every strike went in, whether it was hit well or scraped in at the edge. For
    // a super the meter *is* the model.
    if (!isSuper) {
        const float paceRatio = shotSpeed / std::max(1.0f, t.speedReference);
        chance *=
            clampf(1.0f / std::max(0.2f, paceRatio * t.speedPenalty + (1.0f - t.speedPenalty)),
                   0.35f, 1.25f);

        chance *= (1.0f - ball.shotCharge * t.chargePenalty);
        if (ball.shotKind == ShotKind::OneTimer) {
            chance *= ball.shotWasPerfect ? t.perfectOneTimerPenalty : t.oneTimerPenalty;
        }
    }

    // A Super Strike, graded on how close both clicks were (DESIGN.md 4.4).
    // Perfect is unsavable — the keeper goes into the net with it — and that is
    // the whole reward for hitting the meter. Anything short of it leaves a
    // chance that shrinks as the strike approaches perfect, so the gap between
    // good and perfect is worth chasing rather than being a formality.
    if (isSuper) {
        const float scale = superSaveScale(w.tuning.super, ball.shotSuperQuality);
        // Returned rather than multiplied, so the minSaveChance floor cannot hand
        // the keeper a couple of percent against a strike that earned none.
        if (scale <= 0.0f) return 0.0f;
        chance *= scale;
    }

    // Fatigue from sustained pressure.
    const float fatigue = 1.0f - static_cast<float>(keeper.recentSaves) * t.fatiguePerSave;
    chance *= std::max(t.fatigueFloor, fatigue);

    return clampf(chance, t.minSaveChance, t.maxSaveChance);
}

// Where along its flight the ball comes closest to the keeper. This is both the
// dive target and the point the reach test uses, so "could he get to it" and
// "where does he dive" cannot disagree.
Vec3 closestApproach(const CBall& ball, Vec3 keeperPos, TickCount& atTick) {
    Vec3 best = evaluateTrajectory(ball.trajectory, ball.trajTick);
    float bestDistance = length(best - keeperPos);
    atTick = ball.trajTick;

    for (TickCount t = ball.trajTick; t <= ball.trajectory.flightTicks; ++t) {
        const Vec3 point = evaluateTrajectory(ball.trajectory, t);
        const float distance = length(point - keeperPos);
        if (distance < bestDistance) {
            bestDistance = distance;
            best = point;
            atTick = t;
        }
    }
    return best;
}

void resolveSave(World& w, entt::entity keeperEntity, CKeeper& keeper, CBall& ball,
                 CTransform& ballTransform) {
    const KeeperTuning& t = w.tuning.keeper;
    const auto* team = w.registry.try_get<CTeam>(keeperEntity);
    const EntityId keeperId = World::toId(keeperEntity);
    const ShotKind kind = ball.shotKind;

    // Fatigue bookkeeping: saves inside the window stack, otherwise reset.
    if (w.tick - keeper.lastSaveTick > t.fatigueWindowTicks) keeper.recentSaves = 0;

    if (keeper.decided == ShotOutcome::Save) {
        keeper.recentSaves = static_cast<std::uint8_t>(std::min(9, keeper.recentSaves + 1));
        keeper.lastSaveTick = w.tick;

        ball.mode = BallMode::Carried;
        ball.carrier = keeperId;
        ball.intendedReceiver = kNoEntity;
        ball.oneTimerArmedBy = kNoEntity;
        ball.trajTick = 0;
        ball.perfect = false;
        ball.captureCooldown = w.tuning.ball.possessionCooldownTicks;
        ball.lastToucher = keeperId;
        if (team) ball.lastTouchTeam = team->team;
        if (w.physics && ball.body != kNoBody) {
            w.physics->setBallSimulated(ball.body, false);
        }

        enterState(keeper, KeeperState::HoldingBall);
        w.bus.emit(OnSave{keeperId, keeper.shooter, kind});
        w.bus.emit(OnShotResolved{keeper.shooter, keeperId, ShotOutcome::Save});
        w.bus.emit(OnPossessionChange{keeperId, kNoEntity, PossessionReason::KeeperCatch});
        return;
    }

    if (keeper.decided == ShotOutcome::Parry) {
        keeper.recentSaves = static_cast<std::uint8_t>(std::min(9, keeper.recentSaves + 1));
        keeper.lastSaveTick = w.tick;

        // Pushed wide rather than back at the shooter: a rebound to the striker's
        // feet is not really a save. The side is drawn from the keeper stream so
        // it stays deterministic.
        const float wide = w.rng.stream(RngStream::Keeper).chance(0.5f) ? 1.0f : -1.0f;
        const float inward = (team && team->team == 0) ? 1.0f : -1.0f;
        const Vec3 out = normalized(Vec3{inward * (1.0f - t.parryWideBias), 0.25f,
                                         wide * t.parryWideBias});

        ball.mode = BallMode::Free;
        ball.carrier = kNoEntity;
        ball.intendedReceiver = kNoEntity;
        ball.oneTimerArmedBy = kNoEntity;
        ball.trajTick = 0;
        ball.perfect = false;
        ball.captureCooldown = w.tuning.ball.possessionCooldownTicks;
        ball.lastToucher = keeperId;
        if (w.physics && ball.body != kNoBody) {
            w.physics->setBallSimulated(ball.body, true);
            w.physics->teleportBody(ball.body, ballTransform.pos, out * t.parrySpeed);
        }

        enterState(keeper, KeeperState::Positioning);
        w.bus.emit(OnParry{keeperId, keeper.shooter, kind});
        w.bus.emit(OnShotResolved{keeper.shooter, keeperId, ShotOutcome::Parry});
        return;
    }

    // Beaten: the ball is left alone to reach the goal, and the dive plays out.
    enterState(keeper, KeeperState::Beaten);
    w.bus.emit(OnShotResolved{keeper.shooter, keeperId, ShotOutcome::Goal});
}

// Throws the ball to the least-marked teammate. A keeper who holds forever is
// not a defensive strategy, so this is on a timer.
void distribute(World& w, entt::entity keeperEntity, CKeeper& keeper, CBall& ball) {
    const auto* keeperTeam = w.registry.try_get<CTeam>(keeperEntity);
    if (!keeperTeam) return;
    const Vec3 keeperPos = w.registry.get<CTransform>(keeperEntity).pos;

    struct Option {
        entt::entity entity;
        EntityId id;
        float score;
    };
    std::vector<Option> options;

    for (auto [entity, transform, team] : w.registry.view<CTransform, CTeam>().each()) {
        if (entity == keeperEntity || team.team != keeperTeam->team) continue;
        if (team.role == Role::Keeper) continue;

        // Nearest opponent decides how marked they are; further upfield is better.
        float nearestOpponent = 1000.0f;
        for (auto [other, otherTransform, otherTeam] : w.registry.view<CTransform, CTeam>().each()) {
            if (otherTeam.team == keeperTeam->team) continue;
            nearestOpponent = std::min(nearestOpponent, distance(transform.pos, otherTransform.pos));
        }
        const float upfield = (keeperTeam->team == 0) ? transform.pos.x : -transform.pos.x;
        options.push_back(Option{entity, World::toId(entity),
                                 nearestOpponent + upfield * 0.3f});
    }
    if (options.empty()) return;

    // Sorted by id first so an exact score tie resolves identically every run.
    std::sort(options.begin(), options.end(), [](const Option& a, const Option& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.id < b.id;
    });
    const Option& target = options.front();

    const BallTuning& bt = w.tuning.ball;
    const Vec3 origin = keeperPos + Vec3{0.0f, bt.radius, 0.0f};
    const Vec3 targetPos = w.registry.get<CTransform>(target.entity).pos;

    ball.trajectory = solveLob(origin, targetPos, bt.lobApexHeight, bt.lobFlightSeconds, bt.radius);
    ball.trajTick = 0;
    ball.mode = BallMode::PassInFlight;
    ball.carrier = kNoEntity;
    ball.intendedReceiver = target.id;
    ball.captureCooldown = bt.possessionCooldownTicks;
    ball.lastToucher = World::toId(keeperEntity);
    if (w.physics && ball.body != kNoBody) {
        w.physics->setBallSimulated(ball.body, false);
    }

    enterState(keeper, KeeperState::Positioning);
    w.bus.emit(OnPass{World::toId(keeperEntity), target.id, PassKind::Lob, targetPos, false});
}

}  // namespace

void sysKeeper(World& w) {
    if (!w.registry.valid(w.ball)) return;
    auto* ball = w.registry.try_get<CBall>(w.ball);
    auto* ballTransform = w.registry.try_get<CTransform>(w.ball);
    if (!ball || !ballTransform) return;

    const KeeperTuning& t = w.tuning.keeper;

    for (auto [entity, keeper, team, transform, controller, stats] :
         w.registry.view<CKeeper, CTeam, CTransform, CCharController, CStats>().each()) {
        ++keeper.ticksInState;
        if (w.registry.all_of<CHitstop>(entity)) continue;
        if (w.registry.all_of<CStun>(entity)) continue;

        const EntityId keeperId = World::toId(entity);
        const float goalX = ownGoalX(w, team.team);
        if (keeper.smotherCooldown > 0) --keeper.smotherCooldown;

        // Am I holding the ball? Asked of the ball rather than of a state flag,
        // because possession can arrive by routes the keeper never initiated —
        // a slide steal resolves in sysCombat, which knows nothing about
        // keepers. Trusting a flag here left the keeper standing on a ball he
        // had won with no way to release it, and the match simply stopped.
        if (ball->mode == BallMode::Carried && ball->carrier == keeperId) {
            if (keeper.state != KeeperState::HoldingBall) {
                w.registry.remove<CTackle>(entity);
                enterState(keeper, KeeperState::HoldingBall);
            }
            controller.velocity = Vec3{};
            // Distribute promptly. Holding the ball is not a defensive tactic,
            // and the whole point of coming out was to restart the attack.
            if (keeper.ticksInState >= t.distributeCooldown) {
                distribute(w, entity, keeper, *ball);
            }
            continue;
        }
        if (keeper.state == KeeperState::HoldingBall) {
            enterState(keeper, KeeperState::Positioning);
        }


        // --- smother a carrier who has got too close --------------------------
        // Its own move rather than a tackle: the original knocks you down and
        // takes the ball outright, and that reliability is the point. A tackle
        // can whiff, which would leave walking the ball in as a viable tactic.
        //
        // Only ever against the carrier, so it can never incur the off-ball
        // penalty, and i-frames are respected so a player who has just got up
        // is not immediately flattened again.
        // Smothering scales with difficulty: a gentle level should not have a
        // keeper who flattens you the moment you come near.
        const float smotherRadius = t.smotherRadius * w.difficulty().keeperSmotherScale;
        if (ball->mode == BallMode::Carried && keeper.smotherCooldown == 0 &&
            smotherRadius > 0.01f) {
            const entt::entity carrier = World::fromId(ball->carrier);
            const auto* carrierTeam =
                w.registry.valid(carrier) ? w.registry.try_get<CTeam>(carrier) : nullptr;

            if (carrierTeam && carrierTeam->team != team.team &&
                !w.registry.all_of<CIFrames>(carrier)) {
                const Vec3 carrierPos = w.registry.get<CTransform>(carrier).pos;
                const float toCarrier = distance(transform.pos, carrierPos);
                const float carrierFromGoal = std::abs(carrierPos.x - goalX);

                if (toCarrier <= smotherRadius && carrierFromGoal <= t.smotherMaxDistance) {
                    const Vec3 at = carrierPos - transform.pos;
                    const Vec3 flat{at.x, 0.0f, at.z};
                    const Vec3 away = lengthSq(flat) > 1e-4f ? normalized(flat)
                                                             : Vec3{1.0f, 0.0f, 0.0f};

                    // Through the shared contact helpers, so a keeper knockdown
                    // means exactly what any other knockdown means.
                    applyStun(w, carrier, StunKind::Knockdown, t.smotherStunTicks);
                    applyKnockback(w, carrier, away, t.smotherKnockbackSpeed, true);
                    applyHitstop(w, carrier, w.tuning.combat.hitstopHardTicks);
                    applyHitstop(w, entity, w.tuning.combat.hitstopHardTicks);

                    // And the ball is his.
                    const EntityId previous = ball->carrier;
                    ball->mode = BallMode::Carried;
                    ball->carrier = keeperId;
                    ball->intendedReceiver = kNoEntity;
                    ball->oneTimerArmedBy = kNoEntity;
                    ball->trajTick = 0;
                    ball->perfect = false;
                    ball->lastToucher = keeperId;
                    ball->lastTouchTeam = team.team;
                    ball->captureCooldown = w.tuning.ball.possessionCooldownTicks;
                    if (w.physics && ball->body != kNoBody) {
                        w.physics->setBallSimulated(ball->body, false);
                    }

                    controller.velocity = away * t.smotherLungeSpeed;
                    keeper.smotherCooldown = t.smotherCooldownTicks;
                    keeper.hasDecision = false;
                    enterState(keeper, KeeperState::Smothering);

                    w.bus.emit(OnTackle{keeperId, World::toId(carrier), TackleKind::Heavy, true});
                    w.bus.emit(OnKnockdown{World::toId(carrier), keeperId, kNoContent,
                                           t.smotherStunTicks});
                    w.bus.emit(OnBallTouch{keeperId, previous, BallMode::Carried});
                    w.bus.emit(OnPossessionChange{keeperId, previous, PossessionReason::Steal});
                    continue;
                }
            }
        }

        // --- is a shot coming at my goal? -------------------------------------
        const bool shotIncoming =
            ball->mode == BallMode::ShotInFlight &&
            (ball->trajectory.end.x - goalX) * ((team.team == 0) ? -1.0f : 1.0f) > -1.0f;

        if (shotIncoming && !keeper.hasDecision) {
            // One roll, now, from the keeper's own RNG stream so that adding or
            // removing other consumers cannot shift these numbers.
            TickCount atTick = 0;
            const Vec3 intercept = closestApproach(*ball, transform.pos, atTick);
            const float speed = length(trajectoryVelocity(ball->trajectory, ball->trajTick));
            const float chance =
                saveChance(w, keeper, stats, *ball, transform.pos, intercept, speed);

            const bool saved = w.rng.stream(RngStream::Keeper).chance(chance);

            // A saved shot is caught unless it was hard enough to spill: pace and
            // charge decide catch versus parry. A botched Super Strike is neither
            // — it is a slow ball rolling at a keeper who has already read it — so
            // it is always gathered cleanly. The spill formula reads shotCharge,
            // which a super always sets to 1, and would otherwise turn the weakest
            // shot in the game into a parry and a scramble.
            const bool botchedSuper =
                ball->shotKind == ShotKind::Super && ball->shotSuperQuality <= 0.0f;
            const bool clean =
                saved && (botchedSuper || w.rng.stream(RngStream::Keeper)
                                             .chance(clampf(1.0f - ball->shotCharge * 0.6f -
                                                                speed / 90.0f,
                                                            0.15f, 0.9f)));

            keeper.decided = !saved ? ShotOutcome::Goal
                                    : (clean ? ShotOutcome::Save : ShotOutcome::Parry);
            keeper.hasDecision = true;
            keeper.shooter = ball->lastToucher;
            keeper.interceptPoint = intercept;
            enterState(keeper, KeeperState::Tracking);
        } else if (!shotIncoming && keeper.hasDecision) {
            // The shot went away without being resolved (deflected, or it missed
            // the target entirely).
            keeper.hasDecision = false;
            if (keeper.state == KeeperState::Tracking || keeper.state == KeeperState::Beaten) {
                enterState(keeper, KeeperState::Positioning);
            }
        }

        // --- play out the decision -------------------------------------------
        if (keeper.hasDecision && shotIncoming) {
            const float toBall = length(ballTransform->pos - transform.pos);
            const bool willIntervene = keeper.decided != ShotOutcome::Goal;

            // Move toward the point the ball will actually be, so the dive
            // commits somewhere rather than tracking every tick.
            const Vec3 toIntercept = keeper.interceptPoint - transform.pos;
            const Vec3 flat{toIntercept.x, 0.0f, toIntercept.z};
            if (lengthSq(flat) > 0.04f) {
                // A beaten keeper still dives, just not quite far enough — which
                // is what makes losing look like losing rather than like nothing
                // happening.
                const float commitment = willIntervene ? 1.0f : 0.75f;
                controller.velocity = normalized(flat) * (t.speed * 1.6f * commitment);
            } else {
                controller.velocity = Vec3{};
            }

            if (willIntervene && toBall <= t.diveReach) {
                keeper.hasDecision = false;
                resolveSave(w, entity, keeper, *ball, *ballTransform);
                continue;
            }
            enterState(keeper, keeper.ticksInState > 0 ? KeeperState::Diving : keeper.state);
            continue;
        }

        // --- positioning -----------------------------------------------------
        enterState(keeper, KeeperState::Positioning);
        const Vec3 want = arcPosition(w, team.team, ballTransform->pos);
        const Vec3 toWant = want - transform.pos;
        const Vec3 flat{toWant.x, 0.0f, toWant.z};
        controller.velocity = lengthSq(flat) > 0.09f ? normalized(flat) * t.speed : Vec3{};

        // Always face the play.
        const Vec3 toBall = ballTransform->pos - transform.pos;
        if (lengthSq(Vec3{toBall.x, 0.0f, toBall.z}) > 0.04f) {
            controller.yaw = yawFromDirection(Vec3{toBall.x, 0.0f, toBall.z});
        }
    }
}

}  // namespace fb
