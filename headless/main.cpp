// Headless simulation runner.
//
// Runs the simulation with no window, no GL and no raylib linked. Two jobs:
//
//   1. Prove the layering holds. If anything in engine/sim ever acquires a
//      dependency on the presentation layer, this executable stops linking.
//   2. Be the harness for determinism work — it prints the rolling state hash
//      that the determinism tests and (Phase 8) desync detection compare.

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "footie/core/log.h"
#include "footie/sim/scenario.h"
#include <cstring>
#include "footie/sim/components.h"
#include "footie/sim/world.h"
#include "footie/headless/match_stats.h"
#include "footie/sim/simulation.h"

namespace {

struct Options {
    fb::TickCount ticks = 3600;      // one minute of simulation
    std::uint64_t seed = 0x5052494b45525321ULL;
    fb::TickCount hashInterval = 60;  // print a hash once per simulated second
    bool quiet = false;
    bool listEvents = false;
    bool dumpState = false;

    // Play real 5v5 matches and report what happened, rather than running the debug
    // scene. The only way to see whether the game is any good without playing it a
    // hundred times by hand.
    bool matchStats = false;
    int matches = 1;
    int difficulty = 3;   // the last level defined, which is what a player gets
};

void printUsage() {
    std::puts(
        "footie-headless — run the simulation with no renderer\n"
        "\n"
        "  --ticks N          number of 60Hz ticks to run (default 3600)\n"
        "  --seed N           match seed (default 5787283494857438497)\n"
        "  --hash-interval N  print the rolling state hash every N ticks (0 = only final)\n"
        "  --list-events      print the event catalog and exit\n"
        "  --quiet            print only the final hash\n"
        "  --match-stats      play whole 5v5 matches and report what happened\n"
        "  --matches N        how many, for --match-stats (default 1)\n"
        "  --difficulty N     AI level index (default 3, the shipped default)\n"
        "  --dump-state       print every entity's state as raw bits, for diffing\n"
        "                     two machines against each other\n"
        "  --help\n");
}

bool parseU64(std::string_view text, std::uint64_t& out) {
    const auto* begin = text.data();
    const auto* end = text.data() + text.size();
    const auto result = std::from_chars(begin, end, out);
    return result.ec == std::errc{} && result.ptr == end;
}

bool parseArgs(int argc, char** argv, Options& opts) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        const auto needValue = [&](std::uint64_t& target) {
            if (i + 1 >= argc || !parseU64(argv[i + 1], target)) {
                std::fprintf(stderr, "error: %.*s needs a numeric value\n",
                             static_cast<int>(arg.size()), arg.data());
                return false;
            }
            ++i;
            return true;
        };

