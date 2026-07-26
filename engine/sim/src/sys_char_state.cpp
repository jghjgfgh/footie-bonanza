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
            return true;
        default:
            return false;
    }
}

TickCount stateDuration(CharState state, const TuningTables& tuning) {
    switch (state) {
        case CharState::Dodge:    return tuning.movement.dodgeTicks;
        case CharState::Pass:     return 8;
        case CharState::Lob:      return 8;
        case CharState::Shoot:    return 10;
        case CharState::Trapping: return tuning.ball.trappingTicks;
        default:                  return 0;
    }
}

Vec3 transformOf(const World& w, entt::entity e) {
    if (const auto* t = w.registry.try_get<CTransform>(e)) return t->pos;
    return Vec3{};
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

        // --- committed states run to completion --------------------------------
        if (isCommitted(state.state)) {
            const TickCount duration = stateDuration(state.state, tuning);
            if (state.ticksInState < duration) {
                // Dodge keeps its burst velocity; the other committed states
                // plant the character.
                if (state.state == CharState::Dodge) {
                    controller.velocity = controller.velocity;
                } else {
                    controller.velocity = Vec3{};
                }
                continue;
            }
            enterState(state, CharState::Idle);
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
        const Vec2 stick = input.frame.move;
        const bool moving = lengthSq(stick) > 0.01f;
        const bool sprinting = input.frame.isHeld(Button::Sprint) && moving && !carrying;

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
        if (input.buffer.hasBufferedPress(Button::Dodge) && !isCharging) {
            input.buffer.consume(Button::Dodge);
            const Vec3 dir = moving ? normalized(stickToWorld(stick))
                                    : Vec3{std::sin(controller.yaw), 0.0f, std::cos(controller.yaw)};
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
