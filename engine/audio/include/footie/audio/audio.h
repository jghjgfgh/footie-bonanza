#pragma once

// Audio (DESIGN.md 5.2, Phase 5).
//
// Presentation-side, always. Everything here is driven off the drained event queue
// and by explicit commands from the mod layer; nothing in this module can be read
// by the simulation, so a missing sound device, a muted mixer or a dropped stinger
// cannot change a match. That is the same split slow-motion lives on, and it is
// what lets the headless build link none of this.
//
// There are no sound assets yet, so the bank is *synthesised* at startup — noise
// bursts and shaped tones, clearly placeholders, but real audio in the right place
// at the right moment, which is what tells you whether a hit lands. When real
// assets arrive they replace the generator, not the wiring.

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace fb {

class World;

// The placeholder bank. Named for what they are *for*, not what they sound like,
// so swapping in a real recording later does not rename anything.
enum class Sfx : std::uint8_t {
    None = 0,
    TackleSoft,     // a challenge that connects
    TackleHard,     // one that puts someone down
    FenceSlam,
    Whistle,        // kickoff
    GoalHorn,
    Save,
    Pass,
    Shot,
    ChargeLoop,     // one-shot for now; a real loop needs streaming
    SuperCharge,
    SuperStrike,
    MeterClick,
    ItemSpawn,
    ItemPickup,
    ItemUse,
    Count,
};

struct AudioOptions {
    float masterVolume = 0.8f;
    bool enabled = true;
};

class AudioSystem {
public:
    AudioSystem();
    ~AudioSystem();

    AudioSystem(const AudioSystem&) = delete;
    AudioSystem& operator=(const AudioSystem&) = delete;

    // Opens the device and builds the bank. False when there is no audio device —
    // which is the normal case on a headless box, and must stay survivable.
    bool init(const AudioOptions& options = {});
    void shutdown();
    bool ready() const { return ready_; }

    // Subscribes to the presentation lane. Called once per world, like the juice
    // systems it sits alongside.
    void subscribe(World& world);

    // Plays one of the bank. `volume` and `pitch` are multipliers on the sound's
    // own defaults; pitch is how a bank this small stops sounding like a bank this
    // small.
    void play(Sfx sfx, float volume = 1.0f, float pitch = 1.0f);

    // A stinger takes the foreground: it ducks whatever else is playing for its
    // duration, so a goal horn is not fighting eight tackle thuds.
    void stinger(Sfx sfx, float volume = 1.0f);

    // Plays by name, for `strikers.audio.play` from a mod. Unknown names map to a
    // neutral blip rather than silence — a modder hearing nothing cannot tell a
    // wrong path from a broken mixer.
    void playNamed(std::string_view path, float volume = 1.0f, float pitch = 1.0f);

    // Advances ducking and any timed state. Once per rendered frame.
    void update(float realDt);

    void setMasterVolume(float volume);
    float masterVolume() const { return options_.masterVolume; }
    void setEnabled(bool enabled) { options_.enabled = enabled; }
    bool enabled() const { return options_.enabled; }

    // How many sounds have been asked for, for the debug overlay and for tests
    // that want to know an event reached the mixer without listening to it.
    int playCount() const { return playCount_; }
    Sfx lastPlayed() const { return lastPlayed_; }

private:
    struct Impl;

    void buildBank();

    AudioOptions options_{};
    bool ready_ = false;
    int playCount_ = 0;
    Sfx lastPlayed_ = Sfx::None;
    float duckRemaining_ = 0.0f;
    std::unique_ptr<Impl> impl_;
};

// The mapping from a mod's virtual path to the placeholder bank. Exposed because
// it is a table worth testing directly: it is the difference between a mod's
// `sfx/boom` making a noise and making nothing.
Sfx sfxForPath(std::string_view path);

const char* sfxName(Sfx sfx);

}  // namespace fb
