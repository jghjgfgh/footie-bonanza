#pragma once

// Tick timing constants (DESIGN.md 3.1).
//
// The simulation runs at a fixed 60 Hz and NEVER sees wall-clock delta time.
// Anything in sim/ that needs a duration counts ticks. `Tick` is the absolute
// tick index since match start; `TickCount` is a relative duration.

#include <cstdint>

namespace fb {

using Tick = std::uint64_t;
using TickCount = std::uint32_t;

inline constexpr int kTicksPerSecond = 60;
inline constexpr double kTickDt = 1.0 / static_cast<double>(kTicksPerSecond);
inline constexpr float kTickDtF = 1.0f / 60.0f;

// Ceiling conversion so "0.1 seconds" never rounds down to a tick less of
// invulnerability than a designer asked for.
constexpr TickCount secondsToTicks(double seconds) {
    const double t = seconds * static_cast<double>(kTicksPerSecond);
    const auto whole = static_cast<TickCount>(t);
    return (static_cast<double>(whole) < t) ? whole + 1u : whole;
}

constexpr double ticksToSeconds(TickCount ticks) {
    return static_cast<double>(ticks) * kTickDt;
}

}  // namespace fb
