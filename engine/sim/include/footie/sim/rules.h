#pragma once

// The rules layer (DESIGN.md 4.7).
//
// A flat state machine that sits *above* the simulation systems and gates them:
// during a celebration, characters are forced into Celebrate and input is
// ignored; during a kickoff countdown nobody may move. That gating is why this
// is a layer rather than just another system.
//
// It is also itself a client of the event bus — it reacts to OnGoal and
// OnClockExpired rather than reaching into ball code — which keeps the rules
// decoupled from how a goal came to be scored, and proves the bus early on
// something other than presentation.

#include <array>
#include <cstdint>

#include "footie/core/event_catalog.h"
#include "footie/core/time.h"

namespace fb {

class World;

enum class MatchPhase : std::uint8_t {
    Boot,
    MatchIntro,
    Kickoff,           // countdown; play is frozen
    InPlay,
    GoalScored,        // the tick a goal registers
    GoalCelebration,
    HalfTime,
    GoldenGoalKickoff,
    GoldenGoalInPlay,
    MatchEnd,
};

const char* matchPhaseName(MatchPhase phase);

// Match state. Simulation state, so it is snapshotted and hashed like anything
// else that can change an outcome.
struct MatchState {
    MatchPhase phase = MatchPhase::Boot;
    TickCount ticksInPhase = 0;

    MatchPeriod period = MatchPeriod::First;
    // Counts down only while play is live, so celebrations and kickoffs do not
    // eat the clock.
    TickCount clockRemaining = 0;

    std::array<std::uint8_t, 2> score{};
    TeamId kickoffTeam = 0;
    TeamId lastScoringTeam = kTeamNone;

    // Set for one tick when a goal is detected, so the FSM can transition on its
    // own next update rather than mid-resolution.
    bool goalPending = false;

    bool isLive() const {
        return phase == MatchPhase::InPlay || phase == MatchPhase::GoldenGoalInPlay;
    }

    // True when player input must be ignored: countdowns, celebrations, and
    // anything else that is part of a match but not live play.
    //
    // Boot is excluded deliberately. It means no match is running at all — the
    // practice scenes are in it — and there is nothing there to gate. Treating
    // "not live" as "frozen" would silently disable input in every sandbox.
    bool inputFrozen() const { return phase != MatchPhase::Boot && !isLive(); }
};

static_assert(std::is_trivially_copyable_v<MatchState>);

// Starts a match: resets score and clock and enters the intro.
void startMatch(World& w, TeamId kickoffTeam = 0);

}  // namespace fb
