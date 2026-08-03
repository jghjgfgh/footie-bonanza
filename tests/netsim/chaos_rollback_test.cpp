// Mods under rollback (DESIGN.md 6.10, 7.4, Phase 8).
//
// This is the test standing in front of Phase 8's marquee risk. Every other
// netsim test runs the simulation with no mods loaded — and in this game the base
// content *is* mods, so those tests have been proving that an empty pitch
// rolls back correctly. The items, the hazards, the roster and every Lua callback
// that fires when a projectile hits somebody have never been rolled back at all.
//
// The contract mods are held to (DESIGN.md 6.10) is that match-affecting state
// lives in `strikers.state` and nowhere else, because `strikers.state` is what the
// snapshot carries and what the state hash covers. Anything a mod — or the host on
// a mod's behalf — keeps outside it survives a rollback that should have undone
// it, and the two peers quietly stop agreeing.
//
// So: two peers, the real mod set, and a link bad enough to force constant
// rollbacks, with inputs that deliberately spend items so projectiles are spawned,
// fly, hit people and run their callbacks *inside* the window that gets
// re-simulated. The assertion is the same one the whole netcode rests on — both
// peers agree on every settled tick.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <string>
#include <utility>
#include <vector>

#include "footie/core/rng.h"
#include "footie/core/tuning.h"
#include "footie/net/rollback_driver.h"
#include "footie/script/mod_host.h"
#include "footie/script/mod_manifest.h"
#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

using namespace fb;

namespace {

// Inputs built to reach the mod code rather than to play well. Items are used far
// more often than a person would: an item that is never spent never spawns a
// projectile, and a projectile that never lands never runs the callback this test
// exists to roll back.
InputFrame chaosInput(int slot, Tick tick) {
    Pcg32 rng(static_cast<std::uint64_t>(slot) * 2654435761u + tick);
    InputFrame frame;
    frame.move = Vec2{rng.rangeFloat(-1.0f, 1.0f), rng.rangeFloat(-1.0f, 1.0f)};
    if (lengthSq(frame.move) > 1.0f) frame.move = normalized(frame.move);
    if (rng.chance(0.20f)) frame.held |= bit(Button::Sprint);
    if (rng.chance(0.08f)) frame.held |= bit(Button::Pass);
    if (rng.chance(0.05f)) frame.held |= bit(Button::Shoot);
    if (rng.chance(0.04f)) frame.held |= bit(Button::Tackle);
    if (rng.chance(0.03f)) frame.held |= bit(Button::Slide);
    if (rng.chance(0.25f)) frame.held |= bit(Button::UseItem);
    return frame;
}

struct Packet {
    int fromSlot = 0;
    Tick arriveStep = 0;
    std::array<std::pair<Tick, InputFrame>, 8> frames{};
    int count = 0;
};

// The same deterministic link the other netsim tests use: latency, jitter and loss
// are all functions of a seed, so a failure here is a failure every time.
class Link {
public:
    Link(std::uint64_t seed, int latency, int jitter, float loss)
        : rng_(seed), latency_(latency), jitter_(jitter), loss_(loss) {}

    void send(int step, const Packet& packet) {
        if (rng_.chance(loss_)) return;
        Packet copy = packet;
        copy.arriveStep = static_cast<Tick>(step + latency_ + rng_.range(0, jitter_));
        inFlight_.push_back(copy);
    }

    std::vector<Packet> receive(int step) {
        std::vector<Packet> out;
        for (auto it = inFlight_.begin(); it != inFlight_.end();) {
            if (static_cast<int>(it->arriveStep) <= step) {
                out.push_back(*it);
                it = inFlight_.erase(it);
            } else {
                ++it;
            }
        }
        return out;
    }

private:
    Pcg32 rng_;
    int latency_;
    int jitter_;
    float loss_;
    std::vector<Packet> inFlight_;
};

// One machine, with the content the game actually ships.
//
// The host is owned by the peer and outlives the world it is attached to, which is
// the lifetime rule ModHost::attach asks for.
struct Peer {
    Simulation sim;
    ModHost mods;
    RollbackDriver driver;
    int localSlot = 0;

