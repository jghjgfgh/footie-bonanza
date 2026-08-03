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

// Where the ball is heading: its current position, or where a pass or shot is
// going to land. Chasing where the ball *was* during a two-second lob is how a
// team ends up jogging after it.
Vec3 ballDestination(const CBall& ball, Vec3 ballPos) {
    if (ball.mode == BallMode::PassInFlight || ball.mode == BallMode::ShotInFlight) {
        return ball.trajectory.end;
    }
    return ballPos;
}

// This player's rank among teammates by distance to the ball, 0 being nearest.
//
// Chasing has to be decided by who is *closest*, not by absolute distance.
// Scoring it on distance alone meant a loose ball 12m away scored below simply
// holding position, so nobody went for it and the whole team stood still while
// the ball sat there.
int chaseRank(const World& w, entt::entity self, const CTeam& team, Vec3 target) {
    const float mine = distance(w.registry.get<CTransform>(self).pos, target);
    int rank = 0;
    for (auto [other, transform, otherTeam] : w.registry.view<CTransform, CTeam>().each()) {
        if (other == self || otherTeam.team != team.team) continue;
        if (otherTeam.role == Role::Keeper) continue;
        const float theirs = distance(transform.pos, target);
        // Ties broken by id so the ranking is stable rather than flickering
        // between two equidistant players.
        if (theirs < mine || (theirs == mine && World::toId(other) < World::toId(self))) ++rank;
    }
    return rank;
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

// The same difficulty noise scoreActions applies, reachable from the main loop.
float jitterFor(World& w, const AIDifficulty& diff) {
    return 1.0f + w.rng.stream(RngStream::Ai).rangeFloat(-diff.utilityNoise, diff.utilityNoise);
}

// Utility scoring. Each consideration is a plain multiplier so the reason a
// choice was made stays readable, which matters a lot when the AI does something
// baffling and needs diagnosing.
void scoreActions(World& w, entt::entity self, const CTeam& team, Vec3 pos, const CBall& ball,
                  Vec3 ballPos, AIAction currentAction, EntityId currentTarget,
                  std::vector<Decision>& options) {
    options.clear();
    const float halfX = w.arena.halfExtents.x;
    const float goalX = attackingGoalX(w, team.team);
    const EntityId selfId = World::toId(self);
    const bool carrying = ball.mode == BallMode::Carried && ball.carrier == selfId;

    const AIDifficulty& diff = w.difficulty();

    Pcg32& rng = w.rng.stream(RngStream::Ai);
    // Difficulty is noise on the scores, not a change to the options.
    const auto jitter = [&]() {
        return 1.0f + rng.rangeFloat(-diff.utilityNoise, diff.utilityNoise);
    };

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

        // A captain has a Super Strike in his boots and nobody else does, so he
        // is readier to take the shot on. Without this the decision is blind to
        // who is holding the ball, and the game's headline mechanic comes down to
        // whether the one captain in four outfielders happened to be the man in
        // range.
        const float captainAppetite = w.registry.all_of<CCaptain>(self) ? 1.35f : 1.0f;
        options.push_back({AIAction::Shoot, kNoEntity,
                           shootFit * shootFit * (0.4f + angle * 0.6f) * captainAppetite *
                               jitter()});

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
        // Off the ball. Press an opposing carrier.
        //
        // Scored by who is *nearest*, not by absolute distance. Scoring on
        // distance alone meant the utility hit zero beyond about six metres, so
        // nobody left their zone and the defending team just watched the carrier
        // from across the pitch — which is what "all the AI stopped moving"
        // actually looked like.
        if (ball.mode == BallMode::Carried) {
            const entt::entity carrier = World::fromId(ball.carrier);
            if (w.registry.valid(carrier)) {
                const auto* carrierTeam = w.registry.try_get<CTeam>(carrier);
                if (carrierTeam && carrierTeam->team != team.team) {
                    const Vec3 carrierPos = w.registry.get<CTransform>(carrier).pos;
                    const int rank = chaseRank(w, self, team, carrierPos);

                    // Nearest commits, second covers loosely, the rest hold
                    // shape — how hard, per difficulty. At 1.25/0.65 the whole
                    // team converged and a match produced 200 tackles and four
                    // shots, because no attack survived to reach a shooting
                    // position; the levels are pitched below that.
                    float score = rank == 0 ? diff.pressNearest
                                  : rank == 1 ? diff.pressSecond
                                              : diff.pressOther;

                    // Interrupting a charge is worth breaking shape for: that
                    // read is what makes charging risky (DESIGN.md 4.3).
                    if (const auto* charge = w.registry.try_get<CChargeMeter>(carrier)) {
                        if (charge->charging) score += 0.8f;
                    }
                    // Defending your own goal matters more than pressing in the
                    // opposition half.
                    const float ownGoalX = attackingGoalX(w, team.team == 0 ? 1 : 0);
                    const float threat =
                        1.0f - clampf(std::abs(carrierPos.x - ownGoalX) / (halfX * 2.0f), 0.0f,
                                      1.0f);
                    score *= 0.75f + threat * 0.5f;

                    options.push_back({AIAction::Tackle, World::toId(carrier), score * jitter()});

                    // The deliberate off-ball hit. Fouls are the item economy's
                    // tap — flattening a non-carrier hands the victim's team a
                    // pickup — and in human-vs-AI play nobody ever opened it:
                    // the AI pressed the carrier, the human tackled the
                    // carrier, and items existed only on paper. So harder
                    // levels foul, occasionally and deliberately, giving the
                    // powerup away like the original's AI did. Chance-gated
                    // per decision window; once adopted the option keeps being
                    // offered, so the approach can actually finish rather than
                    // dissolving at the next reconsideration. Scored below a
                    // committed press: the nearest defender keeps pressing,
                    // and it is the cover man who does the dirty work.
                    if (diff.allowTackle && diff.offBallFoulChance > 0.0f) {
                        entt::entity mark = entt::null;
                        float nearest = 3.5f * 3.5f;
                        for (auto [other, otherTransform, otherTeam, otherState] :
                             w.registry.view<CTransform, CTeam, CCharState>().each()) {
                            if (otherTeam.team == team.team || other == carrier) continue;
                            if (otherTeam.role == Role::Keeper) continue;
                            if (w.registry.any_of<CStun, CIFrames>(other)) continue;
                            const float gapSq = lengthSq(otherTransform.pos - pos);
                            if (gapSq < nearest) {
                                nearest = gapSq;
                                mark = other;
                            }
                        }
                        if (mark != entt::null) {
                            const EntityId markId = World::toId(mark);
                            const bool committed = currentAction == AIAction::Tackle &&
                                                   currentTarget == markId;
                            if (committed ||
                                rng.rangeFloat(0.0f, 1.0f) < diff.offBallFoulChance) {
                                options.push_back({AIAction::Tackle, markId, 0.55f * jitter()});
                            }
                        }
                    }
                }
            }
        }

        // Go for a ball nobody owns — loose, or in flight to nobody in
        // particular. Previously there was no chase option at all while the ball
        // was travelling, so every pass sent the entire field passive for the
        // duration of its flight.
        const bool contestable =
            ball.mode == BallMode::Free ||
            ((ball.mode == BallMode::PassInFlight || ball.mode == BallMode::ShotInFlight) &&
             ball.intendedReceiver == kNoEntity);

        if (contestable) {
            const Vec3 target = ballDestination(ball, ballPos);
            const int rank = chaseRank(w, self, team, target);
            // The nearest player commits; the second hedges; the rest hold shape,
            // or the whole team abandons its positions to chase one ball.
            const float commitment = rank == 0 ? diff.chaseNearest
                                     : rank == 1 ? diff.chaseSecond
                                                 : diff.chaseOther;
            options.push_back({AIAction::ChaseBall, kNoEntity, commitment * jitter()});
        }

        // Make a run when our team has the ball and we are a forward.
        const bool teamHasBall = ball.mode == BallMode::Carried &&
                                 ball.lastTouchTeam == team.team;
        if (teamHasBall && team.role != Role::Defender) {
            options.push_back({AIAction::MakeRun, kNoEntity, 0.7f * jitter()});
        }

        // Go and get an item, if there is one and both hands are empty. Scored
        // below pressing and chasing on purpose: leaving the ball to fetch a
        // powerup is what a losing team does, and the nearest chaser has already
        // committed anyway (its chase score is far higher than this).
        if (team.team < 2 && w.teamItems[team.team].count == 0) {
            EntityId nearestPickup = kNoEntity;
            float nearestDistance = 0.0f;
            for (auto [pickupEntity, pickup, pickupTransform] :
                 w.registry.view<CItemPickup, CTransform>().each()) {
                const float d = distance(pos, pickupTransform.pos);
                if (nearestPickup != kNoEntity && d >= nearestDistance) continue;
                nearestPickup = World::toId(pickupEntity);
                nearestDistance = d;
            }
            if (nearestPickup != kNoEntity) {
                // Worth crossing half a pitch for, not the whole one.
                const float appeal = clampf(1.0f - nearestDistance / (halfX * 1.2f), 0.0f, 1.0f);
                options.push_back({AIAction::CollectItem, nearestPickup, 0.55f * appeal * jitter()});
            }
        }

        options.push_back({AIAction::ReturnToZone, kNoEntity, 0.4f * jitter()});
        (void)selfId;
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
        // A slot whose player has gone is the AI's to play, so the component alone
        // is not the test any more.
        if (const auto* human = w.registry.try_get<CHumanControlled>(entity);
            human != nullptr && !human->aiDriven) {
            continue;
        }
        if (w.registry.all_of<CHitstop>(entity) || w.registry.all_of<CStun>(entity)) continue;

        const EntityId selfId = World::toId(entity);

        // Re-decide on a stagger keyed to the entity id, so the cost is spread
        // across ticks and the schedule is identical every run.
        //
        // Except while winding up a shot. A charge takes fifty ticks and the AI
        // reconsiders every ten, so it abandoned the wind-up four times out of five
        // and never got near a full charge: one shot in two hundred and sixty
        // arrived fully charged, and a Super Strike — which needs a captain at full
        // charge — was therefore unreachable. A player who starts winding up commits
        // to it, and so does this.
        const bool windingUp = brain.action == AIAction::Shoot && brain.shotHeldTicks > 0 &&
                               w.registry.all_of<CChargeMeter>(entity);
        const bool dueToDecide =
            !windingUp &&
            ((w.tick + selfId) % std::max<TickCount>(brain.decideIntervalTicks, 1)) == 0;
        if (brain.reactionDelay > 0) --brain.reactionDelay;

        if (dueToDecide) {
            static thread_local std::vector<Decision> options;
            scoreActions(w, entity, team, transform.pos, *ball, ballPos, brain.action,
                         brain.actionTarget, options);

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
                // must be dropped immediately, not defended by a margin — and not
                // held back by a reaction delay either, since continuing to run an
                // impossible plan is a freeze, not slow reflexes.
                const bool lost = incumbent < 0.0f;
                const bool better = best.score > incumbent + 0.1f;

                const auto adopt = [&]() {
                    brain.action = best.action;
                    brain.actionTarget = best.target;
                    brain.actionScore = best.score;
                    brain.reactionDelay = 0;
                    brain.reactionPending = false;
                };

                if (lost) {
                    adopt();
                } else if (!better) {
                    brain.actionScore = incumbent;
                    brain.reactionPending = false;
                } else if (brain.reactionPending) {
                    // Waiting out the delay. Adopt only once it has run down, and
                    // adopt whatever is best *then* rather than the option that
                    // armed it, so a slow AI is late but never acting on a plan
                    // the situation has already invalidated.
                    if (brain.reactionDelay == 0) {
                        adopt();
                    } else {
                        brain.actionScore = incumbent;
                    }
                } else {
                    // A better idea has appeared. A weaker AI takes time to notice
                    // it and keeps doing the old thing meanwhile — decision quality,
                    // never a change to what it is allowed to do (DESIGN.md 4.8).
                    const TickCount delay = w.difficulty().reactionDelayTicks;
                    if (delay == 0) {
                        adopt();
                    } else {
                        brain.reactionDelay = delay;
                        brain.reactionPending = true;
                        brain.actionScore = incumbent;
                    }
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

        // --- shoot it first time ----------------------------------------------
        //
        // Deciding to strike a pass without taking it down is not one of the
        // actions, and it cannot be: it has to be answered while the ball is in
        // the air, by the man it is travelling to, who is meanwhile still running
        // onto it. So it sits outside the action entirely and only asks two
        // questions — is this coming to me, and am I somewhere worth hitting it
        // from.
        //
        // The one-timer is armed by a press rather than a hold (a held shoot
        // button must not silently commit a receiver), so holding the button from
        // here gives exactly the one rising edge it wants, and holding it costs
        // nothing if the shot never arms.
        //
        // Until this existed the mechanic was unreachable in play: a first-time
        // shot has its own trajectory, its own keeper save penalty and its own
        // effect on screen, and no AI had ever hit one.
        if (ball->mode == BallMode::PassInFlight && ball->intendedReceiver == selfId &&
            ball->oneTimerArmedBy == kNoEntity) {
            const float goalX = attackingGoalX(w, team.team);
            const Vec3 arrival = ball->trajectory.end;
            const float range = std::abs(goalX - arrival.x);
            const float wide = std::abs(arrival.z) / w.arena.halfExtents.z;

            // Worth hitting from: inside shooting range and not off by the
            // corner flag, where a first-time shot is a wasted possession.
            if (range < w.arena.halfExtents.x * 0.55f && wide < 0.72f) {
                // Whether this level can read a ball onto its boot. Rolled once
                // per pass, not once per tick: keyed on trajTick — which counts
                // *elapsed* ticks — it was a fresh roll every tick of the flight,
                // so a 15% chance came up over a twenty-tick pass 96% of the time
                // and the difficulty knob did nothing. The tick the pass began is
                // the constant that identifies it.
                const TickCount passBeganAt = w.tick - ball->trajTick;
                Pcg32 roll(w.rng.seed() ^ (static_cast<std::uint64_t>(selfId) << 32) ^
                           static_cast<std::uint64_t>(passBeganAt));
                if (roll.chance(w.difficulty().oneTimerChance)) {
                    frame.held |= bit(Button::Shoot);
                }
            }
        }

        // --- turn the chosen action into input --------------------------------
        Vec3 moveTarget = desiredPosition(w, team, brain, ballPos);

        switch (brain.action) {
            case AIAction::ChaseBall:
                // Head for where the ball is going, not where it is.
                moveTarget = ballDestination(*ball, ballPos);
                break;

            case AIAction::Tackle: {
                const entt::entity target = World::fromId(brain.actionTarget);
                if (w.registry.valid(target)) {
                    const Vec3 targetPos = w.registry.get<CTransform>(target).pos;
                    moveTarget = targetPos;
                    const float range = distance(transform.pos, targetPos);
                    // Close down first, challenge second. A longer cooldown than
                    // the tackle's own recovery keeps a presser from simply
                    // mashing challenges until one lands.
                    const AIDifficulty& diff = w.difficulty();
                    if (diff.allowTackle && range < 1.7f && brain.tackleCooldown == 0) {
                        // Two challenges, picked for the job. A player charging a
                        // shot has to be put on the floor, and so does one close
                        // enough that the slide's reach is wasted; otherwise slide,
                        // because winning the ball cleanly beats a scramble.
                        const auto* victimCharge = w.registry.try_get<CChargeMeter>(target);
                        const bool putDown =
                            (victimCharge && victimCharge->charging) || range < 1.15f;
                        frame.held |= bit(putDown ? Button::Tackle : Button::Slide);
                        brain.tackleCooldown = diff.tackleCooldownTicks;
                    }
                }
                break;
            }

            case AIAction::Shoot: {
                // Aim, then release: the shot fires on release like a human's.
                //
                // How long to hold is the decision that matters, and it used to be
                // twenty-five ticks, always. A full charge takes fifty, so the AI
                // could not reach one — every shot it took was a half-charged one,
                // and a Super Strike, which requires a captain at *full* charge, was
                // unreachable by any AI player in any situation. Across a hundred
                // and forty AI matches the headline mechanic of the game fired
                // exactly zero times.
                //
                // So the hold is now a judgement: how long is there before somebody
                // arrives. Under pressure, get it away; in space, wind up; and a
                // captain in space winds all the way up, which is what a Super
                // Strike is for.
                // Decided once, when the wind-up starts, and then committed to.
                // Judging it afresh every tick meant a player who began a shot
                // with space and was closed down while winding up dropped
                // straight back to the hurried hold and released whatever he had
                // — so under real pressure no charge ever completed, and a Super
                // Strike needs a *full* one.
                if (brain.shotHeldTicks == 0) {
                    const bool captain = w.registry.all_of<CCaptain>(entity);
                    float nearestEnemy = 1e9f;
                    for (auto [other, otherTeam, otherTransform] :
                         w.registry.view<const CTeam, const CTransform>().each()) {
                        if (otherTeam.team == team.team) continue;
                        if (otherTeam.role == Role::Keeper) continue;
                        nearestEnemy =
                            std::min(nearestEnemy, length(otherTransform.pos - transform.pos));
                    }

                    // The thresholds are close in because the pitch is: ten
                    // outfield players in forty metres by twenty-six means three
                    // metres of space is a lot of space, and asking for five was
                    // asking for a situation that does not arise.
                    const TickCount full = w.tuning.ball.chargeFullTicks;
                    brain.shotHoldTicks = 20;                        // someone is on me
                    if (nearestEnemy > 1.8f) brain.shotHoldTicks = full * 3 / 4;
                    if (nearestEnemy > 2.6f) brain.shotHoldTicks = full + 2;
                    // A captain backs himself, and needs less room to decide to,
                    // because a full charge is worth more in his boots.
                    if (captain && nearestEnemy > 1.3f) brain.shotHoldTicks = full + 2;

                    // Reaching full charge is not just a hard shot for a captain,
                    // it is the Super Strike — so for him this is the read that
                    // decides it, and reading it is the skill. It has to sit after
                    // the rules above rather than inside the captain's own branch:
                    // "in space, wind all the way up" already grants a full charge
                    // on its own, so gating only the captain's clause gated
                    // nothing, and a level set to commit four times in a hundred
                    // still produced five Super Strikes a match.
                    if (captain && brain.shotHoldTicks >= full) {
                        Pcg32 read(w.rng.seed() ^ (static_cast<std::uint64_t>(selfId) << 40) ^
                                   static_cast<std::uint64_t>(w.tick));
                        if (!read.chance(w.difficulty().fullChargeChance)) {
                            brain.shotHoldTicks = full * 3 / 4;
                        }
                    }
                }
                const TickCount hold = brain.shotHoldTicks;

                if (brain.actionCooldown == 0) {
                    frame.held |= bit(Button::Shoot);
                    if (brain.shotHeldTicks++ > hold) {
                        frame.held &= ~bit(Button::Shoot);
                        brain.shotHeldTicks = 0;
                        brain.actionCooldown = w.difficulty().ballActionCooldownTicks;
                    }
                }
                moveTarget = Vec3{attackingGoalX(w, team.team), 0.0f, transform.pos.z * 0.5f};
                break;
            }

            case AIAction::Pass: {
                const entt::entity target = World::fromId(brain.actionTarget);
                if (w.registry.valid(target) && brain.actionCooldown == 0) {
                    const Vec3 targetPos = w.registry.get<CTransform>(target).pos;
                    // Pass-lead error is a difficulty knob: a weaker AI aims at
                    // where the receiver is rather than where they will be.
                    Pcg32& rng = w.rng.stream(RngStream::Ai);
                    const float aimError = w.difficulty().aimError;
                    const Vec3 aim = targetPos - transform.pos +
                                     Vec3{rng.rangeFloat(-aimError, aimError), 0.0f,
                                          rng.rangeFloat(-aimError, aimError)};
                    frame.move = Vec2{normalized(aim).x, -normalized(aim).z};
                    frame.held |= bit(Button::Pass);
                    brain.actionCooldown = w.difficulty().ballActionCooldownTicks * 2 / 3;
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

            case AIAction::CollectItem: {
                const entt::entity pickup = World::fromId(brain.actionTarget);
                if (w.registry.valid(pickup) && w.registry.all_of<CItemPickup>(pickup)) {
                    moveTarget = w.registry.get<CTransform>(pickup).pos;
                }
                break;
            }

            case AIAction::MakeRun:
            case AIAction::ReturnToZone:
                break;
        }

        if (brain.actionCooldown > 0) --brain.actionCooldown;
        if (brain.tackleCooldown > 0) --brain.tackleCooldown;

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

        // Using an item is decided outside the action system: it is a thing you do
        // *while* doing something else, not instead of it. How much the AI wants to
        // is the item's own opinion (its ai_utility hook), with an engine fallback
        // for items that do not care to have one.
        if (team.team < 2 && !teamHasHuman(w, team.team) &&
            w.teamItems[team.team].count > 0 && brain.itemCooldown == 0) {
            float utility =
                w.mods ? w.mods->itemUtility(w, selfId, w.teamItems[team.team].activeItem())
                       : -1.0f;
            if (utility < 0.0f) {
                // No opinion: use it when there is something to use it on, which is
                // the least surprising default.
                const float toEnemyGoal = std::abs(attackingGoalX(w, team.team) - transform.pos.x);
                utility = toEnemyGoal < w.arena.halfExtents.x ? 0.6f : 0.2f;
            }
            // The noise is the same difficulty knob as everywhere else, so a weaker
            // AI wastes items at bad moments rather than being denied them.
            if (utility * jitterFor(w, w.difficulty()) > 0.5f) {
                frame.held |= bit(Button::UseItem);
                brain.itemCooldown = 30;
            }
        }
        if (brain.itemCooldown > 0) --brain.itemCooldown;

        // --- the Super Strike meter -------------------------------------------
        //
        // Two timed clicks on a sweeping cursor, and the AI holds the shoot
        // button rather than tapping it — so left alone it would arrive at the
        // headline mechanic of the game and never press anything, time out at
        // nought clicks and take the Fail grade every single time.
        //
        // This has to come after the action, because the action it is still in is
        // Shoot, which holds the button down. Releasing between clicks is the
        // whole point: the meter reads presses, and a held button is not one.
        if (const auto* meter = w.registry.try_get<CSuperMeter>(entity)) {
            frame.held &= ~bit(Button::Shoot);
            frame.held &= ~bit(Button::LobShot);

            // How close to the middle this level insists on before committing.
            // Difficulty is decision quality, never a rule change: every level
            // clicks the same meter, and a weaker one is simply happier with a
            // worse moment. utilityNoise already says how sloppy a level is, so
            // the window follows it rather than inventing a second knob that
            // could disagree with the first.
            const SuperTuning& st = w.tuning.super;
            const float slop = w.difficulty().utilityNoise;
            const float window = st.perfectWindow + (st.okWindow - st.perfectWindow) * slop;
            if (std::abs(meter->cursor - 0.5f) <= window) {
                frame.held |= bit(Button::Shoot);
            }
        }

        frame.deriveEdges(previousHeld);
        input.frame = frame;
        input.buffer.update(frame);
    }
}

}  // namespace fb
