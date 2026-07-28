#pragma once

// Match statistics from AI-vs-AI play (DESIGN.md 7.3).

#include <cstdint>

#include "footie/core/time.h"

namespace fb {

struct MatchStats {
    int matches = 0;
    int finished = 0;
    int goals = 0;
    int homeGoals = 0;
    int awayGoals = 0;
    int draws = 0;
    int shots = 0;
    int shotGoals = 0;      // goals the shot resolver itself awarded
    int shotsOnTarget = 0;
    int saves = 0;
    int parries = 0;
    int misses = 0;
    int blocked = 0;
    int superStrikes = 0;
    int shotsWeak = 0;      // under a third charged
    int shotsMedium = 0;
    int shotsFull = 0;      // charged all the way, which is what a super needs
    int itemsSpawned = 0;
    int possessionTicks = 0;
    int passes = 0;
    int passesCompleted = 0;
    int passesIntercepted = 0;
    int oneTimers = 0;
    int tackleAttempts = 0;
    int tackleHits = 0;
    int knockdowns = 0;
    int fenceSlams = 0;
    int possessionChanges = 0;
    // Changes of *team*, as opposed to changes of carrier.
    int turnovers = 0;
    int itemsUsed = 0;

    // How goals arrive. The distinction that matters: a shot the keeper engaged, a
    // shot it never looked at, or a ball that simply rolled in.
    int goalsWhileShotInFlight = 0;
    int goalsWhileLoose = 0;
    int goalsWhileCarried = 0;
    int goalsSlow = 0;              // under 6 m/s — walked or trickled in
    int shotsUnresolved = 0;        // a shot the keeper never engaged with

    // A shot that stopped being a shot before it got there: swept into a player,
    // or simply reached the end of its trajectory. Either way it becomes a loose
    // ball travelling at speed, and the keeper stops looking at it.
    int shotsInterrupted = 0;
    int goalsWithin60OfInterrupt = 0;

    // How long the ball had been nobody's before it went in, and from how far out
    // it started that run.
    int goalsLooseUnder30 = 0;
    int goalsLoose30to120 = 0;
    int goalsLooseOver120 = 0;
    int goalsFromOwnHalf = 0;

    // Where the beaten keeper was standing when it went in.
    int goalsKeeperNearPost = 0;    // within 3 m of the crossing point
    int goalsKeeperMidRange = 0;    // 3-8 m
    int goalsKeeperMilesAway = 0;   // further
    int ticksInPlay = 0;
    int ticksTotal = 0;
    int ticksCarried = 0;
    int ticksLoose = 0;
};

MatchStats playMatches(int matches, int aiDifficulty, TickCount halfLengthTicks,
                       std::uint64_t seed);
void printMatchStats(const MatchStats& stats);

}  // namespace fb
