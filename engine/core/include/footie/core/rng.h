#pragma once

// Deterministic random number generation (DESIGN.md 3.5 rule 2).
//
// The simulation has exactly one source of randomness: a PCG32 seeded at match
// start. Consumers draw from named substreams split off that seed, so adding a
// consumer (or installing a mod) cannot shift the numbers another consumer sees
// — which is what keeps a vanilla replay valid after a mod is installed.
//
// std::mt19937 is deliberately not used: its size makes snapshotting it every
// tick for rollback (DESIGN.md 3.7) needlessly expensive, and libstdc++/MSVC
// distribution implementations differ, which would break cross-platform hashes.

#include <cstdint>
#include <string_view>

#include "footie/core/math.h"

namespace fb {

// Substream identity. Adding a new consumer means adding an enumerator here;
// each gets an independent sequence from the same match seed.
enum class RngStream : std::uint64_t {
    Ai = 1,
    Keeper = 2,
    Items = 3,
    Hazards = 4,
    Presentation = 5,  // cosmetic only — never read by sim state
    Mods = 6,          // per-mod substreams are split further off this one
    Test = 7,
};

class Pcg32 {
public:
    constexpr Pcg32() = default;
    constexpr explicit Pcg32(std::uint64_t seed, std::uint64_t sequence = 0xda3e39cb94b95bdbULL) {
        state_ = 0u;
        inc_ = (sequence << 1u) | 1u;
        stepInternal();
        state_ += seed;
        stepInternal();
    }

    constexpr std::uint32_t next() {
        const std::uint64_t old = state_;
        stepInternal();
        const auto xorshifted = static_cast<std::uint32_t>(((old >> 18u) ^ old) >> 27u);
        const auto rot = static_cast<std::uint32_t>(old >> 59u);
        return (xorshifted >> rot) | (xorshifted << ((~rot + 1u) & 31u));
    }

    // Uniform in [0, bound). Uses rejection sampling so the result is unbiased
    // and — unlike a modulo or floating-point scaling — identical everywhere.
    constexpr std::uint32_t nextBelow(std::uint32_t bound) {
        if (bound == 0u) return 0u;
        const std::uint32_t threshold = (~bound + 1u) % bound;
        for (;;) {
            const std::uint32_t r = next();
            if (r >= threshold) return r % bound;
        }
    }

    // Inclusive integer range.
    constexpr std::int32_t range(std::int32_t lo, std::int32_t hi) {
        if (hi <= lo) return lo;
        const auto span = static_cast<std::uint32_t>(hi - lo) + 1u;
        return lo + static_cast<std::int32_t>(nextBelow(span));
    }

    // Uniform in [0, 1). Built from 24 bits so every result is exactly
    // representable as a float and the mapping is platform-independent.
    float unitFloat() {
        return static_cast<float>(next() >> 8u) * (1.0f / 16777216.0f);
    }

    float rangeFloat(float lo, float hi) { return lo + (hi - lo) * unitFloat(); }

    bool chance(float probability) { return unitFloat() < probability; }

    // Uniform direction on the XZ plane.
    Vec3 unitVectorXZ() {
        const float angle = rangeFloat(0.0f, 2.0f * kPi);
        return {std::sin(angle), 0.0f, std::cos(angle)};
    }

    constexpr std::uint64_t state() const { return state_; }
    constexpr std::uint64_t increment() const { return inc_; }

    // Rebuilds a generator from a previously observed state() and increment().
    // For snapshots: the seeding constructor scrambles its arguments, so a
    // generator "restored" through it would be a different generator — this puts
    // back the exact machine that was saved, next draw and all.
    static constexpr Pcg32 fromRaw(std::uint64_t state, std::uint64_t increment) {
        Pcg32 rng;
        rng.state_ = state;
        rng.inc_ = increment;
        return rng;
    }

    constexpr bool operator==(const Pcg32&) const = default;

private:
    constexpr void stepInternal() {
        state_ = state_ * 6364136223846793005ULL + inc_;
    }

    std::uint64_t state_ = 0x853c49e6748fea9bULL;
    std::uint64_t inc_ = 0xda3e39cb94b95bdbULL;
};

static_assert(std::is_trivially_copyable_v<Pcg32>,
              "Pcg32 is snapshotted every tick under rollback; it must be memcpy-able");

// Splits a match seed into per-stream generators. Held by the simulation and
// snapshotted wholesale.
class RngSet {
public:
    RngSet() = default;
    explicit RngSet(std::uint64_t matchSeed) { reseed(matchSeed); }

    void reseed(std::uint64_t matchSeed) {
        seed_ = matchSeed;
        for (std::size_t i = 0; i < kStreamCount; ++i) {
            streams_[i] = Pcg32(mix(matchSeed, i), static_cast<std::uint64_t>(i) * 2u + 1u);
        }
    }

    Pcg32& stream(RngStream s) { return streams_[static_cast<std::size_t>(s)]; }
    const Pcg32& stream(RngStream s) const { return streams_[static_cast<std::size_t>(s)]; }

    // Mods get a substream derived from their id hash, so one mod's draws never
    // perturb another's (DESIGN.md 6.4, decision #16).
    Pcg32 modStream(std::uint64_t modIdHash) const {
        return Pcg32(mix(seed_, 0x4d4f44u ^ modIdHash), modIdHash | 1u);
    }

    std::uint64_t seed() const { return seed_; }

private:
    static constexpr std::size_t kStreamCount = 16;

    static constexpr std::uint64_t mix(std::uint64_t seed, std::uint64_t salt) {
        std::uint64_t z = seed + 0x9e3779b97f4a7c15ULL * (salt + 1u);
        z = (z ^ (z >> 30u)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27u)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31u);
    }

    std::uint64_t seed_ = 0;
    Pcg32 streams_[kStreamCount]{};
};

static_assert(std::is_trivially_copyable_v<RngSet>);

}  // namespace fb