        if (arg == "--help" || arg == "-h") {
            printUsage();
            std::exit(0);
        } else if (arg == "--match-stats") {
            opts.matchStats = true;
        } else if (arg == "--matches") {
            std::uint64_t count = 0;
            if (!needValue(count)) return false;
            opts.matches = static_cast<int>(count);
        } else if (arg == "--difficulty") {
            std::uint64_t level = 0;
            if (!needValue(level)) return false;
            opts.difficulty = static_cast<int>(level);
        } else if (arg == "--dump-state") {
            opts.dumpState = true;
        } else if (arg == "--quiet") {
            opts.quiet = true;
        } else if (arg == "--list-events") {
            opts.listEvents = true;
        } else if (arg == "--ticks") {
            std::uint64_t v = 0;
            if (!needValue(v)) return false;
            opts.ticks = static_cast<fb::TickCount>(v);
        } else if (arg == "--seed") {
            if (!needValue(opts.seed)) return false;
        } else if (arg == "--hash-interval") {
            std::uint64_t v = 0;
            if (!needValue(v)) return false;
            opts.hashInterval = static_cast<fb::TickCount>(v);
        } else {
            std::fprintf(stderr, "error: unknown argument %.*s\n",
                         static_cast<int>(arg.size()), arg.data());
            printUsage();
            return false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    Options opts;
    if (!parseArgs(argc, argv, opts)) return 2;

    if (opts.listEvents) {
        std::printf("event catalog (%zu events, v1):\n", fb::kEventTypeCount);
        for (std::size_t i = 0; i < fb::kEventTypeCount; ++i) {
            std::printf("  %2zu  %s\n", i, fb::eventName(i));
        }
        return 0;
    }

    if (opts.quiet) fb::setLogLevel(fb::LogLevel::Warn);

    if (opts.matchStats) {
        fb::setLogLevel(fb::LogLevel::Warn);
        fb::printMatchStats(fb::playMatches(opts.matches, opts.difficulty,
                                            /*halfLengthTicks=*/0, opts.seed));
        return 0;
    }

    // Raw bits, because the question this answers is "are these two machines
    // computing the same number", and a decimal rendering hides the last bit —
    // which is exactly where a desync starts.
    const auto bitsOf = [](float v) {
        std::uint32_t b = 0;
        std::memcpy(&b, &v, sizeof(b));
        return static_cast<unsigned long>(b);
    };

    fb::Simulation sim(opts.seed);
    fb::spawnDebugScene(sim.world(), /*humanSlots=*/0, /*driftingCapsules=*/6);

    // Tap the bus so the run reports what the simulation actually emitted —
    // the cheapest possible check that events are flowing.
    std::size_t eventCount = 0;
    sim.world().bus.subscribeSimAll([&](const fb::EventEnvelope&) { ++eventCount; });

    if (opts.dumpState) {
        // Before any tick, so a difference here means the two machines did not
        // even build the same world.
        std::printf("--- spawn ---\n");
        for (const auto entity : sim.world().registry.view<entt::entity>()) {
            const auto* t = sim.world().registry.try_get<fb::CTransform>(entity);
            if (t == nullptr) continue;
            std::printf("e%-3u pos %08lx %08lx %08lx\n",
                        static_cast<unsigned>(fb::World::toId(entity)), bitsOf(t->pos.x),
                        bitsOf(t->pos.y), bitsOf(t->pos.z));
        }
    }

    if (!opts.quiet) {
        std::printf("running %u ticks @ %d Hz (seed %llu)\n",
                    opts.ticks, fb::kTicksPerSecond,
                    static_cast<unsigned long long>(opts.seed));
    }

    for (fb::TickCount i = 0; i < opts.ticks; ++i) {
        sim.tick();

        // Presentation would drain here every frame; headless has no
        // presentation, so drop the queue to keep memory flat over long runs.
        sim.world().bus.clearFrameEvents();

            if (opts.dumpState) {
            std::printf("--- tick %llu ---\n",
                        static_cast<unsigned long long>(sim.currentTick()));
            for (int stream = 1; stream <= 7; ++stream) {
                const fb::Pcg32& rng = sim.world().rng.stream(static_cast<fb::RngStream>(stream));
                std::printf("rng%d %016llx\n", stream,
                            static_cast<unsigned long long>(rng.state()));
            }
            for (const auto entity : sim.world().registry.view<entt::entity>()) {
                const auto id = static_cast<unsigned>(fb::World::toId(entity));
                if (const auto* t = sim.world().registry.try_get<fb::CTransform>(entity)) {
                    std::printf("e%-3u pos %08lx %08lx %08lx rot %08lx %08lx %08lx %08lx\n", id,
                                bitsOf(t->pos.x), bitsOf(t->pos.y), bitsOf(t->pos.z),
                                bitsOf(t->rot.x), bitsOf(t->rot.y), bitsOf(t->rot.z),
                                bitsOf(t->rot.w));
                }
                if (const auto* v = sim.world().registry.try_get<fb::CVelocity>(entity)) {
                    std::printf("e%-3u vel %08lx %08lx %08lx\n", id, bitsOf(v->linear.x),
                                bitsOf(v->linear.y), bitsOf(v->linear.z));
                }
                if (const auto* c = sim.world().registry.try_get<fb::CCharController>(entity)) {
                    std::printf("e%-3u ctl yaw %08lx vel %08lx %08lx %08lx\n", id, bitsOf(c->yaw),
                                bitsOf(c->velocity.x), bitsOf(c->velocity.y),
                                bitsOf(c->velocity.z));
                }
            }
        }

        if (!opts.quiet && opts.hashInterval > 0 && (i + 1) % opts.hashInterval == 0) {
            std::printf("  tick %6llu  hash %016llx\n",
                        static_cast<unsigned long long>(sim.currentTick()),
                        static_cast<unsigned long long>(sim.world().stateHash()));
        }
    }

    std::printf("final tick %llu  hash %016llx  events %zu\n",
                static_cast<unsigned long long>(sim.currentTick()),
                static_cast<unsigned long long>(sim.world().stateHash()),
                eventCount);
    return 0;
}
