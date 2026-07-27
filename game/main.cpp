// The game client.
//
// Wires the three layers together and owns the frame loop described in
// DESIGN.md 3.1: accumulate real time, run whole simulation ticks, render with
// an interpolation alpha. This file is the only place where wall-clock time and
// simulation time meet.

#include <algorithm>
#include <filesystem>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

#include <raylib.h>

#include "footie/core/fixed_timestep.h"
#include "footie/core/log.h"
#include "footie/core/paths.h"
#include "footie/core/tuning.h"
#include "footie/render/input_devices.h"
#include "footie/audio/audio.h"
#include "footie/render/menu.h"
#include "footie/render/setup_screen.h"
#include "footie/render/renderer.h"
#include "footie/script/mod_host.h"
#include "footie/sim/rules.h"
#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

namespace {

constexpr int kWindowWidth = 1600;
constexpr int kWindowHeight = 900;

// Non-interactive options, used by the CI render smoke test and for capturing
// reference frames when comparing feel changes between builds.
struct Options {
    int width = kWindowWidth;
    int height = kWindowHeight;
    int exitAfterFrames = 0;         // 0 = run until the window closes
    const char* screenshotPath = nullptr;
    int screenshotFrame = 60;        // capture once the scene has settled
};

Options parseArgs(int argc, char** argv) {
    Options opts;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--width" && i + 1 < argc) {
            opts.width = std::atoi(argv[++i]);
        } else if (arg == "--height" && i + 1 < argc) {
            opts.height = std::atoi(argv[++i]);
        } else if (arg == "--frames" && i + 1 < argc) {
            opts.exitAfterFrames = std::atoi(argv[++i]);
        } else if (arg == "--screenshot" && i + 1 < argc) {
            opts.screenshotPath = argv[++i];
        } else if (arg == "--screenshot-frame" && i + 1 < argc) {
            opts.screenshotFrame = std::atoi(argv[++i]);
        } else if (arg == "--help" || arg == "-h") {
            std::puts(
                "footie — the game client\n"
                "  --frames N            run N frames then exit (smoke test)\n"
                "  --screenshot PATH     write a PNG and continue\n"
                "  --screenshot-frame N  which frame to capture (default 60)\n");
            std::exit(0);
        }
    }
    return opts;
}

}  // namespace

