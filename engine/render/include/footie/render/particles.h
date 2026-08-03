#pragma once

// Particles (DESIGN.md 5.2).
//
// Presentation-side, pooled, and deliberately dumb: position, velocity, colour,
// life. No collision, no sorting, no per-particle allocation. They exist to make a
// hit read as a hit, and the moment they start needing to interact with anything
// they have stopped being juice and started being gameplay — which would have to
// live in the simulation instead.
//
// Driven entirely off the drained presentation event queue, and seeded from a
// presentation-only RNG stream: two machines watching the same match are allowed
// to see different sparks.

#include <cstdint>
#include <vector>

#include "footie/core/math.h"
#include "footie/core/rng.h"
#include "footie/core/tuning.h"

namespace fb {

enum class ParticleKind : std::uint8_t {
    Dust,      // a tackle, a slide — kicked up from the grass
    Spark,     // the fence
    Confetti,  // a goal
};

class ParticleSystem {
public:
    // A fixed pool, sized from tuning on the first burst. Overflow overwrites the
    // oldest particle rather than growing: a frame that wants two thousand sparks
    // is a bug, and dropping the oldest is the failure that looks like nothing.
    void burst(ParticleKind kind, Vec3 at, int count, const JuiceTuning& tuning,
               Vec3 direction = Vec3{0.0f, 1.0f, 0.0f});

    // Mod-declared effects: the same spark physics in whatever colour the
    // content asked for, with a little per-particle variance so a burst reads
    // as material rather than as a solid-colour glitch.
    void burstColored(Vec3 at, int count, std::uint8_t r, std::uint8_t g, std::uint8_t b,
                      const JuiceTuning& tuning, Vec3 direction = Vec3{0.0f, 1.0f, 0.0f});

    void update(float realDt, const JuiceTuning& tuning);
    void draw() const;
    void clear() { particles_.clear(); }

    int liveCount() const;

private:
    struct Particle {
        Vec3 position{};
        Vec3 velocity{};
        float life = 0.0f;      // seconds remaining
        float maxLife = 1.0f;
        float size = 0.1f;
        std::uint8_t r = 255, g = 255, b = 255;
        bool spin = false;      // confetti tumbles; dust does not
    };

    std::vector<Particle> particles_;
    std::size_t next_ = 0;      // round-robin overwrite point when full
    Pcg32 rng_{0xC0FFEEu};      // presentation stream: never read by the sim
};

}  // namespace fb
