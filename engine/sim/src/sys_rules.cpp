// The rules state machine and goal detection (DESIGN.md 4.7).
//
// Runs early in the tick (step 2) because it gates everything below it: if play
// is not live, input is ignored and characters are held in place. Goal detection
// lives here too — it is the one thing that drives the whole machine.

#include <algorithm>
#include <vector>

#include "footie/sim/rules.h"
#include "footie/sim/scenario.h"
#include "footie/sim/systems.h"
#include "footie/sim/world.h"

namespace fb {

const char* matchPhaseName(MatchPhase phase) {
    switch (phase) {
        case MatchPhase::Boot:              return "Boot";
        case MatchPhase::MatchIntro:        return "MatchIntro";
        case MatchPhase::Kickoff:           return "Kickoff";
        case MatchPhase::InPlay:            return "InPlay";
        case MatchPhase::GoalScored:        return "GoalScored";
        case MatchPhase::GoalCelebration:   return "GoalCelebration";
        case MatchPhase::HalfTime:          return "HalfTime";
        case MatchPhase::GoldenGoalKickoff: return "GoldenGoalKickoff";
        case MatchPhase::GoldenGoalInPlay:  return "GoldenGoalInPlay";
        case MatchPhase::MatchEnd:          return "MatchEnd";
    }
    return "?";
}

namespace {

void enterPhase(World& w, MatchPhase phase) {
    w.match.phase = phase;
    w.match.ticksInPhase = 0;
}

// Puts everyone back on their marks and the ball on the spot.
void resetForKickoff(World& w, TeamId kickoffTeam) {
    const float halfX = w.arena.halfExtents.x;

    // Formations are placed relative to the pitch so this survives a change of
    // arena size. Phase 7 sources them from arena content instead.
    struct Slot {
        Role role;
        float depth;   // fraction of half-length from own goal
        float across;  // fraction of half-width
    };
    static constexpr Slot kFormation[] = {
        {Role::Keeper,   0.04f,  0.0f},
        {Role::Defender, 0.35f, -0.45f},
        {Role::Defender, 0.35f,  0.45f},
        {Role::Mid,      0.62f,  0.0f},
        {Role::Striker,  0.82f, -0.30f},
    };

    // Collected and sorted so placement order cannot depend on registry
    // iteration order.
    std::vector<entt::entity> players;
    for (const entt::entity entity : w.registry.view<CTeam, CCharController>()) {
        players.push_back(entity);
    }
    std::sort(players.begin(), players.end());

    std::array<int, 2> placed{};
    for (const entt::entity entity : players) {
        auto& team = w.registry.get<CTeam>(entity);
        const int index = placed[team.team] % static_cast<int>(std::size(kFormation));
        ++placed[team.team];
        const Slot& slot = kFormation[index];

        const float sign = (team.team == 0) ? 1.0f : -1.0f;
        // depth 0 is your own goal line, 1 is the halfway line.
        const float x = -sign * halfX + sign * slot.depth * halfX;
        const float z = slot.across * w.arena.halfExtents.z;

        team.role = slot.role;

        auto& transform = w.registry.get<CTransform>(entity);
        transform.pos = Vec3{x, 0.0f, z};
        auto& controller = w.registry.get<CCharController>(entity);
        controller.velocity = Vec3{};
        controller.yaw = yawFromDirection(Vec3{sign, 0.0f, 0.0f});
        if (w.physics && controller.body != kNoBody) {
            w.physics->setCharacterPosition(controller.body, transform.pos);
        }

        // A reset clears everything transient: nobody starts a kickoff stunned,
        // mid-charge or holding a stale buffered press.
        w.registry.remove<CStun>(entity);
        w.registry.remove<CKnockback>(entity);
        w.registry.remove<CHitstop>(entity);
        w.registry.remove<CTackle>(entity);
        if (auto* state = w.registry.try_get<CCharState>(entity)) {
            state->state = CharState::Idle;
            state->ticksInState = 0;
        }
        if (auto* charge = w.registry.try_get<CChargeMeter>(entity)) *charge = CChargeMeter{};
        if (auto* input = w.registry.try_get<CPlayerInput>(entity)) {
            input->frame = InputFrame{};
            input->buffer.clear();
        }
        if (auto* window = w.registry.try_get<CPerfectWindow>(entity)) *window = CPerfectWindow{};
    }

    // Ball to the centre spot, under physics and stationary.
    if (w.registry.valid(w.ball)) {
        auto& ball = w.registry.get<CBall>(w.ball);
        auto& transform = w.registry.get<CTransform>(w.ball);
        transform.pos = Vec3{0.0f, w.tuning.ball.radius, 0.0f};

        // Reset every field but keep the physics handle: the body outlives the
        // possession state, and losing the handle would orphan it in Jolt.
        const BodyHandle body = ball.body;
        ball = CBall{};
        ball.body = body;
        // Nobody may pounce on the ball until the countdown ends anyway, but a
        // cooldown here also stops a capture on the very first live tick.
        ball.captureCooldown = w.tuning.ball.possessionCooldownTicks;
        if (w.physics && ball.body != kNoBody) {
            w.physics->setBallSimulated(ball.body, true);
            w.physics->teleportBody(ball.body, transform.pos, Vec3{});
        }
    }

    w.match.kickoffTeam = kickoffTeam;
}

}  // namespace

void startMatch(World& w, TeamId kickoffTeam) {
    // The rules layer reacts to OnGoal rather than reaching into ball code, so a
    // goal from a shot, a deflection or an own goal all arrive the same way.
    // Re-subscribing on restart would double-count, hence the explicit removal.
    if (w.goalSubscription != kInvalidSubscription) {
        w.bus.unsubscribe(w.goalSubscription);
    }
    w.goalSubscription = w.bus.subscribeSim<OnGoal>([&w](const OnGoal& goal) {
        if (!w.match.isLive()) return;
        if (goal.scoringTeam > 1) return;
        auto& score = w.match.score[goal.scoringTeam];
        score = static_cast<std::uint8_t>(std::min(99, score + 1));
        w.match.lastScoringTeam = goal.scoringTeam;
        w.match.goalPending = true;
    });

    w.match = MatchState{};
    w.match.clockRemaining = w.tuning.rules.halfLengthTicks;
    w.match.kickoffTeam = kickoffTeam;
    // On the marks from the intro's first tick. The intro used to show the
    // spawn scatter — players wherever the scene put them, the ball dropping
    // and rolling — and then snap everyone to formation when the countdown
    // began, which read as a glitch, not a ceremony.
    resetForKickoff(w, kickoffTeam);
    enterPhase(w, MatchPhase::MatchIntro);
    w.bus.emit(OnMatchStart{kNoContent, w.rng.seed()});
    w.bus.emit(OnPeriodStart{MatchPeriod::First});
}

void sysRules(World& w) {
    MatchState& match = w.match;
    const RulesTuning& t = w.tuning.rules;
    ++match.ticksInPhase;

    // Goals are detected post-physics by sysBallTransitions and arrive here as
    // OnGoal, which the rules layer subscribes to like any other client of the
    // bus (DESIGN.md 4.7). goalPending is what that subscriber sets.
    if (match.goalPending && match.isLive()) {
        match.goalPending = false;
        // Dead ball, immediately: whatever flight it was on ends in the net.
        // The frozen-phase pin below holds it there through the celebration,
        // and resetForKickoff replaces it on the spot afterwards.
        if (w.registry.valid(w.ball)) {
            if (auto* ball = w.registry.try_get<CBall>(w.ball)) {
                ball->mode = BallMode::Free;
                ball->carrier = kNoEntity;
                ball->intendedReceiver = kNoEntity;
                if (w.physics && ball->body != kNoBody) {
                    if (const auto* bt = w.registry.try_get<CTransform>(w.ball)) {
                        w.physics->teleportBody(ball->body, bt->pos, Vec3{});
                    }
                    w.physics->syncBallMotion(ball->body, true);
                }
            }
        }
        enterPhase(w, MatchPhase::GoalScored);
    }

    // The clock runs only during live play.
    if (match.isLive() && match.phase != MatchPhase::GoldenGoalInPlay) {
        if (match.clockRemaining > 0) {
            --match.clockRemaining;
            if (match.clockRemaining == 0) {
                w.bus.emit(OnClockExpired{match.period});
            }
        }
    }

    switch (match.phase) {
        case MatchPhase::Boot:
            break;

        case MatchPhase::MatchIntro:
            if (match.ticksInPhase >= t.matchIntroTicks) {
                resetForKickoff(w, match.kickoffTeam);
                enterPhase(w, MatchPhase::Kickoff);
                w.bus.emit(OnKickoff{match.kickoffTeam, w.tick});
            }
            break;

        case MatchPhase::Kickoff:
            if (match.ticksInPhase >= t.kickoffCountdownTicks) {
                enterPhase(w, MatchPhase::InPlay);
            }
            break;

        case MatchPhase::InPlay:
            if (match.clockRemaining == 0) {
                if (match.period == MatchPeriod::First) {
                    w.bus.emit(OnPeriodEnd{MatchPeriod::First});
                    enterPhase(w, MatchPhase::HalfTime);
                } else if (match.score[0] == match.score[1]) {
                    // Level at full time: golden goal, no clock.
                    w.bus.emit(OnPeriodEnd{MatchPeriod::Second});
                    match.period = MatchPeriod::Overtime;
                    w.bus.emit(OnGoldenGoalStart{});
                    resetForKickoff(w, match.kickoffTeam);
                    enterPhase(w, MatchPhase::GoldenGoalKickoff);
                } else {
                    w.bus.emit(OnPeriodEnd{MatchPeriod::Second});
                    enterPhase(w, MatchPhase::MatchEnd);
                    const TeamId winner = match.score[0] > match.score[1] ? 0 : 1;
                    w.bus.emit(OnMatchEnd{match.score, winner, false});
                }
            }
            break;

        case MatchPhase::GoalScored:
            match.goalPending = false;
            enterPhase(w, MatchPhase::GoalCelebration);
            break;

        case MatchPhase::GoalCelebration:
            if (match.ticksInPhase >= t.goalCelebrationTicks) {
                // Golden goal ends on the goal itself.
                if (match.period == MatchPeriod::Overtime) {
                    enterPhase(w, MatchPhase::MatchEnd);
                    w.bus.emit(OnMatchEnd{match.score, match.lastScoringTeam, true});
                    break;
                }
                // The conceding team kicks off.
                const TeamId conceded = match.lastScoringTeam == 0 ? 1 : 0;
                resetForKickoff(w, conceded);
                enterPhase(w, MatchPhase::Kickoff);
                w.bus.emit(OnKickoff{conceded, w.tick});
            }
            break;

        case MatchPhase::HalfTime:
            if (match.ticksInPhase >= t.halfTimeTicks) {
                match.period = MatchPeriod::Second;
                match.clockRemaining = t.halfLengthTicks;
                w.bus.emit(OnPeriodStart{MatchPeriod::Second});
                // The other team kicks off the second half.
                const TeamId other = match.kickoffTeam == 0 ? 1 : 0;
                resetForKickoff(w, other);
                enterPhase(w, MatchPhase::Kickoff);
                w.bus.emit(OnKickoff{other, w.tick});
            }
            break;

        case MatchPhase::GoldenGoalKickoff:
            if (match.ticksInPhase >= t.kickoffCountdownTicks) {
                enterPhase(w, MatchPhase::GoldenGoalInPlay);
            }
            break;

        case MatchPhase::GoldenGoalInPlay:
        case MatchPhase::MatchEnd:
            break;
    }

    // Gate the systems below. Freezing input here rather than in each system
    // means a new action cannot forget to respect the match phase.
    if (match.inputFrozen()) {
        const bool celebrating = match.phase == MatchPhase::GoalCelebration ||
                                 match.phase == MatchPhase::GoalScored;

        // Switching is exempt. Picking which player you control is not a
        // gameplay action, and the countdown before kickoff is exactly when you
        // want to choose — wiping it left the player stuck with whoever the
        // formation happened to hand them.
        constexpr std::uint32_t kAllowed = bit(Button::Switch);

        // The ball freezes with the players. It used to stay live through
        // countdowns and celebrations — dropping, bouncing off the net,
        // rolling from the centre spot — which read as the match happening in
        // slow motion rather than being stopped.
        if (w.registry.valid(w.ball)) {
            const auto* ball = w.registry.try_get<CBall>(w.ball);
            const auto* ballTransform = w.registry.try_get<CTransform>(w.ball);
            if (ball && ballTransform && w.physics && ball->body != kNoBody) {
                w.physics->teleportBody(ball->body, ballTransform->pos, Vec3{});
            }
        }

        for (auto [entity, input, controller, state] :
             w.registry.view<CPlayerInput, CCharController, CCharState>().each()) {
            input.frame.move = Vec2{};
            input.frame.held &= kAllowed;
            input.frame.pressed &= kAllowed;
            input.frame.released &= kAllowed;
            input.buffer.clearExcept(kAllowed);
            controller.velocity = Vec3{};
            if (celebrating) {
                state.state = CharState::Celebrate;
            } else if (state.state == CharState::Celebrate) {
                state.state = CharState::Idle;
                state.ticksInState = 0;
            }
        }
    }
}

}  // namespace fb