    Peer(std::uint64_t seed, int slot, const RollbackConfig& config, const TuningTables& tuning,
         const std::string& modsDirectory)
        : sim(seed), localSlot(slot) {
        World& world = sim.world();
        world.tuning = tuning;

        mods.attach(world);
        ModHostOptions options;
        options.modsDirectory = modsDirectory;
        // Both peers seed their mods from the match seed, which is the rule that
        // makes two mod sets draw the same numbers.
        options.seed = seed;
        loaded = mods.loadAll(options);

        // The Thunder Dome, deliberately: it is the arena that declares every
        // hazard, and a chaos run in the training yard would leave the lightning,
        // the trapdoors and the debris — the mod code fondest of timers and
        // random draws — politely switched off while the test reported success.
        world.arenaTable.chosen = ModHost::internContent("base-arenas/thunder-dome");
        spawnMatchScene(world, 2);
        driver.attach(sim, config);
    }

    ~Peer() { mods.unloadAll(); }

    Peer(const Peer&) = delete;
    Peer& operator=(const Peer&) = delete;

    int loaded = 0;
};

struct ChaosResult {
    int comparedTicks = 0;
    int mismatchedTicks = 0;
    Tick firstMismatch = 0;
    int rollbacks = 0;
    int modsLoaded = 0;

    // Whether the mods did anything worth rolling back. A green run that never
    // spawned a projectile has tested nothing, and would go on reporting success
    // for as long as it took somebody to notice.
    int itemsUsed = 0;
    int itemsSpawned = 0;
    int tackleHits = 0;
    int liveTicks = 0;
    int projectileHits = 0;
};

ChaosResult runChaos(int steps, int latency, int jitter, float loss, std::uint64_t seed) {
    ChaosResult result;

    TuningStore tuning;
    tuning.loadAll(resolveTuningDirectory(FOOTIE_TUNING_DIR, "."));
    const std::string modsDirectory = resolveModsDirectory(FOOTIE_MODS_DIR, ".");

    // Item traffic, turned up. At the shipped cadence a match yields about one
    // item, so a few thousand ticks of rollback yielded none at all and this test
    // was quietly exercising nothing but the roster. Both peers get the identical
    // tables, so nothing about determinism changes — only how often the code under
    // test is reached.
    TuningTables tables = tuning.tables();
    tables.rules.itemSpawnCooldownTicks = 20;
    tables.combat.awardItemWhenBallLoose = true;

    RollbackConfig config;
    config.inputDelayTicks = 2;
    config.maxRollbackTicks = 8;
    config.historyTicks = 24;
    config.activeSlotMask = 0x3;

    Peer a(0xC0FFEE, 0, config, tables, modsDirectory);
    Peer b(0xC0FFEE, 1, config, tables, modsDirectory);
    result.modsLoaded = a.loaded;

    // Counted on one peer only: the other is running the same match and would
    // merely double everything.
    a.sim.world().bus.subscribeSim<OnItemUse>([&](const OnItemUse&) { ++result.itemsUsed; });
    a.sim.world().bus.subscribeSim<OnHazardHit>([&](const OnHazardHit&) {
        ++result.projectileHits;
    });
    a.sim.world().bus.subscribeSim<OnItemSpawn>([&](const OnItemSpawn&) { ++result.itemsSpawned; });
    a.sim.world().bus.subscribeSim<OnTackle>([&](const OnTackle& e) {
        if (e.hit) ++result.tackleHits;
    });

    Link aToB(seed, latency, jitter, loss);
    Link bToA(seed ^ 0x9E3779B9, latency, jitter, loss);

    std::vector<std::pair<Tick, InputFrame>> historyA;
    std::vector<std::pair<Tick, InputFrame>> historyB;

    const auto packetFrom = [](const std::vector<std::pair<Tick, InputFrame>>& history, int slot) {
        Packet packet;
        packet.fromSlot = slot;
        const int start = std::max(0, static_cast<int>(history.size()) - 8);
        for (int i = start; i < static_cast<int>(history.size()); ++i) {
            packet.frames[static_cast<std::size_t>(packet.count++)] =
                history[static_cast<std::size_t>(i)];
        }
        return packet;
    };

    for (int step = 0; step < steps; ++step) {
        const Tick tickA = a.sim.currentTick();
        const Tick tickB = b.sim.currentTick();
        const InputFrame frameA = chaosInput(0, tickA + 2);
        const InputFrame frameB = chaosInput(1, tickB + 2);

        a.driver.submitLocal(0, frameA);
        b.driver.submitLocal(1, frameB);
        historyA.emplace_back(tickA + 2, frameA);
        historyB.emplace_back(tickB + 2, frameB);

        aToB.send(step, packetFrom(historyA, 0));
        bToA.send(step, packetFrom(historyB, 1));

        for (const Packet& packet : bToA.receive(step)) {
            for (int i = 0; i < packet.count; ++i) {
                const auto& frame = packet.frames[static_cast<std::size_t>(i)];
                a.driver.submitRemote(packet.fromSlot, frame.first, frame.second);
            }
        }
        for (const Packet& packet : aToB.receive(step)) {
            for (int i = 0; i < packet.count; ++i) {
                const auto& frame = packet.frames[static_cast<std::size_t>(i)];
                b.driver.submitRemote(packet.fromSlot, frame.first, frame.second);
            }
        }

        a.driver.advance();
        b.driver.advance();
        a.sim.world().bus.clearFrameEvents();
        b.sim.world().bus.clearFrameEvents();

        // Far enough back that both peers have confirmed it and corrected whatever
        // they guessed wrong. Their current states are supposed to differ.
        if (a.sim.world().match.isLive()) ++result.liveTicks;

        const Tick behind = std::min(a.sim.currentTick(), b.sim.currentTick());
        const Tick settled = behind > 14 ? behind - 14 : 0;
        if (settled > 0) {
            std::uint64_t hashA = 0;
            std::uint64_t hashB = 0;
            if (a.driver.snapshotHash(settled, hashA) &&
                b.driver.snapshotHash(settled, hashB)) {
                ++result.comparedTicks;
                if (hashA != hashB) {
                    if (result.mismatchedTicks == 0) result.firstMismatch = settled;
                    ++result.mismatchedTicks;
                }
            }
        }
    }

    result.rollbacks = a.driver.stats().rollbacks;
    return result;
}

}  // namespace

