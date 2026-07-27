#include "footie/audio/audio.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <vector>

#include <raylib.h>

#include "footie/core/event_bus.h"
#include "footie/core/log.h"
#include "footie/sim/world.h"

namespace fb {
namespace {

constexpr unsigned int kSampleRate = 44100;

// A tiny synthesiser, because there are no assets yet. Everything is built from
// three ingredients — noise, a tone, and an envelope — which is enough to make
// fifteen sounds distinguishable from each other. They are meant to be replaced.
struct Envelope {
    float attack = 0.005f;
    float decay = 0.20f;
    float curve = 3.0f;  // higher is snappier
};

float envelopeAt(const Envelope& envelope, float t, float duration) {
    if (t < envelope.attack) return t / std::max(0.0001f, envelope.attack);
    const float rest = std::max(0.0001f, duration - envelope.attack);
    const float k = (t - envelope.attack) / rest;
    return std::pow(std::max(0.0f, 1.0f - k), envelope.curve);
}

// Deterministic noise: the bank must sound the same every launch, and rand()
// seeded by the clock would make every session subtly different for no reason.
float noise(std::uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return static_cast<float>(static_cast<std::int32_t>(state >> 8) & 0xFFFF) / 32768.0f - 1.0f;
}

struct ToneSpec {
    float duration = 0.25f;
    float startHz = 220.0f;
    float endHz = 220.0f;
    float noiseMix = 0.0f;   // 0 = pure tone, 1 = pure noise
    float harmonic = 0.0f;   // adds a fifth above, for horns and stingers
    Envelope envelope{};
    float gain = 0.8f;
};

Wave synthesise(const ToneSpec& spec, std::uint32_t seed) {
    const auto frames = static_cast<unsigned int>(spec.duration * kSampleRate);

    Wave wave{};
    wave.frameCount = frames;
    wave.sampleRate = kSampleRate;
    wave.sampleSize = 16;
    wave.channels = 1;
    auto* samples = static_cast<short*>(MemAlloc(frames * sizeof(short)));
    wave.data = samples;

    std::uint32_t noiseState = seed;
    float phase = 0.0f;
    for (unsigned int i = 0; i < frames; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
        const float k = t / spec.duration;
        const float hz = spec.startHz + (spec.endHz - spec.startHz) * k;

        phase += 2.0f * 3.14159265f * hz / static_cast<float>(kSampleRate);
        float value = std::sin(phase);
        if (spec.harmonic > 0.0f) value += std::sin(phase * 1.5f) * spec.harmonic;
        value = value * (1.0f - spec.noiseMix) + noise(noiseState) * spec.noiseMix;

        const float amplitude = envelopeAt(spec.envelope, t, spec.duration) * spec.gain;
        const float clamped = std::clamp(value * amplitude, -1.0f, 1.0f);
        samples[i] = static_cast<short>(clamped * 32000.0f);
    }
    return wave;
}

struct BankEntry {
    ToneSpec spec;
    float volume = 1.0f;
};

// One line per sound, which is the point: the bank is meant to be read at a glance
// and argued with.
const std::array<BankEntry, static_cast<std::size_t>(Sfx::Count)>& bankSpecs() {
    static const std::array<BankEntry, static_cast<std::size_t>(Sfx::Count)> specs = [] {
        std::array<BankEntry, static_cast<std::size_t>(Sfx::Count)> table{};
        const auto set = [&table](Sfx sfx, ToneSpec spec, float volume) {
            table[static_cast<std::size_t>(sfx)] = BankEntry{spec, volume};
        };

        set(Sfx::TackleSoft, {0.16f, 180.0f, 90.0f, 0.55f, 0.0f, {0.002f, 0.16f, 4.0f}, 0.7f}, 0.6f);
        set(Sfx::TackleHard, {0.30f, 140.0f, 55.0f, 0.65f, 0.0f, {0.002f, 0.30f, 2.6f}, 1.0f}, 0.9f);
        set(Sfx::FenceSlam, {0.45f, 900.0f, 120.0f, 0.75f, 0.3f, {0.001f, 0.45f, 2.2f}, 1.0f}, 1.0f);
        set(Sfx::Whistle, {0.35f, 2100.0f, 2400.0f, 0.10f, 0.0f, {0.02f, 0.35f, 1.6f}, 0.5f}, 0.6f);
        set(Sfx::GoalHorn, {0.90f, 220.0f, 220.0f, 0.02f, 0.6f, {0.02f, 0.90f, 1.2f}, 0.9f}, 1.0f);
        set(Sfx::Save, {0.18f, 320.0f, 200.0f, 0.45f, 0.0f, {0.002f, 0.18f, 3.5f}, 0.7f}, 0.7f);
        set(Sfx::Pass, {0.10f, 640.0f, 420.0f, 0.25f, 0.0f, {0.001f, 0.10f, 4.0f}, 0.5f}, 0.45f);
        set(Sfx::Shot, {0.16f, 520.0f, 260.0f, 0.30f, 0.0f, {0.001f, 0.16f, 3.2f}, 0.75f}, 0.7f);
        set(Sfx::ChargeLoop, {0.50f, 180.0f, 520.0f, 0.05f, 0.2f, {0.05f, 0.50f, 0.8f}, 0.5f}, 0.5f);
        set(Sfx::SuperCharge, {0.80f, 160.0f, 900.0f, 0.08f, 0.4f, {0.05f, 0.80f, 0.7f}, 0.8f}, 0.8f);
        set(Sfx::SuperStrike, {0.60f, 700.0f, 90.0f, 0.35f, 0.5f, {0.001f, 0.60f, 1.8f}, 1.0f}, 1.0f);
        set(Sfx::MeterClick, {0.06f, 1400.0f, 1400.0f, 0.05f, 0.0f, {0.001f, 0.06f, 5.0f}, 0.6f}, 0.5f);
        set(Sfx::ItemSpawn, {0.22f, 700.0f, 1300.0f, 0.05f, 0.3f, {0.005f, 0.22f, 2.0f}, 0.6f}, 0.5f);
        set(Sfx::ItemPickup, {0.18f, 900.0f, 1600.0f, 0.03f, 0.4f, {0.003f, 0.18f, 2.5f}, 0.7f}, 0.6f);
        set(Sfx::ItemUse, {0.25f, 500.0f, 180.0f, 0.20f, 0.2f, {0.003f, 0.25f, 2.4f}, 0.8f}, 0.7f);
        return table;
    }();
    return specs;
}

}  // namespace

const char* sfxName(Sfx sfx) {
    switch (sfx) {
        case Sfx::None:        return "none";
        case Sfx::TackleSoft:  return "tackle_soft";
        case Sfx::TackleHard:  return "tackle_hard";
        case Sfx::FenceSlam:   return "fence_slam";
        case Sfx::Whistle:     return "whistle";
        case Sfx::GoalHorn:    return "goal_horn";
        case Sfx::Save:        return "save";
        case Sfx::Pass:        return "pass";
        case Sfx::Shot:        return "shot";
        case Sfx::ChargeLoop:  return "charge";
        case Sfx::SuperCharge: return "super_charge";
        case Sfx::SuperStrike: return "super_strike";
        case Sfx::MeterClick:  return "meter_click";
        case Sfx::ItemSpawn:   return "item_spawn";
        case Sfx::ItemPickup:  return "item_pickup";
        case Sfx::ItemUse:     return "item_use";
        case Sfx::Count:       break;
    }
    return "?";
}

Sfx sfxForPath(std::string_view path) {
    // Substring matching rather than an exact table: mods write "sfx/boom" or
    // "audio/explosion.ogg" and both should make a bang. Real asset loading
    // replaces this wholesale, so it is deliberately forgiving rather than clever.
    struct Rule {
        std::string_view needle;
        Sfx sfx;
    };
    static constexpr Rule kRules[] = {
        {"boom", Sfx::TackleHard},     {"explos", Sfx::TackleHard},
        {"zap", Sfx::FenceSlam},       {"electric", Sfx::FenceSlam},
        {"shock", Sfx::FenceSlam},     {"horn", Sfx::GoalHorn},
        {"goal", Sfx::GoalHorn},       {"whistle", Sfx::Whistle},
        {"save", Sfx::Save},           {"pass", Sfx::Pass},
        {"shot", Sfx::Shot},           {"super", Sfx::SuperStrike},
        {"pickup", Sfx::ItemPickup},   {"boost", Sfx::ItemUse},
        {"fizzle", Sfx::ItemUse},      {"tackle", Sfx::TackleSoft},
        {"thud", Sfx::TackleSoft},
    };
    for (const Rule& rule : kRules) {
        if (path.find(rule.needle) != std::string_view::npos) return rule.sfx;
    }
    return Sfx::MeterClick;  // the neutral blip: audible, so a wrong path is obvious
}

struct AudioSystem::Impl {
    std::array<Sound, static_cast<std::size_t>(Sfx::Count)> sounds{};
    bool loaded = false;
};

AudioSystem::AudioSystem() : impl_(std::make_unique<Impl>()) {}

AudioSystem::~AudioSystem() { shutdown(); }

bool AudioSystem::init(const AudioOptions& options) {
    options_ = options;

    InitAudioDevice();
    if (!IsAudioDeviceReady()) {
        // Normal on a headless box. Everything downstream keeps working; play()
        // just counts and returns, which is also what makes it testable.
        logWarn("audio: no device available, running silent");
        ready_ = false;
        return false;
    }

    SetMasterVolume(options_.masterVolume);
    buildBank();
    ready_ = true;
    logInfo("audio: {} placeholder sounds synthesised", static_cast<int>(Sfx::Count) - 1);
    return true;
}

void AudioSystem::buildBank() {
    const auto& specs = bankSpecs();
    for (std::size_t i = 1; i < specs.size(); ++i) {
        Wave wave = synthesise(specs[i].spec, static_cast<std::uint32_t>(i) * 2654435761u);
        impl_->sounds[i] = LoadSoundFromWave(wave);
        UnloadWave(wave);
    }
    impl_->loaded = true;
}

void AudioSystem::shutdown() {
    if (impl_->loaded) {
        for (std::size_t i = 1; i < impl_->sounds.size(); ++i) UnloadSound(impl_->sounds[i]);
        impl_->loaded = false;
    }
    if (ready_) {
        CloseAudioDevice();
        ready_ = false;
    }
}

void AudioSystem::play(Sfx sfx, float volume, float pitch) {
    if (!options_.enabled || sfx == Sfx::None || sfx >= Sfx::Count) return;

    ++playCount_;
    lastPlayed_ = sfx;
    if (!ready_ || !impl_->loaded) return;

    const auto index = static_cast<std::size_t>(sfx);
    const float ducked = duckRemaining_ > 0.0f ? 0.35f : 1.0f;
    SetSoundVolume(impl_->sounds[index],
                   std::clamp(bankSpecs()[index].volume * volume * ducked, 0.0f, 1.0f));
    SetSoundPitch(impl_->sounds[index], std::clamp(pitch, 0.25f, 4.0f));
    PlaySound(impl_->sounds[index]);
}

void AudioSystem::stinger(Sfx sfx, float volume) {
    // Ducking is set *before* the play so the stinger itself is not quiet, and
    // lasts long enough to cover the tail of whatever it interrupted.
    duckRemaining_ = 0.0f;
    play(sfx, volume, 1.0f);
    duckRemaining_ = 0.9f;
}

void AudioSystem::playNamed(std::string_view path, float volume, float pitch) {
    play(sfxForPath(path), volume, pitch);
}

void AudioSystem::update(float realDt) {
    duckRemaining_ = std::max(0.0f, duckRemaining_ - realDt);
}

void AudioSystem::setMasterVolume(float volume) {
    options_.masterVolume = std::clamp(volume, 0.0f, 1.0f);
    if (ready_) SetMasterVolume(options_.masterVolume);
}

void AudioSystem::subscribe(World& world) {
    // Presentation lane only, exactly like the juice systems: audio can never emit
    // into the simulation, and nothing here is read back by a tick.
    world.bus.subscribePresentation<OnTackle>([this](const OnTackle& e) {
        if (!e.hit) return;
        // Pitched by which challenge it was, so the two read differently without
        // needing two recordings.
        play(e.kind == TackleKind::Heavy ? Sfx::TackleHard : Sfx::TackleSoft, 1.0f,
             e.kind == TackleKind::Heavy ? 0.95f : 1.15f);
    });
    world.bus.subscribePresentation<OnKnockdown>([this](const OnKnockdown&) {
        play(Sfx::TackleHard, 0.8f, 0.85f);
    });
    world.bus.subscribePresentation<OnFenceSlam>([this](const OnFenceSlam&) {
        stinger(Sfx::FenceSlam, 1.0f);
    });
    world.bus.subscribePresentation<OnKickoff>([this](const OnKickoff&) {
        play(Sfx::Whistle);
    });
    world.bus.subscribePresentation<OnGoal>([this](const OnGoal&) {
        stinger(Sfx::GoalHorn, 1.0f);
    });
    world.bus.subscribePresentation<OnSave>([this](const OnSave&) { play(Sfx::Save); });
    world.bus.subscribePresentation<OnParry>([this](const OnParry&) {
        play(Sfx::Save, 0.9f, 0.8f);
    });
    world.bus.subscribePresentation<OnPass>([this](const OnPass& e) {
        play(Sfx::Pass, e.perfect ? 1.0f : 0.7f, e.kind == PassKind::Lob ? 0.85f : 1.0f);
    });
    world.bus.subscribePresentation<OnShot>([this](const OnShot& e) {
        if (e.kind == ShotKind::Super) {
            stinger(Sfx::SuperStrike, 1.0f);
        } else {
            // Charge rides the pitch: a tap and a full-power drive are the same
            // sample an octave apart.
            play(Sfx::Shot, 0.6f + e.charge * 0.4f, 1.15f - e.charge * 0.35f);
        }
    });
    world.bus.subscribePresentation<OnSuperStrikeStart>([this](const OnSuperStrikeStart&) {
        play(Sfx::SuperCharge);
    });
    world.bus.subscribePresentation<OnSuperStrikeMeter>([this](const OnSuperStrikeMeter& e) {
        // The click that tells you how you did before the words appear.
        play(Sfx::MeterClick, 1.0f,
             e.cursorResult == SuperMeterResult::Perfect ? 1.6f
             : e.cursorResult == SuperMeterResult::Fail  ? 0.6f
                                                         : 1.0f);
    });
    world.bus.subscribePresentation<OnItemSpawn>([this](const OnItemSpawn&) {
        play(Sfx::ItemSpawn, 0.6f);
    });
    world.bus.subscribePresentation<OnItemPickup>([this](const OnItemPickup&) {
        play(Sfx::ItemPickup);
    });
    world.bus.subscribePresentation<OnItemUse>([this](const OnItemUse&) { play(Sfx::ItemUse); });
}

}  // namespace fb
