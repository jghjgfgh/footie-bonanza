// What a match actually looks like, measured (DESIGN.md 7.3).
//
// The game has had a great deal of attention paid to whether two machines agree
// about it and comparatively little to whether it is any good. This plays whole
// 5v5 matches with nobody holding a controller and counts what happens — goals,
// shots, saves, tackles, passes, how possession moves, where the time goes.
//
// Averages over many matches, because one match of anything is an anecdote. The
// AI is not a player, so these numbers are not a verdict on how the game feels in
// the hands; what they are good for is spotting the shapes that are obviously
// wrong — nobody ever shooting, every shot going in, possession never changing,
// the ball spending the match in one corner.

#include "footie/headless/match_stats.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "footie/core/event_bus.h"
#include "footie/core/paths.h"
#include "footie/core/tuning.h"
#include "footie/script/mod_host.h"
#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

namespace fb {
namespace {

struct Tally {
    int goals[2] = {0, 0};
    int shots = 0;
    int shotGoals = 0;
    int shotsOnTarget = 0;   // anything the keeper had to deal with
    int saves = 0;
    int parries = 0;
    int misses = 0;
    int blocked = 0;
    int superStrikes = 0;
    int superGoals = 0;
    int shotsWeak = 0;
    int shotsMedium = 0;
    int shotsFull = 0;
    int itemsSpawned = 0;

    int passes = 0;
    int passesCompleted = 0;
    int passesIntercepted = 0;
    int oneTimers = 0;

    int tackleAttempts = 0;
    int tackleHits = 0;
    int knockdowns = 0;
    int fenceSlams = 0;

    int possessionChanges = 0;
    // Turnovers proper: the ball going from one *team* to the other. Distinct
    // from possessionChanges, which counts every change of carrier and so counts
    // a completed pass between teammates as a loss of possession — at two hundred
    // passes a match that metric measures how often the AI passes, not how often
    // it is dispossessed, and the two answers point opposite ways.
    int turnovers = 0;
    int itemsUsed = 0;

    int ticksInPlay = 0;
    int ticksTotal = 0;
    int ticksTeamHasBall[2] = {0, 0};
    int ticksBallLoose = 0;