TEST_CASE("the base mods survive being rolled back") {
    // 150 ms of round trip and 3% loss is the gate the plan names, and it is chosen
    // to make rollbacks constant rather than occasional: every tick of mod code
    // here runs speculatively and gets thrown away and re-run.
    const ChaosResult result = runChaos(/*steps=*/3600, /*latency=*/5, /*jitter=*/4,
                                        /*loss=*/0.03f, /*seed=*/0xC4A05);

    MESSAGE("chaos rollback: " << result.modsLoaded << " mods, " << result.rollbacks
                               << " rollbacks, " << result.liveTicks << " live ticks, "
                               << result.tackleHits << " tackles, " << result.itemsSpawned
                               << " items spawned, " << result.itemsUsed << " items used, "
                               << result.projectileHits << " projectile hits, "
                               << result.comparedTicks << " ticks compared");

    // The set actually loaded. Without this a broken mods directory turns this test
    // into an expensive way of running no mods at all and still passing.
    CHECK(result.modsLoaded >= 4);

    // And rollback actually happened, for the same reason.
    CHECK(result.rollbacks > 100);

    // And the mods were reached. Item traffic here is emergent — it is funded by
    // off-ball tackles, so it cannot simply be dialled up — which makes it exactly
    // the kind of coverage that can quietly go to zero when something upstream
    // changes. If it does, this should say so rather than keep passing on the
    // strength of a roster nobody rolled back.
    CHECK(result.itemsUsed > 0);
    CHECK(result.projectileHits > 0);

    CAPTURE(result.firstMismatch);
    CHECK(result.comparedTicks > 1000);
    CHECK(result.mismatchedTicks == 0);
}

TEST_CASE("mod state holds up on a link bad enough to roll back constantly") {
    // Deeper rollbacks than the gate, because the failure mode this is hunting
    // scales with how far back the driver has to go: host-side state that is not in
    // the snapshot is only wrong for as long as the re-simulation is, so a shallow
    // rollback can hide it and a deep one cannot.
    const ChaosResult result = runChaos(/*steps=*/2400, /*latency=*/8, /*jitter=*/6,
                                        /*loss=*/0.10f, /*seed=*/0xBAD11E7);

    MESSAGE("bad link: " << result.rollbacks << " rollbacks, " << result.itemsUsed
                         << " items used, " << result.projectileHits << " projectile hits");

    CAPTURE(result.firstMismatch);
    CHECK(result.mismatchedTicks == 0);
}

