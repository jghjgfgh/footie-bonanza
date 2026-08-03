// Contact and combat (DESIGN.md 4.3).
//
// There is no referee, so a challenge is never whistled — but it is not free
// either. It costs time (a whiffed slide leaves you on the floor while the
// carrier walks away) and, when it lands on someone who was not carrying, it
// awards the opposing team an item. That second half is the original's substitute
// for fouls, and without it the optimal strategy is to tackle constantly.
//
// Runs after sysMovement, which matters twice over: tackle hitboxes sweep along
// the motion the tackler actually achieved this tick, and knockback that was
// blocked by the fence is detectable here as a slam.

#include <algorithm>
#include <vector>

#include "footie/sim/combat.h"
#include "footie/core/det_math.h"
#include "footie/core/log.h"
#include "footie/sim/systems.h"
#include "footie/sim/world.h"

namespace fb {
namespace {

// Human-controlled *and* actually being played by a human: a slot handed to the
// AI after a disconnect should be treated as any other AI character.
bool isPlayerControlled(const World& w, entt::entity entity) {
    const auto* human = w.registry.try_get<CHumanControlled>(entity);
    return human != nullptr && !human->aiDriven;
}


Vec3 facingOf(const CCharController& controller) {
    return Vec3{detSin(controller.yaw), 0.0f, detCos(controller.yaw)};
}

bool isStunned(const World& w, entt::entity e) { return w.registry.all_of<CStun>(e); }




// Knocks the ball out of a carrier. A lunge pops it loose into the scramble; a
// slide takes it cleanly, which is the reward for the longer recovery.
void dispossess(World& w, entt::entity tackler, bool steal) {
    if (!w.registry.valid(w.ball)) return;
    auto* ball = w.registry.try_get<CBall>(w.ball);
    auto* ballTransform = w.registry.try_get<CTransform>(w.ball);
    if (!ball || !ballTransform) return;
    if (ball->mode != BallMode::Carried) return;

    const EntityId previous = ball->carrier;
    const BallTuning& bt = w.tuning.ball;
    const CombatTuning& ct = w.tuning.combat;

    ball->oneTimerArmedBy = kNoEntity;
    ball->perfect = false;
    ball->perfectByHuman = false;

    if (steal) {
        ball->carrier = World::toId(tackler);
        ball->intendedReceiver = kNoEntity;
        ball->trajTick = 0;
        ball->captureCooldown = bt.possessionCooldownTicks;
        ball->lastToucher = World::toId(tackler);
        if (const auto* team = w.registry.try_get<CTeam>(tackler)) {
            ball->lastTouchTeam = team->team;
        }
        if (w.physics && ball->body != kNoBody) {
            w.physics->setBallSimulated(ball->body, false);
        }
        ball->mode = BallMode::Carried;
        w.bus.emit(OnBallTouch{World::toId(tackler), previous, BallMode::Carried});
        w.bus.emit(OnPossessionChange{World::toId(tackler), previous, PossessionReason::Steal});
        return;
    }

    // Pop it loose, biased toward the tackler so the challenge gains ground.
    Vec3 away{0.0f, 0.0f, 0.0f};
    if (const auto* tacklerTransform = w.registry.try_get<CTransform>(tackler)) {
        away = normalized(ballTransform->pos - tacklerTransform->pos);
    }
    // Near a fence, popping "away from the tackler" can mean straight into the
    // wall. Steer it back toward the pitch so a corner challenge produces a
    // scramble rather than a ball wedged against the boards.
    const Vec3 toCentre = normalized(Vec3{-ballTransform->pos.x, 0.0f, -ballTransform->pos.z});
    const float halfX = w.arena.halfExtents.x;
    const float halfZ = w.arena.halfExtents.z;
    const float nearWall = std::max(std::abs(ballTransform->pos.x) / halfX,
                                    std::abs(ballTransform->pos.z) / halfZ);
    const float inward = clampf((nearWall - 0.7f) / 0.3f, 0.0f, 1.0f);
    const Vec3 popDir = normalized(lerp(away, toCentre, inward));

    const Vec3 velocity = popDir * ct.looseBallPopSpeed + Vec3{0.0f, ct.looseBallPopLift, 0.0f};

    ball->carrier = kNoEntity;
    ball->intendedReceiver = kNoEntity;
    ball->trajTick = 0;
    ball->mode = BallMode::Free;
    // Long enough that the ball genuinely escapes rather than being re-magnetised
    // to whoever happens to be closest on the next tick.
    ball->captureCooldown = bt.possessionCooldownTicks * 2;
    if (w.physics && ball->body != kNoBody) {
        w.physics->setBallSimulated(ball->body, true);
        w.physics->teleportBody(ball->body, ballTransform->pos, velocity);
    }
    w.bus.emit(OnPossessionChange{kNoEntity, previous, PossessionReason::Loose});
}

struct Hit {
    entt::entity tackler{};
    entt::entity victim{};
    EntityId tacklerId = kNoEntity;
    EntityId victimId = kNoEntity;
    bool slide = false;
};

}  // namespace

bool forceBallLoose(World& w) {
    if (!w.registry.valid(w.ball)) return false;
    const auto* ball = w.registry.try_get<CBall>(w.ball);
    if (!ball || ball->mode != BallMode::Carried) return false;

    // Steered off the carrier themselves: with no tackler there is no "away from
    // the challenge" direction, and the carrier is the one thing we know about.
    const entt::entity carrier = World::fromId(ball->carrier);
    if (!w.registry.valid(carrier)) return false;
    dispossess(w, carrier, /*steal=*/false);
    return true;
}

void applyHitstop(World& w, entt::entity e, TickCount ticks) {
    if (ticks == 0 || !w.registry.valid(e)) return;
    auto& hitstop = w.registry.get_or_emplace<CHitstop>(e);
    // Longest wins: two hits landing together should not shorten the freeze.
    hitstop.remaining = std::max(hitstop.remaining, ticks);
}

void applyStun(World& w, entt::entity victim, StunKind kind, TickCount ticks) {
    auto& stun = w.registry.get_or_emplace<CStun>(victim);
    stun.kind = kind;
    stun.remaining = std::max(stun.remaining, ticks);

    if (auto* state = w.registry.try_get<CCharState>(victim)) {
        switch (kind) {
            case StunKind::Soft:      state->state = CharState::Stunned; break;
            case StunKind::Knockdown: state->state = CharState::KnockedDown; break;
            case StunKind::FenceSlam: state->state = CharState::FenceSlammed; break;
        }
        state->ticksInState = 0;
    }
    // A charge does not survive being hit — and neither does a Super Strike
    // meter, now that a tackle can land mid-cinematic: the world is slowed
    // during a super, not stopped.
    if (auto* charge = w.registry.try_get<CChargeMeter>(victim)) {
        charge->charging = false;
        charge->charge = 0.0f;
        charge->heldTicks = 0;
        charge->releasedThisTick = false;
    }
    w.registry.remove<CSuperMeter>(victim);
}

void applyKnockback(World& w, entt::entity victim, Vec3 direction, float speed, bool hard) {
    const TickCount ticks = w.tuning.combat.knockbackTicks;
    auto& knockback = w.registry.get_or_emplace<CKnockback>(victim);
    knockback.direction = normalized(Vec3{direction.x, 0.0f, direction.z});
    knockback.speed = speed;
    knockback.remaining = ticks;
    knockback.total = ticks;
    knockback.hard = hard;
}

void sysCombat(World& w) {
    const CombatTuning& t = w.tuning.combat;

    // --- resolve active tackle hitboxes -------------------------------------
    // Collected first, then sorted and resolved, so two challenges landing on
    // the same tick always resolve in the same order (DESIGN.md 3.5 rule 3).
    std::vector<Hit> hits;

    for (auto [tackler, tackle, transform, controller] :
         w.registry.view<CTackle, CTransform, CCharController>().each()) {
        if (w.registry.all_of<CHitstop>(tackler)) continue;
        if (tackle.hasHit) continue;
        if (tackle.windup > 0) continue;   // not yet live
        if (tackle.active == 0) continue;  // window closed

        const Vec3 origin = transform.pos + Vec3{0.0f, 0.6f, 0.0f};
        const Vec3 forward = facingOf(controller);

        for (auto [victim, victimTransform, victimController] :
             w.registry.view<CTransform, CCharController>().each()) {
            if (victim == tackler) continue;
            if (w.registry.all_of<CIFrames>(victim)) continue;
            if (isStunned(w, victim)) continue;

            const auto* tacklerTeam = w.registry.try_get<CTeam>(tackler);
            const auto* victimTeam = w.registry.try_get<CTeam>(victim);
            if (tacklerTeam && victimTeam && tacklerTeam->team == victimTeam->team) continue;

            const Vec3 toVictim = victimTransform.pos + Vec3{0.0f, 0.6f, 0.0f} - origin;
            const float distanceToVictim = length(Vec3{toVictim.x, 0.0f, toVictim.z});
            if (distanceToVictim > tackle.reach) continue;
            // Must be roughly in front: a tackle commits to a direction, so it
            // cannot catch someone standing behind the tackler.
            if (distanceToVictim > 0.01f &&
                dot(normalized(Vec3{toVictim.x, 0.0f, toVictim.z}), forward) < 0.2f) {
                continue;
            }

            hits.push_back(Hit{tackler, victim, World::toId(tackler), World::toId(victim),
                               tackle.slide});
        }
    }

    std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
        if (a.tacklerId != b.tacklerId) return a.tacklerId < b.tacklerId;
        return a.victimId < b.victimId;
    });

    auto* ball = w.registry.valid(w.ball) ? w.registry.try_get<CBall>(w.ball) : nullptr;

    for (const Hit& hit : hits) {
        auto* tackle = w.registry.try_get<CTackle>(hit.tackler);
        if (!tackle || tackle->hasHit) continue;
        if (!w.registry.valid(hit.victim) || w.registry.all_of<CIFrames>(hit.victim)) continue;

        tackle->hasHit = true;

        const bool victimCarrying = ball && ball->mode == BallMode::Carried &&
                                    ball->carrier == hit.victimId;

        // Which challenge it was decides what it does, full stop. A heavy always
        // knocks the victim down; a light slide always only staggers them and
        // takes the ball. Previously this was a stat comparison, which meant the
        // same button did different things to different players and neither
        // outcome was something you could set out to cause.
        const bool hard = !hit.slide;

        Vec3 away{1.0f, 0.0f, 0.0f};
        const auto* tacklerTransform = w.registry.try_get<CTransform>(hit.tackler);
        const auto* victimTransform = w.registry.try_get<CTransform>(hit.victim);
        if (tacklerTransform && victimTransform) {
            away = normalized(victimTransform->pos - tacklerTransform->pos);
            if (lengthSq(away) < 1e-4f) {
                away = facingOf(w.registry.get<CCharController>(hit.tackler));
            }
        }

        applyStun(w, hit.victim, hard ? StunKind::Knockdown : StunKind::Soft,
                  hard ? t.knockdownTicks : t.softStunTicks);
        applyKnockback(w, hit.victim, away,
                       hard ? t.knockbackHardSpeed : t.knockbackSoftSpeed, hard);

        const TickCount hitstop = hard ? t.hitstopHardTicks : t.hitstopSoftTicks;
        applyHitstop(w, hit.victim, hitstop);
        applyHitstop(w, hit.tackler, hitstop);

        if (victimCarrying) {
            // A slide takes the ball; a lunge knocks it into the scramble.
            dispossess(w, hit.tackler, /*steal=*/hit.slide);

            // Winning the ball rewrites the slide's own recovery: the long
            // floor time is the price of missing, and charging it on success
            // meant taking the ball cleanly and then lying on it. The tackle
            // component is still live here — the hit lands inside the active
            // window — so the state machine reads the shortened figure when the
            // window closes.
            if (hit.slide) {
                if (auto* tackle = w.registry.try_get<CTackle>(hit.tackler)) {
                    tackle->recover = w.tuning.combat.slideRecoverHitTicks;
                }
            }
        } else if (t.awardItemOnOffBallTackle) {
            // Hitting someone who was not carrying funds the opposition. This is
            // the whole reason "no fouls" is playable: the challenge is legal and
            // play continues, but it is not free (DESIGN.md 4.3.1).
            const bool ballLoose = !ball || ball->mode != BallMode::Carried;
            if (!ballLoose || t.awardItemWhenBallLoose) {
                const auto* victimTeam = w.registry.try_get<CTeam>(hit.victim);
                if (victimTeam && victimTeam->team < 2) {
                    w.awardItem(victimTeam->team);
                    w.bus.emit(OnOffBallTackle{hit.tacklerId, hit.victimId, victimTeam->team});
                }
            }
        }

        w.bus.emit(OnTackle{hit.tacklerId, hit.victimId,
                            hit.slide ? TackleKind::Slide : TackleKind::Heavy, true});
        if (hard) {
            w.bus.emit(OnKnockdown{hit.victimId, hit.tacklerId, kNoContent,
                                   hard ? t.knockdownTicks : t.softStunTicks});
        }
        OnHitstop hitstopEvent;
        hitstopEvent.entities[0] = hit.tacklerId;
        hitstopEvent.entities[1] = hit.victimId;
        hitstopEvent.count = 2;
        hitstopEvent.ticks = hitstop;
        w.bus.emit(hitstopEvent);
    }

    // --- sprint steals -------------------------------------------------------
    // The cost of turbo: run the ball into an opponent and they take it. Keyed
    // to the CARRIER's speed and the defender merely being in the path — the
    // steal is the carrier's recklessness, not the defender's button. An
    // earlier version keyed it to the defender holding sprint, which read as a
    // free tackle and died the moment sprint became carrier-only; this is what
    // the mechanic was always meant to be.
    if (t.sprintStealEnabled && ball && ball->mode == BallMode::Carried) {
        const entt::entity carrier = World::fromId(ball->carrier);
        const auto* carrierTeam =
            w.registry.valid(carrier) ? w.registry.try_get<CTeam>(carrier) : nullptr;
        const auto* carrierController =
            w.registry.valid(carrier) ? w.registry.try_get<CCharController>(carrier) : nullptr;

        const float carrierSpeed =
            carrierController ? length(carrierController->velocity) : 0.0f;
        if (carrierTeam && carrierController && carrierSpeed >= t.sprintStealMinSpeed &&
            !w.registry.all_of<CIFrames>(carrier)) {
            const Vec3 carrierPos = w.registry.get<CTransform>(carrier).pos;
            const Vec3 travel = normalized(carrierController->velocity);

            // Collected and sorted, so two defenders in the path on the same
            // tick resolve in a fixed order rather than by iteration order.
            std::vector<std::pair<EntityId, entt::entity>> stealers;
            for (auto [entity, transform, team] : w.registry.view<CTransform, CTeam>().each()) {
                if (entity == carrier || team.team == carrierTeam->team) continue;
                // The keeper's version of this is the smother, which has its own
                // rules and its own difficulty scale.
                if (w.registry.all_of<CKeeper>(entity)) continue;
                if (!w.registry.all_of<CCharState>(entity)) continue;
                if (w.registry.all_of<CStun>(entity) || w.registry.all_of<CHitstop>(entity)) {
                    continue;
                }
                // Practice must not take the ball off you by any route; humans
                // are never gated — difficulty describes opponents.
                if (!w.difficulty().allowSprintSteal && !isPlayerControlled(w, entity)) {
                    continue;
                }

                const Vec3 toDefender = transform.pos - carrierPos;
                const float gap = length(Vec3{toDefender.x, 0.0f, toDefender.z});
                if (gap > t.sprintStealRadius || gap < 0.01f) continue;
                // In the way, not merely nearby: a defender behind the carrier
                // has not been run into.
                if (dot(travel, toDefender / gap) < t.sprintStealFrontDot) continue;
                stealers.emplace_back(World::toId(entity), entity);
            }
            std::sort(stealers.begin(), stealers.end());

            if (!stealers.empty()) {
                const entt::entity stealer = stealers.front().second;
                const EntityId previous = ball->carrier;

                applyStun(w, carrier, StunKind::Soft, t.sprintStealStaggerTicks);
                applyHitstop(w, carrier, t.hitstopSoftTicks);
                applyHitstop(w, stealer, t.hitstopSoftTicks);

                ball->carrier = World::toId(stealer);
                ball->intendedReceiver = kNoEntity;
                ball->oneTimerArmedBy = kNoEntity;
                ball->trajTick = 0;
                ball->perfect = false;
                ball->perfectByHuman = false;
                ball->lastToucher = World::toId(stealer);
                if (const auto* stealerTeam = w.registry.try_get<CTeam>(stealer)) {
                    ball->lastTouchTeam = stealerTeam->team;
                }
                ball->captureCooldown = t.sprintStealCooldownTicks;
                if (w.physics && ball->body != kNoBody) {
                    w.physics->setBallSimulated(ball->body, false);
                }

                // Named in the log because, from the carrier's seat, this reads
                // as "I pressed sprint and the ball got kicked away" — which is
                // exactly what a play report once called it. The line turns that
                // feeling into a mechanism with a culprit.
                logInfo("sprint steal: entity {} took the ball from {} (carrier at {:.1f} m/s)",
                        ball->carrier, previous, carrierSpeed);

                w.bus.emit(OnBallTouch{World::toId(stealer), previous, BallMode::Carried});
                w.bus.emit(OnPossessionChange{World::toId(stealer), previous,
                                              PossessionReason::Steal});
            }
        }
    }

    // --- fence slams ---------------------------------------------------------
    // Knockback runs through the kinematic controller, so being driven into the
    // fence shows up as blocked travel. Still carrying real speed at that point
    // is a slam rather than a shove (DESIGN.md 4.3.2).
    std::vector<entt::entity> slammed;
    for (auto [entity, knockback, controller] : w.registry.view<CKnockback, CCharController>().each()) {
        if (knockback.remaining == 0 || !controller.blocked) continue;

        const float progress =
            knockback.total > 0
                ? static_cast<float>(knockback.remaining) / static_cast<float>(knockback.total)
                : 0.0f;
        if (knockback.speed * progress < t.fenceSlamSpeedThreshold) continue;
        slammed.push_back(entity);
    }
    std::sort(slammed.begin(), slammed.end());

    for (const entt::entity entity : slammed) {
        // Cancel the remaining knockback: you have arrived.
        if (auto* knockback = w.registry.try_get<CKnockback>(entity)) {
            knockback->remaining = 0;
            knockback->speed = 0.0f;
        }
        applyStun(w, entity, StunKind::FenceSlam, t.fenceSlamStunTicks);
        applyHitstop(w, entity, t.hitstopHardTicks);

        // The engine owns the slam; the electric shock itself is first-party mod
        // content reacting to this event (DESIGN.md 6.8).
        w.bus.emit(OnFenceSlam{World::toId(entity), kNoEntity, 0});
    }
}

}  // namespace fb