    int goalsWhileShotInFlight = 0;
    int goalsWhileLoose = 0;
    int goalsWhileCarried = 0;
    int goalsSlow = 0;
    int shotsInterrupted = 0;
    int goalsWithin60OfInterrupt = 0;
    int goalsLooseUnder30 = 0;
    int goalsLoose30to120 = 0;
    int goalsLooseOver120 = 0;
    int goalsFromOwnHalf = 0;
    int goalsKeeperNearPost = 0;
    int goalsKeeperMidRange = 0;
    int goalsKeeperMilesAway = 0;
};

}  // namespace

MatchStats playMatches(int matches, int aiDifficulty, TickCount halfLengthTicks,
                       std::uint64_t seed) {
    MatchStats totals;
    totals.matches = matches;

    // The values the game actually plays with, not the compiled-in defaults.
    // Measuring without these was measuring a different game: every number in
    // tuning/*.lua — the keeper's reach, how hard a tackle is to land, how long a
    // half runs — exists precisely because the defaults are not the answer.
    TuningStore tuning;
    tuning.loadAll(resolveTuningDirectory(FOOTIE_TUNING_DIR, "."));

    for (int match = 0; match < matches; ++match) {
        Simulation sim(seed + static_cast<std::uint64_t>(match) * 7919u);
        World& world = sim.world();
        world.tuning = tuning.tables();
        world.aiDifficulty = aiDifficulty;
        if (halfLengthTicks > 0) world.tuning.rules.halfLengthTicks = halfLengthTicks;

        // The base game's content is mods, so a match without them is not the match
        // anybody plays: no items to pick up, no hazards, and every player carrying
        // identical default stats rather than the roster's.
        ModHost mods;
        mods.attach(world);
        ModHostOptions modOptions;
        modOptions.modsDirectory = resolveModsDirectory(FOOTIE_MODS_DIR, ".");
        modOptions.seed = 0x5052494b45525321ULL;
        mods.loadAll(modOptions);

        spawnMatchScene(world, 0);   // nobody human: eleven AI players and a ball

        Tally tally;
        BallMode previousMode = BallMode::Free;
        int teamInPossession = -1;   // -1 until somebody has actually had it
        TickCount looseSince = 0;
        float looseFromX = 0.0f;
        TickCount lastInterrupt = 0;
        TickCount lastShotTick = 0;
        bool sawInterrupt = false;
        world.bus.subscribeSimAll([&](const EventEnvelope& envelope) {
            if (const auto* goal = std::get_if<OnGoal>(&envelope.payload)) {
                if (goal->scoringTeam < 2) ++tally.goals[goal->scoringTeam];
                if (goal->shotSpeed < 6.0f) ++tally.goalsSlow;
                if (sawInterrupt && sim.currentTick() - lastInterrupt <= 60) {
                    ++tally.goalsWithin60OfInterrupt;
                }
                // A shot's trajectory ends *on* the goal line, so the ball is always
                // a loose ball by the tick it crosses — reading the mode at that
                // instant says every goal in the game is a scramble, which is an
                // artefact of where the aim point sits and not a fact about the
                // game. What counts is whether it was a shot moments earlier.
                if (sim.currentTick() - lastShotTick <= 30) ++tally.shotGoals;
                const TickCount looseFor = sim.currentTick() - looseSince;
                if (looseFor < 30) ++tally.goalsLooseUnder30;
                else if (looseFor < 120) ++tally.goalsLoose30to120;
                else ++tally.goalsLooseOver120;
                // Did the run start in the scoring team's own half? A ball that
                // travels the length of the pitch untouched is a different problem
                // from one that squirts in from six yards.
                const float ownHalfSign = (goal->scoringTeam == 0) ? -1.0f : 1.0f;
                if (looseFromX * ownHalfSign > 0.0f) ++tally.goalsFromOwnHalf;

                // The keeper who just conceded: how far was it from the ball?
                const auto* ballAt = world.registry.try_get<CTransform>(world.ball);
                float nearest = 1e9f;
                for (auto [entity, team, transform] :
                     world.registry.view<const CTeam, const CTransform>().each()) {
                    if (team.role != Role::Keeper) continue;
                    if (team.team == goal->scoringTeam) continue;   // the other keeper
                    if (ballAt != nullptr) {
                        nearest = std::min(nearest, length(transform.pos - ballAt->pos));
                    }
                }
                if (nearest < 3.0f) ++tally.goalsKeeperNearPost;
                else if (nearest < 8.0f) ++tally.goalsKeeperMidRange;
                else ++tally.goalsKeeperMilesAway;
                if (const auto* ballNow = world.registry.try_get<CBall>(world.ball)) {
                    switch (ballNow->mode) {
                        case BallMode::ShotInFlight: ++tally.goalsWhileShotInFlight; break;
                        case BallMode::Carried:      ++tally.goalsWhileCarried; break;
                        default:                     ++tally.goalsWhileLoose; break;
                    }
                }
            } else if (const auto* shot = std::get_if<OnShot>(&envelope.payload)) {
                ++tally.shots;
                lastShotTick = sim.currentTick();
                if (shot->charge < 0.34f) ++tally.shotsWeak;
                else if (shot->charge < 0.99f) ++tally.shotsMedium;
                else ++tally.shotsFull;
            } else if (std::get_if<OnItemSpawn>(&envelope.payload) != nullptr) {
                ++tally.itemsSpawned;
            } else if (const auto* resolved = std::get_if<OnShotResolved>(&envelope.payload)) {
                (void)resolved;
                switch (resolved->outcome) {
                    case ShotOutcome::Goal:    ++tally.shotsOnTarget; break;
                    case ShotOutcome::Save:    ++tally.shotsOnTarget; ++tally.saves; break;
                    case ShotOutcome::Parry:   ++tally.shotsOnTarget; ++tally.parries; break;
                    case ShotOutcome::Miss:    ++tally.misses; break;
                    case ShotOutcome::Blocked: ++tally.blocked; break;
                }
            } else if (std::get_if<OnSuperStrikeStart>(&envelope.payload) != nullptr) {
                ++tally.superStrikes;
            } else if (std::get_if<OnPass>(&envelope.payload) != nullptr) {
                ++tally.passes;
            } else if (const auto* done = std::get_if<OnPassComplete>(&envelope.payload)) {
                ++tally.passesCompleted;
                if (done->wasOneTimer) ++tally.oneTimers;
            } else if (std::get_if<OnPassIntercepted>(&envelope.payload) != nullptr) {
                ++tally.passesIntercepted;
            } else if (const auto* tackle = std::get_if<OnTackle>(&envelope.payload)) {
                ++tally.tackleAttempts;
                if (tackle->hit) ++tally.tackleHits;
            } else if (std::get_if<OnKnockdown>(&envelope.payload) != nullptr) {
                ++tally.knockdowns;
            } else if (std::get_if<OnFenceSlam>(&envelope.payload) != nullptr) {
                ++tally.fenceSlams;
            } else if (std::get_if<OnPossessionChange>(&envelope.payload) != nullptr) {
                ++tally.possessionChanges;
            } else if (std::get_if<OnItemUse>(&envelope.payload) != nullptr) {
                ++tally.itemsUsed;
            }
        });

        // Long enough for the match to finish on its own clock, with a ceiling so a
        // rules bug cannot hang the run.
        const TickCount limit = world.tuning.rules.halfLengthTicks * 4 + 3600;
        while (sim.currentTick() < limit && world.match.phase != MatchPhase::MatchEnd) {
            sim.tick();
            world.bus.clearFrameEvents();

            ++tally.ticksTotal;
            if (world.match.isLive()) ++tally.ticksInPlay;

            const auto* ball = world.registry.try_get<CBall>(world.ball);
            if (ball == nullptr) continue;

            // A shot that became a loose ball: the moment the keeper stops
            // considering it, whether it was deflected or simply ran out of
            // trajectory.
            if (previousMode != BallMode::Free && ball->mode == BallMode::Free) {
                looseSince = sim.currentTick();
                if (const auto* ballTransform = world.registry.try_get<CTransform>(world.ball)) {
                    looseFromX = ballTransform->pos.x;
                }
            }
            if (previousMode == BallMode::ShotInFlight && ball->mode == BallMode::Free) {
                ++tally.shotsInterrupted;
                lastInterrupt = sim.currentTick();
                sawInterrupt = true;
            }
            previousMode = ball->mode;
            if (ball->mode == BallMode::Carried && ball->carrier != kNoEntity) {
                const entt::entity carrier = World::fromId(ball->carrier);
                if (world.registry.valid(carrier)) {
                    if (const auto* team = world.registry.try_get<CTeam>(carrier)) {
                        if (team->team < 2) ++tally.ticksTeamHasBall[team->team];
                        // A loose ball in between does not end a team's spell:
                        // winning back your own rebound is not a turnover.
                        if (teamInPossession >= 0 && team->team != teamInPossession) {
                            ++tally.turnovers;
                        }
                        teamInPossession = team->team;
                    }
                }
            } else {
                ++tally.ticksBallLoose;
            }
        }

        totals.goals += tally.goals[0] + tally.goals[1];
        totals.shots += tally.shots;
        totals.shotGoals += tally.shotGoals;
        totals.shotsOnTarget += tally.shotsOnTarget;
        totals.saves += tally.saves;
        totals.parries += tally.parries;
        totals.misses += tally.misses;
        totals.blocked += tally.blocked;
        totals.superStrikes += tally.superStrikes;
        totals.shotsWeak += tally.shotsWeak;
        totals.shotsMedium += tally.shotsMedium;
        totals.shotsFull += tally.shotsFull;
        totals.itemsSpawned += tally.itemsSpawned;
        totals.passes += tally.passes;
        totals.passesCompleted += tally.passesCompleted;
        totals.passesIntercepted += tally.passesIntercepted;
        totals.oneTimers += tally.oneTimers;
        totals.tackleAttempts += tally.tackleAttempts;
        totals.tackleHits += tally.tackleHits;
        totals.knockdowns += tally.knockdowns;
        totals.fenceSlams += tally.fenceSlams;
        totals.possessionChanges += tally.possessionChanges;
        totals.turnovers += tally.turnovers;
        totals.itemsUsed += tally.itemsUsed;
        totals.goalsWhileShotInFlight += tally.goalsWhileShotInFlight;
        totals.goalsWhileLoose += tally.goalsWhileLoose;
        totals.goalsWhileCarried += tally.goalsWhileCarried;
        totals.goalsSlow += tally.goalsSlow;
        totals.shotsInterrupted += tally.shotsInterrupted;
        totals.goalsWithin60OfInterrupt += tally.goalsWithin60OfInterrupt;
        totals.goalsLooseUnder30 += tally.goalsLooseUnder30;
        totals.goalsLoose30to120 += tally.goalsLoose30to120;
        totals.goalsLooseOver120 += tally.goalsLooseOver120;
        totals.goalsFromOwnHalf += tally.goalsFromOwnHalf;
        totals.goalsKeeperNearPost += tally.goalsKeeperNearPost;
        totals.goalsKeeperMidRange += tally.goalsKeeperMidRange;
        totals.goalsKeeperMilesAway += tally.goalsKeeperMilesAway;
        totals.ticksInPlay += tally.ticksInPlay;
        totals.ticksTotal += tally.ticksTotal;
        totals.ticksCarried += tally.ticksTeamHasBall[0] + tally.ticksTeamHasBall[1];
        totals.ticksLoose += tally.ticksBallLoose;
        totals.homeGoals += tally.goals[0];
        totals.awayGoals += tally.goals[1];
        if (tally.goals[0] == tally.goals[1]) ++totals.draws;
        totals.finished += (sim.currentTick() < limit) ? 1 : 0;
        mods.unloadAll();
    }
    return totals;
}

void printMatchStats(const MatchStats& stats) {
    const auto per = [&](int count) {
        return stats.matches > 0 ? static_cast<double>(count) / stats.matches : 0.0;
    };
    const auto pct = [](int part, int whole) {
        return whole > 0 ? 100.0 * static_cast<double>(part) / static_cast<double>(whole) : 0.0;
    };

    std::printf("\n%d match(es), AI vs AI\n", stats.matches);
    std::printf("  finished on the clock  %d of %d\n", stats.finished, stats.matches);
    std::printf("  goals                  %.1f per match  (%d home, %d away, %d draws)\n",
                per(stats.goals), stats.homeGoals, stats.awayGoals, stats.draws);
    std::printf("  shots                  %.1f per match, %.0f%% on target\n", per(stats.shots),
                pct(stats.shotsOnTarget, stats.shots));
    std::printf("    saved %d  parried %d  missed %d  blocked %d\n", stats.saves, stats.parries,
                stats.misses, stats.blocked);
    std::printf("    conversion           %.0f%% of shots, %.0f%% of shots on target\n",
                pct(stats.shotGoals, stats.shots), pct(stats.shotGoals, stats.shotsOnTarget));
    // Goals the shot resolver never saw: loose balls rolling in, deflections,
    // whatever else finds the net. A big number here is a game where shooting is
    // not how you score, which would be worth knowing.
    std::printf("    goals from shots     %d of %d\n", stats.shotGoals, stats.goals);
    std::printf("    goals by ball state  %d in flight, %d loose, %d carried; %d under 6 m/s\n",
                stats.goalsWhileShotInFlight, stats.goalsWhileLoose, stats.goalsWhileCarried,
                stats.goalsSlow);
    std::printf("    shots the keeper never engaged  %d of %d\n",
                stats.shots - stats.shotsOnTarget - stats.misses - stats.blocked, stats.shots);
    std::printf("    shots that became loose balls    %d, and %d goals followed within a second\n",
                stats.shotsInterrupted, stats.goalsWithin60OfInterrupt);
    std::printf("    time loose before the goal      %d under half a second, %d under two, %d longer\n",
                stats.goalsLooseUnder30, stats.goalsLoose30to120, stats.goalsLooseOver120);
    std::printf("    the run started in their own half  %d\n", stats.goalsFromOwnHalf);
    std::printf("    the beaten keeper was           %d within 3 m, %d within 8 m, %d further\n",
                stats.goalsKeeperNearPost, stats.goalsKeeperMidRange, stats.goalsKeeperMilesAway);
    std::printf("    shots by charge      %d weak, %d medium, %d full\n", stats.shotsWeak,
                stats.shotsMedium, stats.shotsFull);
    std::printf("  super strikes          %.2f per match\n", per(stats.superStrikes));
    std::printf("  items                  %.1f spawned, %.1f used per match\n",
                per(stats.itemsSpawned), per(stats.itemsUsed));
    std::printf("  passes                 %.1f per match, %.0f%% completed, %d intercepted\n",
                per(stats.passes), pct(stats.passesCompleted, stats.passes),
                stats.passesIntercepted);
    std::printf("    one-timers           %d\n", stats.oneTimers);
    std::printf("  challenges             %.1f per match, %.0f%% connected\n",
                per(stats.tackleAttempts), pct(stats.tackleHits, stats.tackleAttempts));
    std::printf("    knockdowns %d  fence slams %d\n", stats.knockdowns, stats.fenceSlams);
    // The number that says whether this is football or pinball: how long somebody
    // keeps the ball before it is taken off them.
    std::printf("  turnovers              %.1f per match, average team spell %.1f s\n",
                per(stats.turnovers),
                stats.turnovers > 0
                    ? static_cast<double>(stats.ticksCarried) / stats.turnovers / 60.0
                    : 0.0);
    std::printf("  possession changes     %.1f per match, average spell %.1f s\n",
                per(stats.possessionChanges),
                stats.possessionChanges > 0
                    ? static_cast<double>(stats.ticksCarried) / stats.possessionChanges / 60.0
                    : 0.0);
    std::printf("  items used             %.1f per match\n", per(stats.itemsUsed));
    std::printf("  ball carried           %.0f%% of ticks (loose %.0f%%)\n",
                pct(stats.ticksCarried, stats.ticksTotal), pct(stats.ticksLoose, stats.ticksTotal));
    std::printf("  live play              %.0f%% of ticks  (%.0f s per match)\n",
                pct(stats.ticksInPlay, stats.ticksTotal),
                stats.matches > 0 ? static_cast<double>(stats.ticksTotal) /
                                        (stats.matches * 60.0)
                                  : 0.0);
    std::printf("\n");
}

}  // namespace fb