// The property the two-peer comparison can only test by luck: a rollback must not
// change the outcome.
//
// One machine, one set of inputs, run twice. The first run is handed every input
// as soon as it exists and never rolls back. The second is handed the same inputs
// late, so the driver guesses, is corrected, and re-simulates — hundreds of times.
// Identical inputs and a deterministic simulation mean the two runs must end on
// the same state, and any difference is state that survived a rollback which
// should have undone it.
//
// This is the shape that catches host-side mod state specifically. `strikers.state`
// travels in the snapshot and is covered by the hash, so a mod that obeys the
// contract is safe by construction. What is not covered is anything the *host*
// keeps on a mod's behalf — the ledger of which Lua callbacks belong to which
// spawned projectile, for one — and that is invisible to a two-peer test unless a
// projectile happens to be struck inside a rollback window on one side only.
namespace {

std::uint64_t runToTick(Tick target, bool induceRollbacks, int& rollbacks, int& hits) {
    TuningStore tuning;
    tuning.loadAll(resolveTuningDirectory(FOOTIE_TUNING_DIR, "."));
    TuningTables tables = tuning.tables();
    tables.rules.itemSpawnCooldownTicks = 20;
    tables.combat.awardItemWhenBallLoose = true;

    RollbackConfig config;
    config.inputDelayTicks = 2;
    config.maxRollbackTicks = 8;
    config.historyTicks = 24;
    config.activeSlotMask = 0x3;

    Peer peer(0xC0FFEE, 0, config, tables, resolveModsDirectory(FOOTIE_MODS_DIR, "."));
    int localHits = 0;
    peer.sim.world().bus.subscribeSim<OnHazardHit>([&](const OnHazardHit&) { ++localHits; });

    int step = 0;
    while (peer.sim.currentTick() < target) {
        peer.driver.submitLocal(0, chaosInput(0, peer.sim.currentTick() + 2));

        // Slot 1's frames are a pure function of their tick, so both runs feed the
        // driver exactly the same input for exactly the same tick. Only *when* it
        // learns them differs.
        if (induceRollbacks) {
            if (step >= 6) {
                const Tick knowable = static_cast<Tick>(step) - 6 + 2;
                peer.driver.submitRemote(1, knowable, chaosInput(1, knowable));
            }
        } else {
            peer.driver.submitRemote(1, peer.sim.currentTick() + 2,
                                     chaosInput(1, peer.sim.currentTick() + 2));
        }

        peer.driver.advance();
        peer.sim.world().bus.clearFrameEvents();
        ++step;

        // A guard against a stall turning into an infinite loop rather than a
        // failure anybody can read.
        if (step > static_cast<int>(target) * 4) break;
    }

    rollbacks = peer.driver.stats().rollbacks;
    hits = localHits;

    // Compared at a *settled* tick, not the live one. The corrected run's last
    // few ticks are predictions whose corrections never arrive — the loop is
    // over — and two runs disagreeing about ticks that are still speculation is
    // not rollback changing anything, it is speculation being speculation. The
    // first version compared live states and passed only while the input skew
    // happened to leave no tail; the hazard content shifted the timing and the
    // comparison started failing with every confirmed tick in agreement.
    std::uint64_t settled = 0;
    const Tick compareAt = target - 20;
    if (!peer.driver.snapshotHash(compareAt, settled)) return 0;
    return settled;
}

}  // namespace

TEST_CASE("rolling back does not change what happened") {
    constexpr Tick kTarget = 2400;

    int cleanRollbacks = 0;
    int cleanHits = 0;
    const std::uint64_t clean = runToTick(kTarget, /*induceRollbacks=*/false, cleanRollbacks,
                                          cleanHits);

    int correctedRollbacks = 0;
    int correctedHits = 0;
    const std::uint64_t corrected = runToTick(kTarget, /*induceRollbacks=*/true,
                                              correctedRollbacks, correctedHits);

    MESSAGE("clean run: " << cleanRollbacks << " rollbacks, " << cleanHits
                          << " projectile hits; corrected run: " << correctedRollbacks
                          << " rollbacks, " << correctedHits << " projectile hits");

    // The runs have to be genuinely different journeys to the same place, or this
    // proves nothing.
    CHECK(cleanRollbacks == 0);
    CHECK(correctedRollbacks > 100);
    // And the mod code under test has to have run at all.
    CHECK(cleanHits > 0);

    CHECK(clean == corrected);
}

