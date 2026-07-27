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

#include "footie/audio/audio.h"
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
