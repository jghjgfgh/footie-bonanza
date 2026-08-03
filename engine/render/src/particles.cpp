#include "footie/render/particles.h"

#include <algorithm>
#include <cmath>

#include <raylib.h>
#include <rlgl.h>

namespace fb {
namespace {

Vec3 scatter(Pcg32& rng, Vec3 direction, float spread, float speed) {
    // A cone around the given direction. Cheap and good enough: debris does not
    // need a distribution, it needs to not all go the same way.
    const Vec3 jitter{rng.rangeFloat(-spread, spread), rng.rangeFloat(-spread * 0.4f, spread),
                      rng.rangeFloat(-spread, spread)};
    const Vec3 combined = direction + jitter;
    const float length = std::sqrt(lengthSq(combined));
    if (length < 1e-4f) return Vec3{0.0f, speed, 0.0f};
    return combined * (speed / length);
}

}  // namespace

void ParticleSystem::burst(ParticleKind kind, Vec3 at, int count, const JuiceTuning& tuning,
                           Vec3 direction) {
    if (count <= 0) return;
    const auto capacity = static_cast<std::size_t>(std::max(1, tuning.maxParticles));
    particles_.reserve(capacity);

    for (int i = 0; i < count; ++i) {
        Particle particle;
        particle.position = at;

        switch (kind) {
            case ParticleKind::Dust:
                particle.velocity = scatter(rng_, direction, 0.9f, rng_.rangeFloat(1.2f, 3.4f));
                particle.maxLife = tuning.dustLifeSeconds * rng_.rangeFloat(0.7f, 1.2f);
                particle.size = rng_.rangeFloat(0.06f, 0.14f);
                // Grass and dirt, not smoke: a warm grey-brown reads as kicked-up
                // pitch rather than as an explosion.
                particle.r = static_cast<std::uint8_t>(rng_.range(150, 190));
                particle.g = static_cast<std::uint8_t>(rng_.range(140, 175));
                particle.b = static_cast<std::uint8_t>(rng_.range(110, 140));
                break;

            case ParticleKind::Spark:
                particle.velocity = scatter(rng_, direction, 1.3f, rng_.rangeFloat(3.0f, 9.0f));
                particle.maxLife = tuning.sparkLifeSeconds * rng_.rangeFloat(0.5f, 1.1f);
                particle.size = rng_.rangeFloat(0.04f, 0.09f);
                particle.r = 255;
                particle.g = static_cast<std::uint8_t>(rng_.range(200, 255));
                particle.b = static_cast<std::uint8_t>(rng_.range(90, 180));
                break;

            case ParticleKind::Confetti:
                // Spread across the pitch rather than fired from one point: a goal
                // celebration is weather, not a firework, and a column of confetti
                // over one spot is invisible from a camera framing the whole play.
                particle.position = at + Vec3{rng_.rangeFloat(-11.0f, 11.0f),
                                              rng_.rangeFloat(-1.0f, 3.0f),
                                              rng_.rangeFloat(-7.0f, 7.0f)};
                particle.velocity = scatter(rng_, Vec3{0.0f, -0.2f, 0.0f}, 0.6f,
                                            rng_.rangeFloat(1.0f, 3.0f));
                particle.maxLife = tuning.confettiLifeSeconds * rng_.rangeFloat(0.6f, 1.3f);
                particle.size = rng_.rangeFloat(0.10f, 0.20f);
                particle.spin = true;
                // Team colours plus gold, so a goal celebration belongs to the match
                // rather than being generic party debris.
                switch (rng_.range(0, 2)) {
                    case 0: particle.r = 235; particle.g = 70;  particle.b = 70;  break;
                    case 1: particle.r = 70;  particle.g = 120; particle.b = 235; break;
                    default: particle.r = 255; particle.g = 210; particle.b = 90; break;
                }
                break;
        }
        particle.life = particle.maxLife;

        if (particles_.size() < capacity) {
            particles_.push_back(particle);
        } else {
            // Round-robin overwrite. Dropping the oldest is the failure mode that
            // looks like nothing; growing the pool is the one that looks like a
            // stutter three minutes later.
            particles_[next_] = particle;
            next_ = (next_ + 1) % capacity;
        }
    }
}

void ParticleSystem::burstColored(Vec3 at, int count, std::uint8_t r, std::uint8_t g,
                                  std::uint8_t b, const JuiceTuning& tuning, Vec3 direction) {
    if (count <= 0) return;
    const auto capacity = static_cast<std::size_t>(std::max(1, tuning.maxParticles));
    particles_.reserve(capacity);

    for (int i = 0; i < count; ++i) {
        Particle particle;
        particle.position = at;
        particle.velocity = scatter(rng_, direction, 1.1f, rng_.rangeFloat(1.4f, 4.5f));
        particle.maxLife = tuning.sparkLifeSeconds * rng_.rangeFloat(0.6f, 1.2f);
        particle.size = rng_.rangeFloat(0.05f, 0.12f);
        const float shade = rng_.rangeFloat(0.75f, 1.0f);
        particle.r = static_cast<std::uint8_t>(static_cast<float>(r) * shade);
        particle.g = static_cast<std::uint8_t>(static_cast<float>(g) * shade);
        particle.b = static_cast<std::uint8_t>(static_cast<float>(b) * shade);
        particle.life = particle.maxLife;

        if (particles_.size() < capacity) {
            particles_.push_back(particle);
        } else {
            particles_[next_] = particle;
            next_ = (next_ + 1) % capacity;
        }
    }
}

void ParticleSystem::update(float realDt, const JuiceTuning& tuning) {
    // Real seconds, not ticks: particles are presentation, so they keep moving
    // through hitstop and slow down with slow motion exactly as the frame does.
    const float drag = std::max(0.0f, 1.0f - tuning.particleDragPerSecond * realDt);

    for (Particle& particle : particles_) {
        if (particle.life <= 0.0f) continue;

        particle.life -= realDt;
        particle.velocity.y += tuning.particleGravity * realDt;
        particle.velocity = particle.velocity * drag;
        particle.position = particle.position + particle.velocity * realDt;

        // The pitch stops them, with a little bounce so dust settles rather than
        // vanishing at ground level.
        if (particle.position.y < 0.02f) {
            particle.position.y = 0.02f;
            particle.velocity.y = std::abs(particle.velocity.y) * 0.25f;
            particle.velocity.x *= 0.6f;
            particle.velocity.z *= 0.6f;
        }
    }
}

void ParticleSystem::draw() const {
    // Billboarded cubes rather than textured quads: there is no particle texture
    // yet, and a rotated cube at this size reads as a fleck at the distance the
    // camera sits.
    for (const Particle& particle : particles_) {
        if (particle.life <= 0.0f) continue;

        const float fade = std::clamp(particle.life / std::max(0.01f, particle.maxLife), 0.0f,
                                      1.0f);
        const Color colour{particle.r, particle.g, particle.b,
                           static_cast<unsigned char>(255.0f * fade)};
        const Vector3 at{particle.position.x, particle.position.y, particle.position.z};

        if (particle.spin) {
            rlPushMatrix();
            rlTranslatef(at.x, at.y, at.z);
            rlRotatef(particle.life * 540.0f, 0.4f, 1.0f, 0.2f);
            DrawCube(Vector3{0, 0, 0}, particle.size * 1.6f, particle.size * 0.25f,
                     particle.size, colour);
            rlPopMatrix();
        } else {
            DrawCube(at, particle.size, particle.size, particle.size, colour);
        }
    }
}

int ParticleSystem::liveCount() const {
    return static_cast<int>(std::count_if(particles_.begin(), particles_.end(),
                                          [](const Particle& p) { return p.life > 0.0f; }));
}

}  // namespace fb