// The mechanism, on its own, with the timing chosen rather than hoped for.
//
// The chaos runs above can only catch this when a projectile happens to strike a
// *player* inside a rollback window, and bombs mostly hit the ground — where the
// mod's callback only plays a sound, so skipping it changes nothing anybody can
// measure. Twenty-two skipped callbacks in one two-thousand-tick run went by
// under a green test. So this arranges the case directly: a bomb, victims standing
// in its path, and a re-simulation placed deliberately across the moment it lands.
//
// The property asserted is the one rollback rests on — re-simulating a tick
// produces what simulating it produced — and it is asserted on the whole state
// hash rather than on the stun, so it holds whatever the mod's callback happens to
// do. Before the ledger was swept lazily, the first pass knocked the victim down
// and the replay left him on his feet, because the host threw the callbacks away
// the moment the bomb landed, and "the bomb landed" is exactly the kind of fact a
// rollback exists to undo.
TEST_CASE("a projectile's callbacks survive the tick being re-simulated") {
    TuningStore tuning;
    tuning.loadAll(resolveTuningDirectory(FOOTIE_TUNING_DIR, "."));

    Simulation sim(0xB0B5EED);
    World& world = sim.world();
    world.tuning = tuning.tables();

    ModHost mods;
    mods.attach(world);
    ModHostOptions options;
    options.modsDirectory = resolveModsDirectory(FOOTIE_MODS_DIR, ".");
    options.seed = 0xB0B5EED;
    REQUIRE(mods.loadAll(options) >= 1);

    const BallScene scene = spawnMatchScene(world, 1);
    REQUIRE(world.registry.valid(scene.player));
    REQUIRE(world.itemTable.count > 0);

    // Line the opposition up in front of the thrower. The bomb leaves at 18 m/s
    // with 6 m/s of lift under -22 gravity, so it is back at chest height around
    // ten metres out; victims stand either side of that so the test does not depend
    // on the arc to the centimetre.
    std::vector<entt::entity> victims;
    for (auto [entity, team] : world.registry.view<CTeam>().each()) {
        if (team.team == 1 && team.role != Role::Keeper) victims.push_back(entity);
    }
    REQUIRE(victims.size() >= 3);
    std::sort(victims.begin(), victims.end());

    // Everyone is held in place for the duration. The rules layer runs a formation
    // reset at kickoff and the AI walks people around afterwards, so a wall built
    // once is gone by the time the bomb arrives. Pinning happens inside the step
    // below, before the tick, so the replayed pass pins exactly as the first one
    // did and the two remain comparable.
    // Which entity the human is actually driving. Control migrates to whoever is
    // nearest the ball, so the thrower is not necessarily the one the scene handed
    // back — a detail worth resolving rather than assuming, since giving the bomb
    // to the wrong man simply produces no throw at all.
    const auto controlled = [&]() {
        for (auto [entity, human] : world.registry.view<CHumanControlled>().each()) {
            if (human.slot == 0) return entity;
        }
        return entt::entity{entt::null};
    };

    // By name, never by index: ids[0] is whichever mod registered first, and
    // the example mod — loading at a higher priority than the base content —
    // once turned this into a test that armed everyone with beachballs and
    // waited for an AI to throw a joke it never found funny enough.
    const ContentId bomb = ModHost::internContent("base-items/bomb");

    const auto pin = [&]() {
        // Both pockets always hold a bomb. The human throws team 0's on a
        // cadence below — with team pockets the press fires from whichever
        // character slot 0 happens to control, so the old trick of arming
        // every character and waiting for an AI to throw is no longer needed
        // (and no longer works: an AI teammate keeps its hands off a pocket
        // that belongs to a human's team).
        for (auto& pocket : world.teamItems) {
            if (pocket.count == 0) pocket.add(bomb);
        }
        const entt::entity thrower = controlled();
        if (world.registry.valid(thrower)) {
            world.registry.get<CTransform>(thrower).pos = Vec3{-6.0f, 0.0f, 0.0f};
        }
        for (std::size_t i = 0; i < victims.size(); ++i) {
            world.registry.get<CTransform>(victims[i]).pos =
                Vec3{-6.0f + 3.0f + 1.6f * static_cast<float>(i), 0.0f, 0.0f};
        }
    };

    // Watch for the case that matters: a projectile striking a player, as opposed
    // to the ground.
    bool hitAPlayerThisTick = false;
    world.bus.subscribeSim<OnHazardHit>([&](const OnHazardHit& e) {
        if (e.victim != kNoEntity) hitAPlayerThisTick = true;
    });

    int itemsUsed = 0;
    world.bus.subscribeSim<OnItemUse>([&](const OnItemUse&) { ++itemsUsed; });

    const auto step = [&](std::uint32_t held) {
        pin();
        InputFrame frame;
        frame.held = held;
        world.humanInput[0] = frame;
        hitAPlayerThisTick = false;
        sim.tick();
        world.bus.clearFrameEvents();
    };

    // Past the kickoff, so nothing is swallowed by the restart — then the
    // human lobs a bomb every couple of seconds.
    for (int i = 0; i < 400 && itemsUsed == 0; ++i) {
        step(i > 150 && i % 40 == 0 ? bit(Button::UseItem) : 0u);
    }
    REQUIRE(itemsUsed > 0);

    int replayed = 0;
    for (int i = 0; i < 1200 && replayed == 0; ++i) {
        // The state as it stood before this tick ran, which is what a rollback
        // would restore.
        SimSnapshotState before;
        saveSimState(world, before);

        step(0);
        if (!hitAPlayerThisTick) continue;

        const std::uint64_t firstPass = world.stateHash();

        // Now do exactly what the rollback driver does: go back and run it again.
        REQUIRE(restoreSimState(world, before));
        step(0);
        const std::uint64_t replayedPass = world.stateHash();

        CHECK(hitAPlayerThisTick);          // it must land again, not vanish
        CHECK(firstPass == replayedPass);
        ++replayed;
    }

    // If the bomb never hit anybody the test proved nothing, and should say so
    // rather than pass quietly.
    CHECK(replayed == 1);
}

