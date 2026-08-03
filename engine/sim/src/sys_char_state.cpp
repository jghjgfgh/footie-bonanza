// The character state machine and kinematic movement (DESIGN.md 4.2).
//
// Phase 2 implements the locomotion and ball-action subset:
//   Idle, Run, Sprint, Dodge, Trapping, Pass, Lob, Charge, Shoot
// The combat states (tackles, stuns, knockdowns, fence slams) arrive in Phase 3
// and the Super Strike states in Phase 5; both slot into the same switch.
//
// Actions read from the input buffer rather than the raw frame, so a press
// during a committed animation still fires on the first legal tick. Consuming
// the buffered press is what stops one press triggering two actions.

#include <algorithm>

#include "footie/core/super_meter.h"
#include "footie/sim/combat.h"
#include "footie/core/det_math.h"
#include "footie/sim/systems.h"
#include "footie/sim/world.h"

namespace fb {
namespace {

// Animation-locked states: input cannot interrupt them, they run to completion.
bool isCommitted(CharState state) {
    switch (state) {
        case CharState::Dodge:
        case CharState::Pass:
        case CharState::Lob:
        case CharState::Shoot:
        case CharState::Trapping:
        case CharState::TackleHeavy:
        case CharState::SlideTackle:
        case CharState::Recover:
        case CharState::GetUp:
            return true;
        default:
            return false;
    }
}

// Stun states are driven by CStun's countdown rather than a fixed duration, so
// they are handled separately from committed states.
bool isSuperState(CharState state) {
    return state == CharState::SuperWindup || state == CharState::SuperMeter;
}

bool isStunState(CharState state) {
    return state == CharState::Stunned || state == CharState::KnockedDown ||
           state == CharState::FenceSlammed;
}

TickCount stateDuration(CharState state, const TuningTables& tuning) {
    switch (state) {
        case CharState::Dodge:       return tuning.movement.dodgeTicks;
        case CharState::Pass:        return 8;
        case CharState::Lob:         return 8;
        case CharState::Shoot:       return 10;
        case CharState::Trapping:    return tuning.ball.trappingTicks;
        case CharState::TackleHeavy: return tuning.combat.heavyWindupTicks +
                                            tuning.combat.heavyActiveTicks;
        case CharState::SlideTackle: return tuning.combat.slideWindupTicks +
                                            tuning.combat.slideActiveTicks;
        case CharState::Recover:     return 0;  // set from the tackle that caused it
        case CharState::GetUp:       return tuning.combat.getUpTicks;
        default:                     return 0;
    }
}

Vec3 transformOf(const World& w, entt::entity e) {
    if (const auto* t = w.registry.try_get<CTransform>(e)) return t->pos;
    return Vec3{};
}

// Stops everyone except the shooter for as long as the cinematic and the meter
// last. The defence against a super is preventing the charge, not reacting to the
// meter (DESIGN.md 4.4) — so the *meter* is uncontested by construction.
//
// Refreshed every tick with a short freeze rather than applied once for the worst
// case. Freezing everyone for windup + the full meter timeout up front meant a
// player who clicked quickly left the world frozen for another two seconds, which
// covered the whole flight of the shot: the keeper was still frozen when the ball
// arrived, so every strike scored no matter how badly the meter was hit. The
// keeper reacting to the *shot* is the entire point of grading it.
constexpr TickCount kSuperFreezeRefreshTicks = 3;

void freezeWorldFor(World& w, entt::entity shooter, TickCount ticks) {
    std::vector<entt::entity> others;
    for (const entt::entity e : w.registry.view<CCharState>()) {
        if (e != shooter) others.push_back(e);
    }
    std::sort(others.begin(), others.end());
    for (const entt::entity e : others) applyHitstop(w, e, ticks);
}

void enterState(CCharState& state, CharState next) {
    if (state.state == next) return;
    state.state = next;
    state.ticksInState = 0;
}

float speedForStat(float base, float stat, const MovementTuning& t) {
    return base + (stat - 5.0f) * t.speedPerStatPoint;
}

}  // namespace

void sysCharState(World& w) {
    const TuningTables& tuning = w.tuning;
    const CBall* ball = w.registry.valid(w.ball) ? w.registry.try_get<CBall>(w.ball) : nullptr;

    for (auto [entity, state, input, controller, stats] :
         w.registry.view<CCharState, CPlayerInput, CCharController, CStats>().each()) {
        ++state.ticksInState;

        const EntityId id = World::toId(entity);
        const bool carrying = ball && ball->mode == BallMode::Carried && ball->carrier == id;

        // The keeper has its own brain and owns its own velocity (DESIGN.md 4.6);
        // the field state machine must not also be steering it — except in the
        // one moment a human is allowed to be the keeper: holding the ball. Then
        // the ordinary carrier rules apply, movement and passes and all, and the
        // brain in sysKeeper stands aside for exactly as long.
        if (w.registry.all_of<CKeeper>(entity)) {
            const auto* human = w.registry.try_get<CHumanControlled>(entity);
            const bool heldByHuman = human != nullptr && !human->aiDriven;
            if (!(heldByHuman && carrying)) continue;
        }

        // --- hitstop -------------------------------------------------------------
        // Frozen entities do nothing at all. This is sim-side because it changes
        // when actions resolve, not merely how they look (DESIGN.md 4.3.4).
        if (w.registry.all_of<CHitstop>(entity)) {
            controller.velocity = Vec3{};
            continue;
        }

        // --- knockback ------------------------------------------------------------
        // An explicit ease-out displacement rather than an impulse. Driving it
        // through the controller is what makes it collide with the fence, which
        // is in turn how sysCombat detects a slam.
        if (auto* knockback = w.registry.try_get<CKnockback>(entity)) {
            if (knockback->remaining > 0) {
                --knockback->remaining;
                const float progress =
                    knockback->total > 0
                        ? static_cast<float>(knockback->remaining) /
                              static_cast<float>(knockback->total)
                        : 0.0f;
                controller.velocity = knockback->direction * (knockback->speed * progress);
                continue;
            }
        }

        // --- stunned --------------------------------------------------------------
        // CStun's countdown owns the duration; sysStatus removes it and moves the
        // character to GetUp, so there is one source of truth for "how long".
        if (isStunState(state.state)) {
            controller.velocity = Vec3{};
            continue;
        }

        // --- Super Strike ---------------------------------------------------------
        if (isSuperState(state.state)) {
            controller.velocity = Vec3{};
            const SuperTuning& st = tuning.super;
            auto* superCharge = w.registry.try_get<CChargeMeter>(entity);

            // Losing the ball mid-cinematic cancels it rather than firing at
            // nothing.
            if (!carrying) {
                w.registry.remove<CSuperMeter>(entity);
                enterState(state, CharState::Idle);
                continue;
            }

            // Held frozen a few ticks at a time for exactly as long as this lasts,
            // so the freeze ends with the meter rather than outliving it.
            freezeWorldFor(w, entity, kSuperFreezeRefreshTicks);

            if (state.state == CharState::SuperWindup) {
                if (state.ticksInState >= st.windupTicks) {
                    w.registry.emplace_or_replace<CSuperMeter>(entity, CSuperMeter{});
                    enterState(state, CharState::SuperMeter);
                }
                continue;
            }

            auto* meter = w.registry.try_get<CSuperMeter>(entity);
            if (!meter) {
                enterState(state, CharState::Idle);
                continue;
            }

            // Cursor sweeps out and back; each sweep costs one click.
            ++meter->elapsed;
            meter->cursor += meter->direction * st.cursorSpeed * kTickDtF;
            if (meter->cursor >= 1.0f) {
                meter->cursor = 1.0f;
                meter->direction = -1.0f;
            } else if (meter->cursor <= 0.0f) {
                meter->cursor = 0.0f;
                meter->direction = 1.0f;
            }

            const bool clicked = input.buffer.hasBufferedPress(Button::Shoot) ||
                                 input.buffer.hasBufferedPress(Button::LobShot);
            if (clicked) {
                input.buffer.consume(Button::Shoot);
                input.buffer.consume(Button::LobShot);

                // Graded twice over: a word for the player and a 0..1 accuracy
                // for the save model, from one shared definition so they can
                // never disagree (core/super_meter.h).
                const SuperMeterResult result = superClickGrade(st, meter->cursor);
                const float accuracy = superClickAccuracy(st, meter->cursor);
                meter->results[meter->clicks] = result;
                meter->clickAt[meter->clicks] = meter->cursor;
                meter->accuracy[meter->clicks] = accuracy;
                ++meter->clicks;
                w.bus.emit(
                    OnSuperStrikeMeter{id, result, meter->clicks, accuracy, meter->cursor});
            }

            const bool timedOut = meter->elapsed >= st.meterTimeoutTicks;
            if (meter->clicks >= 2 || timedOut) {
                // Worst of the two clicks decides the grade, and never clicking is
                // a Fail. The quality the keeper actually reads combines both.
                const SuperMeterResult worst =
                    (meter->clicks < 2)
                        ? SuperMeterResult::Fail
                        : std::max(meter->results[0], meter->results[1]);
                const float quality = superStrikeQuality(meter->accuracy[0], meter->accuracy[1],
                                                         meter->clicks);

                if (superCharge) {
                    superCharge->releasedThisTick = true;
                    superCharge->releasedCharge = 1.0f;
                    superCharge->releasedLofted = false;
                    superCharge->releasedSuper = true;
                    superCharge->superResult = worst;
                    superCharge->superQuality = quality;
                    superCharge->charging = false;
                    superCharge->charge = 0.0f;
                    superCharge->heldTicks = 0;
                }
                w.registry.remove<CSuperMeter>(entity);
                enterState(state, CharState::Shoot);
            }
            continue;
        }

        // --- tackle windows ------------------------------------------------------
        // Windup counts down, then the active window; when the active window
        // closes the character drops into Recover for the whiff cost.
        if (auto* tackle = w.registry.try_get<CTackle>(entity)) {
            if (tackle->windup > 0) {
                --tackle->windup;
            } else if (tackle->active > 0) {
                --tackle->active;
                if (tackle->active == 0) {
                    state.stateArg = tackle->recover;
                    enterState(state, CharState::Recover);
                    w.registry.remove<CTackle>(entity);
                }
            }
        }

        // --- committed states run to completion --------------------------------
        if (isCommitted(state.state)) {
            // Recover's length comes from the tackle that caused it, so a
            // whiffed slide is punished far harder than a whiffed lunge.
            const TickCount duration = state.state == CharState::Recover
                                           ? state.stateArg
                                           : stateDuration(state.state, tuning);
            if (state.ticksInState < duration) {
                // A dodge carries its momentum the whole way. The two tackles
                // each travel for their own tuned window and then stop moving
                // while the move plays out — the ground a tackle covers and the
                // window it can connect in are separate knobs.
                const bool keepsMomentum =
                    state.state == CharState::Dodge ||
                    (state.state == CharState::SlideTackle &&
                     state.ticksInState < tuning.combat.slideTravelTicks) ||
                    (state.state == CharState::TackleHeavy &&
                     state.ticksInState < tuning.combat.heavyLungeTicks);
                if (!keepsMomentum) controller.velocity = Vec3{};
                continue;
            }
            const bool wasGetUp = state.state == CharState::GetUp;
            enterState(state, CharState::Idle);
            if (wasGetUp) {
                // Briefly invulnerable on rising, so a knockdown in a crowd is
                // not an endless loop of being re-hit (DESIGN.md 4.3.3).
                w.registry.get_or_emplace<CIFrames>(entity).remaining =
                    tuning.combat.getUpIFrames;
                w.bus.emit(OnGetUp{id});
            }
        }

        auto* charge = w.registry.try_get<CChargeMeter>(entity);

        // --- charge ------------------------------------------------------------
        // Holding shoot while carrying builds charge; the shot itself fires on
        // release, from sysBallControl, which owns the ball.
        if (charge) {
            charge->releasedThisTick = false;

            // Either shot button charges. A press that lands and lifts inside
            // one tick still counts: the buffered press starts the charge, and
            // the following tick sees the button already up and releases it.
            const bool flatWanted =
                input.frame.isHeld(Button::Shoot) || input.buffer.hasBufferedPress(Button::Shoot);
            const bool loftWanted = input.frame.isHeld(Button::LobShot) ||
                                    input.buffer.hasBufferedPress(Button::LobShot);

            if (carrying && (flatWanted || loftWanted) && !charge->charging) {
                // A lofted press wins a tie, since it is the more specific
                // intent of the two.
                charge->lofted = loftWanted;
                input.buffer.consume(loftWanted ? Button::LobShot : Button::Shoot);
                charge->charging = true;
                charge->heldTicks = 0;
                charge->charge = 0.0f;
                w.bus.emit(OnChargeStart{id});
            }

            if (charge->charging) {
                ++charge->heldTicks;
                const float full = static_cast<float>(std::max<TickCount>(
                    tuning.ball.chargeFullTicks, 1u));
                charge->charge = clampf(static_cast<float>(charge->heldTicks) / full, 0.0f, 1.0f);

                // Holding past full for too long auto-releases weakly, so
                // sitting on a charge is not free (DESIGN.md 4.4).
                const bool overcharged =
                    charge->heldTicks > tuning.ball.chargeFullTicks + tuning.ball.overchargeGraceTicks;
                if (overcharged) {
                    charge->charge = tuning.ball.overchargeReleaseCharge;
                }

                const Button chargedButton =
                    charge->lofted ? Button::LobShot : Button::Shoot;
                // A captain who reaches full charge goes into the Super Strike
                // instead of releasing an ordinary shot.
                if (charge->charge >= 1.0f && carrying && !charge->lofted &&
                    w.registry.all_of<CCaptain>(entity)) {
                    charge->charging = false;
                    charge->releasedThisTick = false;
                    freezeWorldFor(w, entity, kSuperFreezeRefreshTicks);
                    enterState(state, CharState::SuperWindup);
                    w.bus.emit(OnSuperStrikeStart{id, kNoContent});
                    continue;
                }

                if (!input.frame.isHeld(chargedButton) || overcharged || !carrying) {
                    charge->charging = false;
                    // Only a release while still holding the ball is a shot;
                    // losing possession mid-charge just cancels it.
                    if (carrying) {
                        charge->releasedThisTick = true;
                        charge->releasedCharge = charge->charge;
                        charge->releasedLofted = charge->lofted;
                    }
                    charge->charge = 0.0f;
                    charge->heldTicks = 0;
                }
            }
        }

        const bool isCharging = charge && charge->charging;
        if (isCharging) enterState(state, CharState::Charge);

        // --- receiving a pass -----------------------------------------------------
        // A pass is solved to where the receiver stood when it was played, so a
        // receiver who runs moves out of their own pass and it sails behind
        // them. Auto-switch hands the player this character mid-flight, which
        // makes that the natural thing to do — so the state pins them on the
        // spot instead, and they stay where the ball is going.
        const bool incomingPass = ball && ball->mode == BallMode::PassInFlight &&
                                  ball->intendedReceiver == id;
        if (incomingPass) {
            enterState(state, CharState::Receiving);
        } else if (state.state == CharState::Receiving) {
            enterState(state, CharState::Idle);
        }
        const bool receiving = state.state == CharState::Receiving;

        // --- locomotion ---------------------------------------------------------
        const Vec3 facingOfController{detSin(controller.yaw), 0.0f, detCos(controller.yaw)};
        const Vec2 stick = input.frame.move;
        const bool moving = lengthSq(stick) > 0.01f;
        // Sprint belongs to the carrier: turbo is the escape tool of the player
        // with the ball, exactly as the Strikers manual frames it, and an
        // off-ball sprint made pressing turbo feel like nothing because everyone
        // was already doing it. Off the ball the legs are ordinary — the chase
        // is decided by positioning, and carrierSpeedScale still keeps the
        // carrier catchable by a well-placed defender.
        const bool sprinting = input.frame.isHeld(Button::Sprint) && moving && carrying;

        float targetSpeed = 0.0f;
        if (moving) {
            targetSpeed = sprinting ? speedForStat(tuning.movement.sprintSpeed, stats.speed,
                                                   tuning.movement)
                                    : speedForStat(tuning.movement.walkSpeed, stats.speed,
                                                   tuning.movement);
            // Carrying is slower than chasing, so a defender always has a route
            // back into the play; charging is slower still, which is the risk
            // half of the charge loop.
            if (carrying) targetSpeed *= tuning.movement.carrierSpeedScale;

            // Statuses are content (DESIGN.md 6.5), and this is the one thing the
            // engine understands them to do to locomotion. Speed boots are a mod
            // applying a status, not a special case in here.
            if (const auto* statuses = w.registry.try_get<CStatusEffects>(entity)) {
                targetSpeed *= statuses->speedScale();
            }
            if (isCharging) targetSpeed *= tuning.movement.chargeSpeedScale;
            // Zero by default: hold the spot the pass was aimed at.
            if (receiving) targetSpeed *= tuning.movement.receivingMoveScale;
        }

        // stickToWorld encodes the fixed camera's orientation; see input.h.
        const Vec3 desired = stickToWorld(stick) * targetSpeed;
        const Vec3 current = controller.velocity;
        const float rate = (targetSpeed > length(current) ? tuning.movement.acceleration
                                                          : tuning.movement.deceleration);
        const Vec3 delta = desired - current;
        const float maxStep = rate * kTickDtF;
        controller.velocity = (lengthSq(delta) <= maxStep * maxStep)
                                  ? desired
                                  : current + normalized(delta) * maxStep;

        // Turn toward travel at a bounded rate rather than snapping, so a
        // reversal reads as a turn. While receiving, turn to meet the ball
        // instead: the player is pinned but should still be facing the pass,
        // which is also what makes the trap and any one-timer look right.
        float targetYaw = controller.yaw;
        bool wantsTurn = false;
        if (receiving && w.registry.valid(w.ball)) {
            const Vec3 toBall = w.registry.get<CTransform>(w.ball).pos - transformOf(w, entity);
            if (lengthSq(Vec3{toBall.x, 0.0f, toBall.z}) > 1e-3f) {
                targetYaw = yawFromDirection(Vec3{toBall.x, 0.0f, toBall.z});
                wantsTurn = true;
            }
        } else if (moving) {
            targetYaw = yawFromDirection(stickToWorld(stick));
            wantsTurn = true;
        }
        if (wantsTurn) {
            const float maxTurn = tuning.movement.turnRateDegrees * (kPi / 180.0f) * kTickDtF;
            const float diff = angleDelta(controller.yaw, targetYaw);
            controller.yaw += clampf(diff, -maxTurn, maxTurn);
        }

        if (!isCharging && !receiving) {
            if (moving) {
                enterState(state, sprinting ? CharState::Sprint : CharState::Run);
            } else if (state.state == CharState::Run || state.state == CharState::Sprint) {
                enterState(state, CharState::Idle);
            }
        }

        // --- dodge --------------------------------------------------------------
        // Checked after locomotion so the burst uses the facing the player just
        // set, which is what makes a dodge feel directed rather than arbitrary.
        // --- tackling -------------------------------------------------------------
        // Only meaningful without the ball: dispossessing the carrier is the
        // point. Two challenges on two buttons, doing two different jobs — a light
        // slide takes the ball, a heavy takes the player — so which one happens is
        // a decision the player makes rather than a side effect of whether they
        // were holding sprint.
        const bool slidePressed = input.buffer.hasBufferedPress(Button::Slide);
        const bool heavyPressed = input.buffer.hasBufferedPress(Button::Tackle);
        if ((slidePressed || heavyPressed) && !carrying && !receiving) {
            input.buffer.consume(Button::Slide);
            input.buffer.consume(Button::Tackle);
            // And the dodge, because on the GameCube pad the deke and the big hit
            // share Y: off the ball this press was the challenge, and the paired
            // dodge must not fire after it.
            input.buffer.consume(Button::Dodge);
            const CombatTuning& ct = tuning.combat;
            // Both at once resolves to the slide: it is the one with a windup
            // short enough that the press was probably meant for it.
            const bool slide = slidePressed;

            CTackle tackle;
            tackle.slide = slide;
            tackle.windup = slide ? ct.slideWindupTicks : ct.heavyWindupTicks;
            tackle.active = slide ? ct.slideActiveTicks : ct.heavyActiveTicks;
            tackle.recover = slide ? ct.slideRecoverTicks : ct.heavyRecoverTicks;
            tackle.reach = slide ? ct.slideReach : ct.heavyReach;
            w.registry.emplace_or_replace<CTackle>(entity, tackle);

            // Commits to the direction it started in — that commitment is what
            // makes a dodge able to beat it.
            const Vec3 dir = moving ? normalized(stickToWorld(stick)) : facingOfController;
            controller.velocity = dir * (slide ? ct.slideSpeed : ct.heavySpeed);
            controller.yaw = yawFromDirection(dir);

            enterState(state, slide ? CharState::SlideTackle : CharState::TackleHeavy);
            w.bus.emit(OnTackle{id, kNoEntity,
                                slide ? TackleKind::Slide : TackleKind::Heavy, false});
            continue;
        }

        if (input.buffer.hasBufferedPress(Button::Dodge) && !isCharging) {
            input.buffer.consume(Button::Dodge);
            // The other half of the shared-Y reconciliation: with the ball this
            // press was the deke, and the challenge buffered beside it must not
            // fire the moment the ball is lost.
            if (carrying) {
                input.buffer.consume(Button::Tackle);
                input.buffer.consume(Button::Slide);
            }
            const Vec3 dir = moving ? normalized(stickToWorld(stick))
                                    : Vec3{detSin(controller.yaw), 0.0f, detCos(controller.yaw)};
            controller.velocity = dir * tuning.movement.dodgeSpeed;
            enterState(state, CharState::Dodge);
            w.bus.emit(OnDodge{id, kNoEntity});
        }
    }
}

void sysMovement(World& w) {
    // Applies controller velocity through Jolt, which resolves collision with
    // the fence and other characters. Nothing here integrates forces: the
    // controllers are kinematic and their velocity was decided above.
    const Vec3 half = w.arena.halfExtents;

    for (auto [entity, transform, controller] :
         w.registry.view<CTransform, CCharController>().each()) {
        if (w.physics && controller.body != kNoBody) {
            bool blocked = false;
            w.physics->moveCharacter(controller.body, controller.velocity, blocked);
            controller.blocked = blocked;
            transform.pos = w.physics->characterPosition(controller.body);
        } else {
            // No physics world (unit tests): integrate directly and clamp to the
            // arena so behaviour stays sane and bounded.
            transform.pos += controller.velocity * kTickDtF;
            transform.pos.x = clampf(transform.pos.x, -half.x + 0.5f, half.x - 0.5f);
            transform.pos.z = clampf(transform.pos.z, -half.z + 0.5f, half.z - 0.5f);
            transform.pos.y = 0.0f;
        }
        transform.rot = quatFromYaw(controller.yaw);
    }

    // Entities that move without a controller: item pickups, debris, and the
    // Phase 1 drifting debug capsules.
    for (auto [entity, transform, velocity] : w.registry.view<CTransform, CVelocity>().each()) {
        if (w.registry.all_of<CCharController>(entity)) continue;
        transform.pos += velocity.linear * kTickDtF;
        transform.pos.x = clampf(transform.pos.x, -half.x + 0.5f, half.x - 0.5f);
        transform.pos.z = clampf(transform.pos.z, -half.z + 0.5f, half.z - 0.5f);
        if (transform.pos.y < 0.0f) transform.pos.y = 0.0f;
        if (lengthSq(velocity.linear.xz()) > 1e-4f) {
            transform.rot = quatFromYaw(yawFromDirection(velocity.linear));
        }
    }
}

}  // namespace fb