int main(int argc, char** argv) {
    const Options opts = parseArgs(argc, argv);
    fb::setLogLevel(fb::LogLevel::Info);

    fb::Renderer renderer;
    if (!renderer.init(opts.width, opts.height, "Footie Bonanza")) {
        return 1;
    }

    fb::InputDevices devices;

    // Tuning is loaded before the world is built: the ball's radius and the
    // arena's gravity come from it, and edits land live while the game runs
    // (DESIGN.md 7.3). This is the ball-feel iteration loop.
    fb::TuningStore tuning;
    // Resolved rather than assumed: the compiled-in path is only the first guess,
    // and a build configured from a directory that has since moved would
    // otherwise load nothing while looking almost fine, because every table but
    // difficulty has defaults close to the shipped values.
    const std::string tuningDir =
        fb::resolveTuningDirectory(FOOTIE_TUNING_DIR, GetApplicationDirectory());
    tuning.loadAll(tuningDir);

    fb::Simulation sim(0x5052494b45525321ULL);
    sim.world().tuning = tuning.tables();

    // Mods, before the scene is built: content registration has to be in place
    // before anything can be granted or spawned. Resolved the same way tuning is,
    // so a build configured from a directory that has moved still finds them.
    fb::ModHost mods;
    mods.attach(sim.world());
    fb::ModHostOptions modOptions;
    modOptions.modsDirectory =
        fb::resolveModsDirectory(FOOTIE_MODS_DIR, GetApplicationDirectory());
    modOptions.seed = 0x5052494b45525321ULL;
    mods.loadAll(modOptions);

    // No match yet. The setup screen decides who is playing, and only then is a
    // scene spawned — this used to claim every connected device at startup and deal
    // them into alternating teams, which meant couch multiplayer, the reason
    // controller support exists, had no way in (DESIGN.md 3.6).
    fb::SetupScreen setup;
    fb::MatchSetup matchSetup;
    setup.open(devices, sim.world().tuning.difficulty, sim.world().aiDifficulty,
               sim.world().roster);

    // Juice subscribes on the presentation lane and can never write simulation
    // state — the split that makes it safe to add feel freely (DESIGN.md 5.2).
    renderer.subscribeJuice(sim.world());

    // Audio is the same lane and the same rule. A box with no sound device runs
    // silent and plays identically, which is why this is not checked for success.
    // Characters. Found the same way tuning and mods are — the compiled-in path is
    // a configure-time guess, and this one had been passed through verbatim. Wholly
    // optional: without the asset the game draws the capsules it always did.
    const std::string assetsDirectory = fb::resolveDataDirectory(
        FOOTIE_ASSETS_DIR, GetApplicationDirectory(), "assets",
        [](const std::filesystem::path& candidate) {
            return fb::directoryHolds(candidate, "characters/skeleton.ozz");
        });
    renderer.loadFonts(assetsDirectory);
    renderer.loadCharacterModel(assetsDirectory);

    fb::AudioSystem audio;
    audio.init();
    audio.subscribe(sim.world());

    // raylib exits on Escape by default, which cannot coexist with Escape opening
    // the pause menu.
    SetExitKey(KEY_NULL);

    // Starting a match from the setup screen's answer. Also the path back to it,
    // so "quit to setup" and "first launch" are the same code.
    const auto startMatch = [&](const fb::MatchSetup& chosen) {
        // Through World::reset, which also drops the physics world: clearing the
        // registry alone leaves the previous match's collision bodies standing.
        // Subscriptions survive it, so juice, audio and mods stay attached.
        sim.world().reset(0x5052494b45525321ULL);
        sim.world().aiDifficulty = chosen.aiDifficulty;
        if (chosen.halfLengthTicks > 0) {
            sim.world().tuning.rules.halfLengthTicks = chosen.halfLengthTicks;
        }
        sim.world().roster.chosen = chosen.squads;
        fb::spawnMatchScene(sim.world(), chosen.humanSlots);
    };

    fb::PauseMenu menu;
    renderer.setPauseMenu(&menu);
    renderer.setBindings(&devices.bindings());
    float masterVolume = 0.8f;
    bool audioEnabled = true;

    // Bindings persist next to the working directory. Not a platform config path
    // yet — that is a packaging decision, and this is still a dev build — but a
    // plain text file a player can fix by hand if they bind something unreachable.
    const std::string settingsPath = "footie-settings.cfg";
    devices.bindings().load(settingsPath, masterVolume, audioEnabled);

    fb::FixedTimestep timestep;
    double lastTime = GetTime();
    int frame = 0;

    while (!renderer.shouldClose()) {
        const double now = GetTime();
        const double realDt = now - lastTime;
        lastTime = now;

        // Hot-plug is checked once per second rather than per frame: enumerating
        // devices is not free and a controller cannot be plugged in faster than
        // a human can react to it anyway.
        static double nextDeviceScan = 0.0;
        if (now >= nextDeviceScan) {
            devices.refresh();
            nextDeviceScan = now + 1.0;
        }

        // Opening the menu is checked before input is polled, so the press that
        // opens it is not also delivered to the pitch.
        // Setup owns the frame while it is up: no ticks, no pause menu, no HUD.
        if (setup.isOpen()) {
            const fb::SetupScreen::Result result =
                setup.update(devices, sim.world().tuning.difficulty, sim.world().roster,
                             matchSetup);
            if (result == fb::SetupScreen::Result::Quit) break;
            if (result == fb::SetupScreen::Result::Start) startMatch(matchSetup);

            BeginDrawing();
            setup.draw(renderer.type(), sim.world());
            EndDrawing();

            ++frame;
            if (opts.screenshotPath && frame == opts.screenshotFrame) {
                TakeScreenshot(opts.screenshotPath);
            }
            continue;
        }

        bool openedThisFrame = false;
        if (IsKeyPressed(KEY_ESCAPE) && !menu.isOpen()) {
            menu.open();
            openedThisFrame = true;
        }
        for (int pad = 0; pad < 8 && !menu.isOpen(); ++pad) {
            if (IsGamepadAvailable(pad) && IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_MIDDLE_RIGHT)) {
                menu.open();
                openedThisFrame = true;
            }
        }

        // Not on the frame it opened. Escape is both "open the menu" and the menu's
        // own "go back", so running the menu on the opening press closed it again
        // immediately — the menu appeared for exactly zero frames and Escape looked
        // like it did nothing at all.
        if (menu.isOpen() && !openedThisFrame) {
            const fb::MenuAction action = menu.update(devices.bindings(), masterVolume,
                                                      audioEnabled);
            audio.setEnabled(audioEnabled);
            audio.setMasterVolume(masterVolume);

            if (action == fb::MenuAction::RestartMatch) {
                menu.close();
                setup.open(devices, sim.world().tuning.difficulty, sim.world().aiDifficulty,
               sim.world().roster);
                continue;
            }
            if (action == fb::MenuAction::Quit) break;
            // Saved on the way out rather than on every keystroke: a settings file
            // rewritten sixty times a second is one that a crash at the wrong moment
            // truncates.
            if (action == fb::MenuAction::Resume) {
                devices.bindings().save(settingsPath, masterVolume, audioEnabled);
            }
        }

        devices.poll(sim.world().humanInput);
        // A paused world takes no input at all: the frames that reach the tick
        // while a menu is up would otherwise be whatever the sticks happen to be
        // resting on.
        if (menu.isOpen()) sim.world().humanInput = {};

        // Pick up tuning edits. Checked a few times a second rather than every
        // frame: it stats files, and no one saves faster than that.
        static double nextTuningPoll = 0.0;
        if (now >= nextTuningPoll) {
            if (tuning.pollForChanges()) {
                sim.world().tuning = tuning.tables();
            }
            // Live mod editing, the same loop as tuning: save a script and the next
            // throw uses the new code, with the match still running (DESIGN.md 6.7).
            mods.pollForChanges();
            nextTuningPoll = now + 0.25;
        }

        // Practice affordances. Recovering from a ball stuck somewhere useless, or
        // from a scrappy situation, should not mean restarting the game.
        if (IsKeyPressed(KEY_F5)) {
            fb::resetBallToCentre(sim.world());
        }
        if (IsKeyPressed(KEY_F6)) {
            // Full restart: everyone back to formation, score cleared.
            fb::startMatch(sim.world(), 0);
            fb::logInfo("match restarted");
        }

        // Auto-switch mode is per-human match setup (DESIGN.md 3.6). Cycling it
        // live matters during tuning: it is the difference between being able to
        // play the pass-and-finish loop solo and not.
        if (IsKeyPressed(KEY_F4)) {
            auto& mode = sim.world().humanSlots[0].mode;
            mode = static_cast<fb::AutoSwitchMode>((static_cast<int>(mode) + 1) % 3);
            fb::logInfo("auto-switch mode -> {}", static_cast<int>(mode));
        }

        // AI difficulty (tuning/difficulty.lua). Cycling it live is what makes
        // rare mechanics testable: the lowest level never tackles and its keeper
        // does not smother, so a Super Strike can actually be rehearsed.
        if (IsKeyPressed(KEY_F7)) {
            fb::World& w = sim.world();
            if (w.tuning.difficulty.levelCount == 0) {
                // Answer the key press rather than doing nothing silently: with no
                // levels loaded there is nothing to cycle, and the reason is that
                // the file was not found where tuning was loaded from.
                fb::logWarn("no AI difficulty levels loaded from {} — expected difficulty.lua",
                            tuning.directory());
            }
            const int count = std::max(1, w.tuning.difficulty.levelCount);
            // Clamped before stepping, because the stored index starts above the
            // top level (see World::aiDifficulty) so that whatever difficulty.lua
            // defines last is the default.
            w.aiDifficulty = (std::clamp(w.aiDifficulty, 0, count - 1) + 1) % count;
            fb::logInfo("AI difficulty -> {}", w.tuning.difficulty.name(w.aiDifficulty));
        }

        // A held slow-motion for practising timing — a Super Strike meter at 10%
        // speed is the difference between rehearsing the click and guessing at it.
        // Applied through the same outer-loop time scale as the juice dips, so it
        // cannot affect the simulation (DESIGN.md 3.1).
        if (IsKeyPressed(KEY_F8)) {
            fb::logInfo("time scale -> x{:.2f}", renderer.cycleDebugTimeScale());
        }

        // Slow motion is applied here, in the outer loop, never inside the
        // simulation: it changes how much real time feeds the accumulator, so
        // the tick sequence is untouched and a replay still holds.
        timestep.setTimeScale(menu.isOpen() ? 0.0 : renderer.timeScale());

        const fb::FixedTimestep::Step step = timestep.advance(realDt);
        for (int i = 0; i < step.ticks; ++i) {
            sim.tick();
        }

        if (step.clamped) {
            fb::logWarn("tick backlog clamped at tick {}", sim.currentTick());
        }

        // Presentation drains what the tick(s) emitted. Juice systems subscribe
        // on this lane and can never write back into the simulation.
        sim.world().bus.dispatchPresentation();

        // Whatever the mods asked for during those ticks. Drained after dispatch so
        // a mod reacting to an event and playing a sound lands in the same frame as
        // the engine's own sound for it.
        audio.update(static_cast<float>(realDt));
        for (const fb::ModHost::FxCommand& command : mods.drainCommands()) {
            if (command.isAudio) audio.playNamed(command.path, command.volume, command.pitch);
        }

        fb::RenderStats stats;
        stats.alpha = step.alpha;
        stats.simTicksThisFrame = step.ticks;
        stats.clamped = step.clamped;
        stats.tuningReloads = tuning.reloadCount();

        renderer.drawFrame(sim.world(), step.alpha, stats);

        ++frame;
        if (opts.screenshotPath && frame == opts.screenshotFrame) {
            TakeScreenshot(opts.screenshotPath);
            fb::logInfo("screenshot written to {}", opts.screenshotPath);
        }
        if (opts.exitAfterFrames > 0 && frame >= opts.exitAfterFrames) {
            fb::logInfo("frame limit reached ({} frames, tick {})", frame, sim.currentTick());
            break;
        }
    }

    renderer.shutdown();
    return 0;
}