// The rejoin half of the same story.
//
// A rejoining peer receives the world — including a bomb in mid-air — but builds
// its ModHost fresh. With callbacks keyed by entity, the arriving peer had a
// projectile and no idea what it meant: the hit ran the mod's handler on every
// machine except the one that just came back, and the stun the handler applies
// made the difference visible to the tripwire within seconds. Content-keyed
// callbacks are re-registered by the mod's own init when it loads, before the
// world arrives, so a projectile the rejoiner never saw thrown still lands with
// its meaning attached.
//
// This is deliberately not staged through a Session. A bomb is airborne for
// about fifty ticks, and a real drop-takeover-rejoin-transfer dance takes four
// times that, so a session-level version can only catch the window by luck — a
// first attempt at one ran twenty-four thousand steps and caught it zero times.
// The soak already proves the session machinery; what needs proving here is the
// transfer itself, so the test performs exactly what the transfer does — save on
// one machine, load into a fresh simulation with a freshly loaded ModHost — at
// the one moment that matters, with the bomb just off the boot.
TEST_CASE("a rejoiner inherits the projectiles already in flight") {
    TuningStore tuning;
    tuning.loadAll(resolveTuningDirectory(FOOTIE_TUNING_DIR, "."));
    const std::string modsDirectory = resolveModsDirectory(FOOTIE_MODS_DIR, ".");
    constexpr std::uint64_t kSeed = 0xB0071E6ULL;

    const auto setUp = [&](Simulation& sim, ModHost& mods) {
        World& world = sim.world();
        world.tuning = tuning.tables();
        mods.attach(world);
        ModHostOptions options;
        options.modsDirectory = modsDirectory;
        options.seed = kSeed;
        REQUIRE(mods.loadAll(options) >= 1);
        world.arenaTable.chosen = ModHost::internContent("base-arenas/thunder-dome");
        // Nobody human: the throwers have to be AI-driven, because the AI is what
        // decides to press the item button, and a human slot with no human behind
        // it presses nothing forever.
        spawnMatchScene(world, 0);
    };

    // Everyone is handed a bomb every tick. A component write, which sticks —
    // unlike a transform write on a character, whose kinematic controller is the
    // authority on where it stands and quietly puts it back. An earlier draft of
    // this test "pinned" a wall of victims in front of a thrower that way, and the
    // wall never existed: the bomb it followed flew from the far corner of the
    // pitch, hit the grass, and proved nothing.
    const auto step = [](Simulation& sim, ContentId bomb) {
        for (auto& pocket : sim.world().teamItems) {
            if (pocket.count == 0) pocket.add(bomb);
        }
        sim.tick();
        sim.world().bus.clearFrameEvents();
    };

    // Where a bomb lands is the AI's business, not this test's — so instead of
    // arranging a hit, a probe run finds one. The simulation is deterministic:
    // the same seed and the same inputs make the probe's future everyone else's
    // future, so "a bomb spawned at step S will strike a player at step H" is a
    // fact the real run can bank on.
    struct Probe {
        int spawnStep = -1;
        int hitStep = -1;
        EntityId bomb = kNoEntity;
    } probe;
    {
        Simulation scout(kSeed);
        ModHost scoutMods;
        setUp(scout, scoutMods);
        REQUIRE(scout.world().itemTable.count > 0);
        const ContentId bombId = ModHost::internContent("base-items/bomb");

        std::map<EntityId, int> spawnedAt;
        int now = 0;
        scout.world().bus.subscribeSim<OnHazardHit>([&](const OnHazardHit& e) {
            if (probe.bomb != kNoEntity || e.victim == kNoEntity) return;
            const auto found = spawnedAt.find(e.hazardEntity);
            if (found != spawnedAt.end()) {
                probe = Probe{found->second, now, e.hazardEntity};
            }
        });

        for (now = 0; now < 8000 && probe.bomb == kNoEntity; ++now) {
            step(scout, bombId);
            for (auto [entity, projectile] :
                 scout.world().registry.view<const CModProjectile>().each()) {
                spawnedAt.emplace(World::toId(entity), now);
            }
        }
    }
    REQUIRE(probe.bomb != kNoEntity);
    REQUIRE(probe.hitStep > probe.spawnStep);

    // The original machine replays to the moment that bomb is in the air.
    Simulation original(kSeed);
    ModHost originalMods;
    setUp(original, originalMods);
    World& worldA = original.world();
    const ContentId bombId = ModHost::internContent("base-items/bomb");
    for (int i = 0; i <= probe.spawnStep; ++i) step(original, bombId);
    REQUIRE(worldA.registry.valid(World::fromId(probe.bomb)));

    SimSnapshotState transfer;
    saveSimState(worldA, transfer);

    // The rejoiner: a fresh process in all but name. Its mod registers the bomb's
    // behaviour during loadAll, before the world arrives — that ordering is the
    // whole fix.
    Simulation rejoiner(kSeed);
    ModHost rejoinerMods;
    setUp(rejoiner, rejoinerMods);
    REQUIRE(restoreSimState(rejoiner.world(), transfer));
    REQUIRE(rejoiner.world().registry.valid(World::fromId(probe.bomb)));

    // Only the inherited bomb counts. Bombs thrown after the transfer are spawned
    // by both machines' own mods and work on each side's own ledger — they cannot
    // tell an inherited ledger from a fresh one.
    int hitsOnOriginal = 0;
    int hitsOnRejoiner = 0;
    worldA.bus.subscribeSim<OnHazardHit>([&](const OnHazardHit& e) {
        if (e.victim != kNoEntity && e.hazardEntity == probe.bomb) ++hitsOnOriginal;
    });
    rejoiner.world().bus.subscribeSim<OnHazardHit>([&](const OnHazardHit& e) {
        if (e.victim != kNoEntity && e.hazardEntity == probe.bomb) ++hitsOnRejoiner;
    });

    // Lockstep from the transferred tick: same worlds, same inputs, and therefore
    // — if the rejoiner really inherited everything — the same match, tick for
    // tick, through the bomb striking its victim and well past the knockdown.
    const int lockstep = (probe.hitStep - probe.spawnStep) + 120;
    for (int i = 0; i < lockstep; ++i) {
        step(original, bombId);
        step(rejoiner, bombId);
        CAPTURE(i);
        REQUIRE(worldA.stateHash() == rejoiner.world().stateHash());
    }

    // And the inherited bomb did land on somebody, on both machines — the probe
    // promised it would, and without it the lockstep could be two uneventful
    // matches agreeing about nothing.
    REQUIRE(hitsOnOriginal == 1);
    CHECK(hitsOnRejoiner == 1);
}
