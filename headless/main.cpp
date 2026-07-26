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
#include "footie/sim/simulation.h"

namespace {

struct Options {
    fb::TickCount ticks = 3600;      // one minute of simulation
    std::uint64_t seed = 0x5052494b45525321ULL;
    fb::TickCount hashInterval = 60;  // print a hash once per simulated second
    bool quiet = false;
    bool listEvents = false;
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

    fb::Simulation sim(opts.seed);
    fb::spawnDebugScene(sim.world(), /*humanSlots=*/0, /*driftingCapsules=*/6);

    // Tap the bus so the run reports what the simulation actually emitted —
    // the cheapest possible check that events are flowing.
    std::size_t eventCount = 0;
    sim.world().bus.subscribeSimAll([&](const fb::EventEnvelope&) { ++eventCount; });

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
