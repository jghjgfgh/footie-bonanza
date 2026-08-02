// Audio wiring (DESIGN.md 5.2).
//
// You cannot assert on a sound, but you can assert on everything around it: that
// the right event reaches the mixer, that a mod's virtual path finds a bank entry,
// and — the one that matters most — that a box with no audio device keeps playing
// the same match rather than falling over.
//
// This suite lives in its own executable because it links raylib. The unit and
// determinism suites must not: their whole value is that they run where there is
// no GL and no sound card, and linking presentation into them would quietly delete
// that guarantee.

#include <doctest/doctest.h>

#include <fstream>

#include <filesystem>

#include <raylib.h>

#include "footie/audio/audio.h"
#include "footie/render/input_devices.h"
#include "footie/render/particles.h"
#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

using namespace fb;

TEST_CASE("a missing audio device is silence, not a failure") {
    // The headless case, and also a real player's machine with sound disabled.
    AudioSystem audio;
    const bool ready = audio.init();

    // Either outcome is fine; what matters is that the calls afterwards are safe
    // and that the system still reports what it was asked to play.
    audio.play(Sfx::GoalHorn);
    audio.stinger(Sfx::FenceSlam);
    audio.playNamed("sfx/boom");
    audio.update(1.0f / 60.0f);

    CHECK(audio.playCount() == 3);
    CHECK(audio.ready() == ready);
}

TEST_CASE("muting stops sounds being played at all") {
    AudioSystem audio;
    audio.init();
    audio.setEnabled(false);

    audio.play(Sfx::GoalHorn);
    audio.playNamed("sfx/zap");
    CHECK(audio.playCount() == 0);

    audio.setEnabled(true);
    audio.play(Sfx::GoalHorn);
    CHECK(audio.playCount() == 1);
}

TEST_CASE("a mod's virtual path finds a sound, and an unknown one still makes a noise") {
    // Mods write paths for assets that do not exist yet. Mapping them onto the
    // placeholder bank is what lets base-items ship sound before the asset
    // pipeline does — and an unrecognised path has to be audible, or a modder
    // cannot tell a typo from a broken mixer.
    CHECK(sfxForPath("sfx/boom") == Sfx::TackleHard);
    CHECK(sfxForPath("fx/explosion.ogg") == Sfx::TackleHard);
    CHECK(sfxForPath("sfx/zap") == Sfx::FenceSlam);
    CHECK(sfxForPath("audio/electric_hum") == Sfx::FenceSlam);
    CHECK(sfxForPath("crowd/goal_horn.wav") == Sfx::GoalHorn);
    CHECK(sfxForPath("sfx/fizzle") == Sfx::ItemUse);

    CHECK(sfxForPath("something/entirely/unknown") != Sfx::None);
}

TEST_CASE("match events reach the mixer") {
    // The wiring test: emit what the simulation emits, and check the mixer was
    // asked for the matching sound. Nothing here listens to anything.
    Simulation sim{0x50D1AULL};
    AudioSystem audio;
    audio.init();
    audio.subscribe(sim.world());

    const auto emitAndDrain = [&](auto event) {
        sim.world().bus.emit(event);
        sim.tick();
        sim.world().bus.dispatchPresentation();
    };

    emitAndDrain(OnGoal{0, kNoEntity, kNoEntity, ShotKind::Normal, 20.0f});
    CHECK(audio.lastPlayed() == Sfx::GoalHorn);

    emitAndDrain(OnTackle{1, 2, TackleKind::Heavy, true});
    CHECK(audio.lastPlayed() == Sfx::TackleHard);

    emitAndDrain(OnTackle{1, 2, TackleKind::Slide, true});
    CHECK(audio.lastPlayed() == Sfx::TackleSoft);

    // A challenge that missed is not a sound.
    const int before = audio.playCount();
    emitAndDrain(OnTackle{1, kNoEntity, TackleKind::Heavy, false});
    CHECK(audio.playCount() == before);

    emitAndDrain(OnFenceSlam{1, kNoEntity, 0});
    CHECK(audio.lastPlayed() == Sfx::FenceSlam);

    emitAndDrain(OnItemPickup{1, 0});
    CHECK(audio.lastPlayed() == Sfx::ItemPickup);
}

TEST_CASE("a stinger ducks what follows it, then lets go") {
    AudioSystem audio;
    audio.init();

    audio.stinger(Sfx::GoalHorn);
    CHECK(audio.lastPlayed() == Sfx::GoalHorn);

    // Ducking is a mixer-side volume decision, so what is observable from here is
    // that it expires rather than latching — a permanently ducked mixer would be a
    // very quiet bug to find.
    for (int frame = 0; frame < 120; ++frame) audio.update(1.0f / 60.0f);
    audio.play(Sfx::Pass);
    CHECK(audio.lastPlayed() == Sfx::Pass);
}

// --- settings persistence --------------------------------------------------------
// The menu itself reads raylib input directly, so it needs a window and a keyboard
// to exercise. What can be tested without either is the part that outlives the
// session: whether what a player configured survives being written and read back.

