// Field AI (DESIGN.md 4.8).
//
// Two layers. Positioning is continuous: a role zone plus a ball-relative offset,
// with separation from teammates and a marking assignment. Action selection is
// discrete and utility-based, re-evaluated on a stagger so the cost spreads
// across ticks and the order is fixed.
//
// It writes CPlayerInput and nothing else. That is the whole point of the input
// layer being device-agnostic: the AI is subject to exactly the same state
// machine, tackle frames and pass rules as a human, so nothing it does can be
// impossible for a player, and difficulty cannot smuggle in stat cheats.
//
// Difficulty only degrades decision quality — reaction delay, noise on the
// utility scores, aim error. It never changes the rules, because a game that
// cheats to be hard stops teaching you anything.

#include <algorithm>
#include <cmath>
#include <vector>

#include "footie/sim/ball_trajectory.h"
#include "footie/sim/systems.h"
#include "footie/sim/world.h"

namespace fb {
namespace {

float attackingGoalX(const World& w, TeamId team) {
    return (team == 0) ? w.arena.halfExtents.x : -w.arena.halfExtents.x;
}

// Role positioning as a fraction of the pitch: how far up, and how wide.
struct RoleShape {
    float depth;    // 0 = own goal, 1 = opposing goal
    float across;
    float ballPull; // how strongly this role follows the ball up and down
};

RoleShape shapeFor(Role role) {
    switch (role) {
        case Role::Keeper:   return {0.04f, 0.0f, 0.10f};
        case Role::Defender: return {0.28f, 0.40f, 0.35f};
        case Role::Mid:      return {0.52f, 0.25f, 0.60f};
        case Role::Striker:  return {0.74f, 0.30f, 0.75f};
    }
    return {0.5f, 0.0f, 0.5f};
}

// Where this character should be standing right now.
Vec3 desiredPosition(const World& w, const CTeam& team, const CAIBrain& brain, Vec3 ballPos) {
    const RoleShape shape = shapeFor(team.role);
    const float halfX = w.arena.halfExtents.x;
    const float halfZ = w.arena.halfExtents.z;
    const float sign = (team.team == 0) ? 1.0f : -1.0f;

    // Base slot, then pulled toward the ball's position up the pitch. Zones stop
    // everyone converging on the ball, which is what makes a shape a shape.
    const float baseX = -sign * halfX + sign * shape.depth * (halfX * 2.0f);
    const float pulledX = lerpf(baseX, ballPos.x, shape.ballPull * 0.5f);

    const float side = brain.wideSide >= 0 ? 1.0f : -1.0f;
    const float baseZ = shape.across * halfZ * side;
    const float pulledZ = lerpf(baseZ, ballPos.z, shape.ballPull * 0.6f);

    Vec3 want{pulledX, 0.0f, pulledZ};

    // A striker whose team is on the attack runs at the goal instead of holding
    // shape: this is what creates something to pass to (DESIGN.md 4.8).
    //
    // The run stops short of the keeper's smother zone. Running into it is not a
    // brave attacking move, it is handing over the ball.
    if (brain.makingRun) {
        const float goalX = attackingGoalX(w, team.team);
        const float standOff = (w.tuning.keeper.smotherRadius + 3.0f) / (halfX * 2.0f);
        want.x = lerpf(want.x, goalX * (1.0f - standOff), 0.7f);
        want.z = lerpf(want.z, w.arena.goalHalfWidth * side * 1.1f, 0.5f);
    }

    return Vec3{clampf(want.x, -halfX + 1.0f, halfX - 1.0f), 0.0f,
                clampf(want.z, -halfZ + 1.0f, halfZ - 1.0f)};
}

// Keeps teammates from stacking on the same spot.
Vec3 separation(const World& w, entt::entity self, const CTeam& team, Vec3 pos) {
    Vec3 push{};
    for (auto [other, otherTransform, otherTeam] : w.registry.view<CTransform, CTeam>().each()) {
        if (other == self || otherTeam.team != team.team) continue;
        const Vec3 away = pos - otherTransform.pos;
        const float distance = length(Vec3{away.x, 0.0f, away.z});
        if (distance > 2.5f || distance < 0.01f) continue;
        push += normalized(Vec3{away.x, 0.0f, away.z}) * (2.5f - distance);
    }
    return push;
}

// How close this position is to the keeper the team is attacking. The AI has to
// know about the smother zone, or it dribbles straight into it and hands the
// keeper the ball every single attack.
float distanceToOpposingKeeper(const World& w, TeamId team, Vec3 pos, bool& found) {
    found = false;
    float nearest = 1000.0f;
    for (auto [entity, keeperTransform, keeperTeam] :
         w.registry.view<CTransform, CTeam>().each()) {
        if (keeperTeam.team == team || keeperTeam.role != Role::Keeper) continue;
        found = true;
        nearest = std::min(nearest, distance(pos, keeperTransform.pos));
    }
    return nearest;
}

struct Decision {
    AIAction action = AIAction::ReturnToZone;
    EntityId target = kNoEntity;
    float score = 0.0f;
};

// Utility scoring. Each consideration is a plain multiplier so the reason a
// choice was made stays readable, which matters a lot when the AI does something
// baffling and needs diagnosing.
void scoreActions(World& w, entt::entity self, const CTeam& team, const CAIBrain& brain,
                  Vec3 pos, const CBall& ball, Vec3 ballPos,
                  std::vector<Decision>& options) {
    options.clear();
    const float halfX = w.arena.halfExtents.x;
    const float goalX = attackingGoalX(w, team.team);
    const EntityId selfId = World::toId(self);
    const bool carrying = ball.mode == BallMode::Carried && ball.carrier == selfId;

    Pcg32& rng = w.rng.stream(RngStream::Ai);
    // Difficulty is noise on the scores, not a change to the options.
    const float noise = brain.difficultyNoise;
    const auto jitter = [&]() { return 1.0f + rng.rangeFloat(-noise, noise); };

    if (carrying) {
        const float distanceToGoal = std::abs(goalX - pos.x);
        const float angle = 1.0f - clampf(std::abs(pos.z) / w.arena.halfExtents.z, 0.0f, 1.0f);

        // Shoot: close, and with some angle on the goal.
        float shootFit = clampf(1.0f - distanceToGoal / (halfX * 1.1f), 0.0f, 1.0f);

        // Getting inside the keeper's smother range loses the ball outright, so
        // the edge of that zone is the moment to shoot rather than take another
        // touch. Urgency ramps up as the zone approaches.
        bool keeperFound = false;
        const float toKeeper = distanceToOpposingKeeper(w, team.team, pos, keeperFound);
        const float smotherEdge = w.tuning.keeper.smotherRadius;
        const float dangerBand = smotherEdge + 3.0f;
        const float danger =
            keeperFound ? clampf(1.0f - (toKeeper - smotherEdge) / 3.0f, 0.0f, 1.0f) : 0.0f;
        shootFit = clampf(shootFit + danger * 0.8f, 0.0f, 1.4f);

        options.push_back({AIAction::Shoot, kNoEntity,
                           shootFit * shootFit * (0.4f + angle * 0.6f) * jitter()});

        // Pass: score every teammate on how much better off they would be.
        for (auto [other, otherTransform, otherTeam] :
             w.registry.view<CTransform, CTeam>().each()) {
            if (other == self || otherTeam.team != team.team) continue;
            if (otherTeam.role == Role::Keeper) continue;

            const float advance = ((otherTransform.pos.x - pos.x) * (team.team == 0 ? 1.0f : -1.0f)) /
                                  (halfX * 2.0f);
            const float lane = w.physics ? (w.physics->sweepSphere(pos + Vec3{0.0f, 0.5f, 0.0f},
                                                                  otherTransform.pos +
                                                                      Vec3{0.0f, 0.5f, 0.0f},
                                                                  0.3f)
                                                .hit
                                                ? 0.25f
                                                : 1.0f)
                                         : 1.0f;
            const float range =
                1.0f - clampf(distance(pos, otherTransform.pos) / (halfX * 1.5f), 0.0f, 1.0f);

            float score = (0.35f + advance) * lane * (0.5f + range * 0.5f);

            // A teammate with an open Perfect Pass window is close to a
            // must-pass: it is the team-play scoring route (DESIGN.md 4.5).
            if (const auto* window = w.registry.try_get<CPerfectWindow>(other)) {
                if (window->active && w.tick <= window->expiresTick) score += 0.9f;
            }
            options.push_back({AIAction::Pass, World::toId(other), score * jitter()});
        }

        // Dribble: always available, so there is never nothing to do — but
        // dribbling *into* the keeper is just donating possession.
        const float dribbleFit = 0.45f * (1.0f - danger * 0.9f);
        options.push_back({AIAction::Dribble, kNoEntity, dribbleFit * jitter()});
        (void)dangerBand;
    } else {
        // Off the ball. Challenge the carrier if they are an opponent and near.
        if (ball.mode == BallMode::Carried) {
            const entt::entity carrier = World::fromId(ball.carrier);
            if (w.registry.valid(carrier)) {
                const auto* carrierTeam = w.registry.try_get<CTeam>(carrier);
                if (carrierTeam && carrierTeam->team != team.team) {
                    const float range = distance(pos, w.registry.get<CTransform>(carrier).pos);
                    const float closeness = 1.0f - clampf(range / 6.0f, 0.0f, 1.0f);

                    // Interrupting a charge scores very highly — that is the read
                    // that makes charging risky (DESIGN.md 4.3).
                    float score = closeness * closeness * 1.1f;
                    if (const auto* charge = w.registry.try_get<CChargeMeter>(carrier)) {
                        if (charge->charging) score += 0.8f;
                    }
                    options.push_back({AIAction::Tackle, World::toId(carrier), score * jitter()});
                }
            }
        }

        // Chase a loose ball.
        if (ball.mode == BallMode::Free) {
            const float range = 1.0f - clampf(distance(pos, ballPos) / (halfX * 1.2f), 0.0f, 1.0f);
            options.push_back({AIAction::ChaseBall, kNoEntity, range * range * 1.2f * jitter()});
        }

        // Make a run when our team has the ball and we are a forward.
        const bool teamHasBall = ball.mode == BallMode::Carried &&
                                 ball.lastTouchTeam == team.team;
        if (teamHasBall && team.role != Role::Defender) {
            options.push_back({AIAction::MakeRun, kNoEntity, 0.7f * jitter()});
        }

        options.push_back({AIAction::ReturnToZone, kNoEntity, 0.4f * jitter()});
    }

    // Deterministic ordering, so an exact score tie cannot depend on iteration
    // order.
    std::stable_sort(options.begin(), options.end(), [](const Decision& a, const Decision& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.target < b.target;
    });
}

}  // namespace

void sysAI(World& w) {
    if (!w.registry.valid(w.ball)) return;
    const auto* ball = w.registry.try_get<CBall>(w.ball);
    const auto* ballTransform = w.registry.try_get<CTransform>(w.ball);
    if (!ball || !ballTransform) return;

    const Vec3 ballPos = ballTransform->pos;

    for (auto [entity, brain, team, transform, input] :
         w.registry.view<CAIBrain, CTeam, CTransform, CPlayerInput>().each()) {
        // Keepers have their own brain, and a human has taken this character over.
        if (w.registry.all_of<CKeeper>(entity)) continue;
        if (w.registry.all_of<CHumanControlled>(entity)) continue;
        if (w.registry.all_of<CHitstop>(entity) || w.registry.all_of<CStun>(entity)) continue;

        const EntityId selfId = World::toId(entity);

        // Re-decide on a stagger keyed to the entity id, so the cost is spread
        // across ticks and the schedule is identical every run.
        const bool dueToDecide =
            ((w.tick + selfId) % std::max<TickCount>(brain.decideIntervalTicks, 1)) == 0;
        if (brain.reactionDelay > 0) {
            --brain.reactionDelay;
        } else if (dueToDecide) {
            static thread_local std::vector<Decision> options;
            scoreActions(w, entity, team, brain, transform.pos, *ball, ballPos, options);

            if (!options.empty()) {
                const Decision& best = options.front();

                // Hysteresis has to compare like with like: the incumbent is
                // re-scored in *this* situation rather than trusting the score it
                // had when it was chosen. Comparing against a stale score latches
                // the AI onto whatever it picked first — a carrier kept "chasing"
                // the ball it was already holding and stood still with it for the
                // entire match.
                float incumbent = -1.0f;
                for (const Decision& option : options) {
                    if (option.action == brain.action && option.target == brain.actionTarget) {
                        incumbent = option.score;
                        break;
                    }
                }

                // An option that is no longer available at all (incumbent < 0)
                // must be dropped immediately, not defended by a margin.
                const bool switchNow = incumbent < 0.0f || best.score > incumbent + 0.1f;
                if (switchNow) {
                    brain.action = best.action;
                    brain.actionTarget = best.target;
                    brain.actionScore = best.score;
                } else {
                    brain.actionScore = incumbent;
                }
            }
            brain.makingRun = brain.action == AIAction::MakeRun;
        }

        const std::uint32_t previousHeld = input.frame.held;
        InputFrame frame;

        // Belt and braces against a stale action outliving the situation that
        // justified it: carrying the ball and "chasing" it means standing still.
        const bool carryingNow = ball->mode == BallMode::Carried && ball->carrier == selfId;
        if (carryingNow && (brain.action == AIAction::ChaseBall ||
                            brain.action == AIAction::Tackle ||
                            brain.action == AIAction::MakeRun ||
                            brain.action == AIAction::ReturnToZone)) {
            brain.action = AIAction::Dribble;
        }
        if (!carryingNow && (brain.action == AIAction::Shoot || brain.action == AIAction::Pass ||
                             brain.action == AIAction::Dribble)) {
            brain.action = ball->mode == BallMode::Free ? AIAction::ChaseBall
                                                       : AIAction::ReturnToZone;
        }

        // --- turn the chosen action into input --------------------------------
        Vec3 moveTarget = desiredPosition(w, team, brain, ballPos);

        switch (brain.action) {
            case AIAction::ChaseBall:
                moveTarget = ballPos;
                break;

            case AIAction::Tackle: {
                const entt::entity target = World::fromId(brain.actionTarget);
                if (w.registry.valid(target)) {
                    const Vec3 targetPos = w.registry.get<CTransform>(target).pos;
                    moveTarget = targetPos;
                    const float range = distance(transform.pos, targetPos);
                    if (range < 2.0f && brain.actionCooldown == 0) {
                        frame.held |= bit(Button::Tackle);
                        // Sprinting into a challenge slides; only commit to that
                        // from a distance, since a whiffed slide is expensive.
                        if (range > 1.3f) frame.held |= bit(Button::Sprint);
                        brain.actionCooldown = 40;
                    }
                }
                break;
            }

            case AIAction::Shoot:
                // Aim, then release: the shot fires on release like a human's.
                if (brain.actionCooldown == 0) {
                    frame.held |= bit(Button::Shoot);
                    if (brain.shotHeldTicks++ > 25) {
                        frame.held &= ~bit(Button::Shoot);
                        brain.shotHeldTicks = 0;
                        brain.actionCooldown = 45;
                    }
                }
                moveTarget = Vec3{attackingGoalX(w, team.team), 0.0f, transform.pos.z * 0.5f};
                break;

            case AIAction::Pass: {
                const entt::entity target = World::fromId(brain.actionTarget);
                if (w.registry.valid(target) && brain.actionCooldown == 0) {
                    const Vec3 targetPos = w.registry.get<CTransform>(target).pos;
                    // Pass-lead error is a difficulty knob: a weaker AI aims at
                    // where the receiver is rather than where they will be.
                    Pcg32& rng = w.rng.stream(RngStream::Ai);
                    const Vec3 aim = targetPos - transform.pos +
                                     Vec3{rng.rangeFloat(-brain.aimError, brain.aimError), 0.0f,
                                          rng.rangeFloat(-brain.aimError, brain.aimError)};
                    frame.move = Vec2{normalized(aim).x, -normalized(aim).z};
                    frame.held |= bit(Button::Pass);
                    brain.actionCooldown = 30;
                }
                break;
            }

            case AIAction::Dribble: {
                // Carry toward goal, but pull up at the edge of the smother zone.
                const float goalX = attackingGoalX(w, team.team);
                const float standOff = w.tuning.keeper.smotherRadius + 3.5f;
                const float sign = goalX >= 0.0f ? 1.0f : -1.0f;
                moveTarget = Vec3{goalX - sign * standOff, 0.0f, transform.pos.z * 0.7f};
                break;
            }

            case AIAction::MakeRun:
            case AIAction::ReturnToZone:
                break;
        }

        if (brain.actionCooldown > 0) --brain.actionCooldown;

        // --- movement ----------------------------------------------------------
        // A pass already set the stick to aim; otherwise steer toward the target.
        if (lengthSq(frame.move) < 0.01f) {
            const Vec3 steer = (moveTarget - transform.pos) +
                               separation(w, entity, team, transform.pos);
            const Vec3 flat{steer.x, 0.0f, steer.z};
            if (lengthSq(flat) > 0.25f) {
                frame.move = Vec2{normalized(flat).x, -normalized(flat).z};
                if (length(flat) > 6.0f) frame.held |= bit(Button::Sprint);
            }
        }

        frame.deriveEdges(previousHeld);
        input.frame = frame;
        input.buffer.update(frame);
    }
}

}  // namespace fb