TEST_CASE("bindings and settings survive a round trip") {
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / "footie_settings_test.cfg";
    std::filesystem::remove(path);

    Bindings saved;
    saved.keys[buttonIndex(Button::Pass)] = KEY_G;
    saved.keys[buttonIndex(Button::Slide)] = KEY_SEMICOLON;
    saved.pads[buttonIndex(Button::Tackle)] = GAMEPAD_BUTTON_LEFT_THUMB;
    REQUIRE(saved.save(path.string(), 0.35f, false));

    Bindings loaded;
    float volume = 1.0f;
    bool sound = true;
    REQUIRE(loaded.load(path.string(), volume, sound));

    CHECK(loaded.keys[buttonIndex(Button::Pass)] == KEY_G);
    CHECK(loaded.keys[buttonIndex(Button::Slide)] == KEY_SEMICOLON);
    CHECK(loaded.pads[buttonIndex(Button::Tackle)] == GAMEPAD_BUTTON_LEFT_THUMB);
    // Bindings that were never touched come back as the defaults, not as zero.
    CHECK(loaded.keys[buttonIndex(Button::Shoot)] == Bindings{}.keys[buttonIndex(Button::Shoot)]);
    CHECK(volume == doctest::Approx(0.35f));
    CHECK_FALSE(sound);

    std::filesystem::remove(path);
}

TEST_CASE("a missing settings file leaves the defaults alone") {
    // First launch, and also the case where someone deletes the file to reset.
    Bindings bindings;
    float volume = 0.8f;
    bool sound = true;

    CHECK_FALSE(bindings.load("/nonexistent/footie-settings.cfg", volume, sound));
    CHECK(bindings.keys[buttonIndex(Button::Shoot)] == KEY_SPACE);
    CHECK(volume == doctest::Approx(0.8f));
    CHECK(sound);
}

TEST_CASE("a settings file from an older defaults era migrates instead of ruling") {
    // A settings file is the defaults it was written under plus the player's
    // changes, and it cannot tell those apart. When the shipped defaults moved
    // to the Strikers layout, every existing file quietly pinned the old table —
    // the controls menu showed a layout two redesigns stale on the one machine
    // testing pads. Version mismatch now resets bindings to current defaults
    // and keeps what is genuinely the player's: volume and sound.
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / "footie_settings_migrate_test.cfg";
    {
        std::ofstream file(path);
        file << "# an unversioned file, as every build before v2 wrote\n";
        file << "set volume 0.4\n";
        file << "set sound 0\n";
        file << "pad pass 8\n";    // the pre-Strikers table: pass on X / Square
        file << "pad shoot 7\n";
    }

    Bindings bindings;
    float volume = 1.0f;
    bool sound = true;
    REQUIRE(bindings.load(path.string(), volume, sound));

    // Theirs, kept.
    CHECK(volume == doctest::Approx(0.4f));
    CHECK_FALSE(sound);
    // Ours, migrated: the current letter layout, not the file's old table.
    CHECK(bindings.pads[buttonIndex(Button::Pass)] == GAMEPAD_BUTTON_RIGHT_FACE_DOWN);
    CHECK(bindings.pads[buttonIndex(Button::Shoot)] == GAMEPAD_BUTTON_RIGHT_FACE_RIGHT);

    // Saving writes the current version, so a current-era file's bindings are
    // then honoured verbatim — migration runs once, not forever.
    bindings.pads[buttonIndex(Button::Pass)] = GAMEPAD_BUTTON_RIGHT_THUMB;
    REQUIRE(bindings.save(path.string(), volume, sound));
    Bindings reloaded;
    REQUIRE(reloaded.load(path.string(), volume, sound));
    CHECK(reloaded.pads[buttonIndex(Button::Pass)] == GAMEPAD_BUTTON_RIGHT_THUMB);
    std::filesystem::remove(path);
}

TEST_CASE("resetting to defaults really does") {
    Bindings bindings;
    bindings.keys[buttonIndex(Button::Pass)] = KEY_Z;
    bindings.pads[buttonIndex(Button::Pass)] = GAMEPAD_BUTTON_RIGHT_THUMB;

    bindings.resetToDefaults();
    CHECK(bindings.keys[buttonIndex(Button::Pass)] == KEY_J);
    // The defaults these pin match the GameCube's by letter — A passes, B
    // shoots, X uses the item — because the first positional mapping made B
    // mean two different things on two controllers.
    CHECK(bindings.pads[buttonIndex(Button::Pass)] == GAMEPAD_BUTTON_RIGHT_FACE_DOWN);
    CHECK(bindings.pads[buttonIndex(Button::Shoot)] == GAMEPAD_BUTTON_RIGHT_FACE_RIGHT);
    CHECK(bindings.pads[buttonIndex(Button::UseItem)] == GAMEPAD_BUTTON_RIGHT_FACE_LEFT);
}

// --- particles -------------------------------------------------------------------
// Drawing needs a GL context, but the parts worth testing do not: whether debris
// expires, and whether the pool holds when something asks for far too much.

TEST_CASE("particles expire, and the pool refuses to grow") {
    JuiceTuning juice;
    juice.maxParticles = 50;
    juice.dustLifeSeconds = 0.2f;

    ParticleSystem particles;
    particles.burst(ParticleKind::Dust, Vec3{0.0f, 1.0f, 0.0f}, 20, juice);
    CHECK(particles.liveCount() == 20);

    // Well past the pool size: the oldest are overwritten rather than the vector
    // growing, because a frame that wants a thousand sparks is a bug and a slow
    // leak is the worse failure.
    particles.burst(ParticleKind::Dust, Vec3{0.0f, 1.0f, 0.0f}, 500, juice);
    CHECK(particles.liveCount() <= juice.maxParticles);

    // Lives are jittered around the tuned value, so run well past the longest.
    for (int frame = 0; frame < 120; ++frame) particles.update(1.0f / 60.0f, juice);
    CHECK(particles.liveCount() == 0);
}

TEST_CASE("a burst of nothing is nothing") {
    JuiceTuning juice;
    ParticleSystem particles;
    particles.burst(ParticleKind::Confetti, Vec3{}, 0, juice);
    particles.burst(ParticleKind::Spark, Vec3{}, -5, juice);
    CHECK(particles.liveCount() == 0);
}
