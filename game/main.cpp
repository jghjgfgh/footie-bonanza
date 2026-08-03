// The game client.
//
// Wires the three layers together and owns the frame loop described in
// DESIGN.md 3.1: accumulate real time, run whole simulation ticks, render with
// an interpolation alpha. This file is the only place where wall-clock time and
// simulation time meet.

#include <algorithm>
#include <span>
#include <filesystem>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

#include <raylib.h>

#include "footie/core/fixed_timestep.h"
#include "footie/core/hash.h"
#include "footie/core/log.h"
#include "footie/core/paths.h"
#include "footie/core/tuning.h"
#include "footie/render/input_devices.h"
#include "footie/audio/audio.h"
#include "footie_build_id.h"

#include "footie/net/discovery.h"
#include "footie/render/lobby_screen.h"
#include "footie/render/menu.h"
#include "footie/net/enet_transport.h"
#include "footie/net/session.h"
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

    // Capture after N seconds instead of after N frames. The menus draw almost
    // nothing and free-run at thousands of frames a second, so a frame number there
    // is a picture of the first instant rather than of whatever was being set up.
    double screenshotAtSeconds = 0.0;

    // Online, from the command line. The setup screen can do all of this, but two
    // clients that connect to each other without anybody typing is what makes an
    // online match something CI and a developer can run in one command.
    const char* joinAddress = nullptr;
    bool hostOnline = false;
    int port = 7777;

    // Wall-clock limit, for smoke tests that are waiting on something real. A frame
    // count is the wrong unit for "wait for another machine to connect": the lobby
    // draws almost nothing and burns thousands of frames a second doing it.
    double exitAfterSeconds = 0.0;

    // A line a second about the session. Off by default because it is noise during
    // a normal game and indispensable the moment somebody reports "it froze".
    bool netDebug = false;
    bool inputDebug = false;
    bool quickMatch = false;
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
        } else if (arg == "--host") {
            opts.hostOnline = true;
        } else if (arg == "--join" && i + 1 < argc) {
            opts.joinAddress = argv[++i];
        } else if (arg == "--port" && i + 1 < argc) {
            opts.port = std::atoi(argv[++i]);
        } else if (arg == "--seconds" && i + 1 < argc) {
            opts.exitAfterSeconds = std::atof(argv[++i]);
        } else if (arg == "--net-debug") {
            opts.netDebug = true;
        } else if (arg == "--quick-match") {
            opts.quickMatch = true;
        } else if (arg == "--input-debug") {
            opts.inputDebug = true;
        } else if (arg == "--screenshot-at" && i + 1 < argc) {
            opts.screenshotAtSeconds = std::atof(argv[++i]);
        } else if (arg == "--help" || arg == "-h") {
            std::puts(
                "footie — the game client\n"
                "  --frames N            run N frames then exit (smoke test)\n"
                "  --screenshot PATH     write a PNG and continue\n"
                "  --screenshot-frame N  which frame to capture (default 60)\n"
                "  --host                host an online match and wait for a player\n"
                "  --join ADDRESS        join an online match\n"
                "  --port N              which port to use (default 7777)\n"
                "  --seconds N           run N seconds then exit\n"
                "  --screenshot-at N     capture N seconds in, rather than at a frame\n"
                "  --net-debug           log the online session's state once a second\n"
                "  --input-debug         log each pad's raw buttons, trigger axes and what\n"
                "                        the grammar concluded, once a second\n");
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
    setup.open(devices, sim.world());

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

    // Mappings before anybody reads a pad: an Xbox controller on a driver newer
    // than the windowing layer's built-in list has every button dead without
    // this, while sitting in evdev looking perfectly healthy.
    devices.loadGamepadMappings({GetApplicationDirectory(), assetsDirectory});

    fb::AudioSystem audio;
    audio.init();
    audio.subscribe(sim.world());

    // raylib exits on Escape by default, which cannot coexist with Escape opening
    // the pause menu.
    SetExitKey(KEY_NULL);

    // Starting a match from the setup screen's answer. Also the path back to it,
    // so "quit to setup" and "first launch" are the same code.
    const auto startMatch = [&](const fb::MatchSetup& chosen, std::uint64_t seed) {
        // Through World::reset, which also drops the physics world: clearing the
        // registry alone leaves the previous match's collision bodies standing.
        // Subscriptions survive it, so juice, audio and mods stay attached.
        sim.world().reset(seed);
        sim.world().aiDifficulty = chosen.aiDifficulty;
        if (chosen.halfLengthTicks > 0) {
            sim.world().tuning.rules.halfLengthTicks = chosen.halfLengthTicks;
        }
        sim.world().roster.chosen = chosen.squads;
        sim.world().arenaTable.chosen = chosen.arena;
        fb::spawnMatchScene(sim.world(), chosen.humanSlots, chosen.slotTeams);
    };

    // --quick-match: straight into a local match against the AI, skipping the
    // setup screen. Exists for headless verification: starting from the setup
    // screen is the one path that resets the world after mods load, and a bug
    // that lived only on that path — the reset eating the item table — was
    // meetable only by a human at a monitor until this flag.
    if (opts.quickMatch) {
        fb::MatchSetup quick;
        quick.humanSlots = 1;
        quick.aiDifficulty = sim.world().aiDifficulty;
        startMatch(quick, 0x5052494b45525321ULL);
        setup.close();
    }

    fb::PauseMenu menu;
    renderer.setPauseMenu(&menu);
    renderer.setBindings(&devices.bindings());
    float masterVolume = 0.8f;
    bool audioEnabled = true;

    // Bindings persist next to the working directory. Not a platform config path
    // yet — that is a packaging decision, and this is still a dev build — but a
    // plain text file a player can fix by hand if they bind something unreachable.
    const std::string settingsPath = "footie-settings.cfg";
    const bool settingsLoaded = devices.bindings().load(settingsPath, masterVolume, audioEnabled);
    // Which build, which bindings era, which settings file. "RT does the wrong
    // thing" has three different fixes depending on whether the binary is
    // stale, the settings predate the era, or the pad genuinely sends something
    // odd — and this line plus --input-debug tells them apart from a log.
    fb::logInfo("Footie Bonanza {} — build expects bindings v{} — {} {}", FOOTIE_BUILD_ID,
                fb::Bindings::kVersion, settingsPath,
                settingsLoaded
                    ? "loaded (file was v" +
                          std::to_string(devices.bindings().loadedFileVersion) + ")"
                    : std::string("absent, using defaults"));
    // Anything the file rebinds away from the defaults is announced here, so a
    // misbehaving button and the line that explains it share one log.
    devices.logBindingDivergences();

    // Online play. Both are null for a local match, which is the case that must
    // keep working exactly as it did: a couch game should not pay for netcode.
    std::unique_ptr<fb::EnetTransport> transport;
    std::unique_ptr<fb::Session> session;
    std::string netText;
    bool netStalling = false;
    bool awaitingSession = false;

    // Identity for the parity handshake: which build this is, and what content it
    // has loaded. Two machines that differ in any of it would simulate different
    // matches, so the session refuses rather than letting it surface as a desync
    // once somebody is already playing.
    const auto identityFor = [&](int localPlayers) {
        fb::SessionIdentity identity;
        identity.buildLabel = FOOTIE_BUILD_ID;
        identity.buildId = fb::hashBytes(identity.buildLabel.data(), identity.buildLabel.size());
        identity.contentHash = mods.contentHash();
        identity.tuningHash = tuning.contentHash();
        // The list as well as the hash, so a refused join can name the mod that
        // differs instead of quoting two hex numbers at somebody who just
        // downloaded the game.
        for (const fb::ModStatus& mod : mods.status()) {
            if (mod.disabled) continue;
            identity.content.push_back(fb::ContentEntry{mod.id, mod.version, mod.sourceHash});
        }
        for (const auto& [file, hash] : tuning.tableHashes()) {
            identity.tuning.push_back(fb::ContentEntry{file, {}, hash});
        }
        identity.displayName = "player";
        identity.localPlayers = std::max(1, localPlayers);
        return identity;
    };

    // What this machine told the session it was running, kept for the lobby: the
    // screen shows the identity that actually went over the wire, not a fresh one
    // that could have drifted from it.
    fb::SessionIdentity onlineIdentity;
    fb::LobbyScreen lobby;

    // LAN discovery: the browser runs while the setup screen is open, so hosts on
    // the network appear in the address row; the responder runs while this
    // machine is hosting and waiting, so it appears in theirs.
    fb::DiscoveryBrowser lanBrowser;
    fb::DiscoveryResponder lanResponder;
    double nextLanProbe = 0.0;

    // Opens a session and waits for the other side. The match is not spawned here:
    // a joiner does not know what it is joining until the Welcome arrives, and the
    // host does not know how many humans are in the match until someone joins.
    const auto beginOnline = [&](const fb::MatchSetup& chosen) {
        transport = std::make_unique<fb::EnetTransport>();
        session = std::make_unique<fb::Session>();

        fb::SessionConfig config;
        config.rollback.inputDelayTicks = 2;
        config.rollback.maxRollbackTicks = 8;
        config.rollback.historyTicks = 24;
        // A desync writes a journal beside the game, so "it desynced" comes with
        // a file to send instead of a screenshot of hex.
        config.journalDirectory = ".";

        onlineIdentity = identityFor(chosen.humanSlots);
        if (chosen.network == fb::NetworkRole::Host) {
            fb::SessionMatch settings;
            settings.seed = 0x5052494b45525321ULL;
            settings.aiDifficulty = chosen.aiDifficulty;
            settings.halfLengthTicks = chosen.halfLengthTicks;
            settings.squads[0] = chosen.squads[0];
            settings.squads[1] = chosen.squads[1];
            settings.arena = chosen.arena;
            if (!session->host(*transport, chosen.port, onlineIdentity, settings, config)) {
                netText = session->failureText();
                session.reset();
                transport.reset();
                return;
            }
            netText = "waiting for a player on port " + std::to_string(chosen.port);
            awaitingSession = true;

            fb::DiscoveryInfo advert;
            advert.gamePort = chosen.port;
            advert.name = onlineIdentity.displayName;
            advert.buildLabel = onlineIdentity.buildLabel;
            advert.contentHash = onlineIdentity.contentHash;
            lanResponder.open(advert);
        } else {
            if (!session->join(*transport, chosen.address, chosen.port, onlineIdentity,
                               config)) {
                netText = session->failureText();
                session.reset();
                transport.reset();
                return;
            }
            netText = "connecting to " + chosen.address;
            awaitingSession = true;
        }
    };

    if (opts.hostOnline || opts.joinAddress != nullptr) {
        matchSetup.network = opts.hostOnline ? fb::NetworkRole::Host : fb::NetworkRole::Join;
        if (opts.joinAddress != nullptr) matchSetup.address = opts.joinAddress;
        matchSetup.port = static_cast<std::uint16_t>(opts.port);
        matchSetup.humanSlots = 1;
        setup.close();
        beginOnline(matchSetup);
    }

    fb::FixedTimestep timestep;
    double lastTime = GetTime();
    int frame = 0;

    const double startedAt = GetTime();
    bool timedShotTaken = false;
    while (!renderer.shouldClose()) {
        const double now = GetTime();
        if (opts.exitAfterSeconds > 0.0 && now - startedAt >= opts.exitAfterSeconds) {
            fb::logInfo("time limit reached ({:.1f}s, tick {})", now - startedAt,
                        sim.currentTick());
            break;
        }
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
        // The adapter itself is read every frame — refresh is only the scan.
        devices.pollFrame();

        // What each pad is actually sending, and what the grammar made of it:
        // the difference between "the game ignores my trigger" and "my trigger
        // arrives as something else entirely", readable from a log.
        static double nextInputLog = 0.0;
        if (opts.inputDebug && now >= nextInputLog) {
            nextInputLog = now + 1.0;
            for (int pad = 0; pad < 8; ++pad) {
                if (!IsGamepadAvailable(pad)) continue;
                std::string held;
                for (int b = 1; b <= GAMEPAD_BUTTON_RIGHT_THUMB; ++b) {
                    if (IsGamepadButtonDown(pad, b)) {
                        held += held.empty() ? "" : ",";
                        held += std::to_string(b);
                    }
                }
                const float lt = GetGamepadAxisMovement(pad, GAMEPAD_AXIS_LEFT_TRIGGER);
                const float rt = GetGamepadAxisMovement(pad, GAMEPAD_AXIS_RIGHT_TRIGGER);
                const float ltTravel = devices.triggerTravel(pad, GAMEPAD_AXIS_LEFT_TRIGGER);
                const float rtTravel = devices.triggerTravel(pad, GAMEPAD_AXIS_RIGHT_TRIGGER);
                const bool lob = ltTravel > 0.35f ||
                                 IsGamepadButtonDown(pad, GAMEPAD_BUTTON_LEFT_TRIGGER_2);
                const bool turbo = rtTravel > 0.35f ||
                                   IsGamepadButtonDown(pad, GAMEPAD_BUTTON_RIGHT_TRIGGER_2);
                fb::logInfo(
                    "input: pad{} '{}' buttons[{}] LT axis {:+.2f} (travel {:.2f}) "
                    "RT axis {:+.2f} (travel {:.2f}) -> lob {} turbo {}",
                    pad, GetGamepadName(pad) != nullptr ? GetGamepadName(pad) : "?",
                    held.empty() ? "-" : held, static_cast<double>(lt),
                    static_cast<double>(ltTravel), static_cast<double>(rt),
                    static_cast<double>(rtTravel), lob ? "ON" : "off",
                    turbo ? "ON" : "off");
            }

            // And the sim's side of the same story: the actions slot 0's
            // character is actually being driven with, after every layer of
            // grammar, binding and routing. The device line and this line
            // disagreeing is a routing bug; agreeing means whatever happens
            // next is the simulation's honest response.
            for (auto [entity, human, input] :
                 sim.world().registry.view<fb::CHumanControlled, fb::CPlayerInput>().each()) {
                if (human.slot != 0) continue;
                static constexpr std::pair<fb::Button, const char*> kNames[] = {
                    {fb::Button::Sprint, "sprint"},   {fb::Button::Pass, "pass"},
                    {fb::Button::Lob, "lob"},         {fb::Button::Shoot, "shoot"},
                    {fb::Button::LobShot, "lob-shot"}, {fb::Button::Tackle, "tackle"},
                    {fb::Button::Slide, "slide"},     {fb::Button::Dodge, "dodge"},
                    {fb::Button::UseItem, "item"},    {fb::Button::SwitchItem, "next-item"},
                    {fb::Button::Switch, "switch"},   {fb::Button::CallKeeper, "keeper"},
                };
                std::string actions;
                for (const auto& [button, name] : kNames) {
                    if ((input.frame.held & fb::bit(button)) != 0u) {
                        actions += actions.empty() ? "" : ",";
                        actions += name;
                    }
                }
                fb::logInfo("input: slot 0 sim-held [{}]", actions.empty() ? "-" : actions);
            }
        }

        // Opening the menu is checked before input is polled, so the press that
        // opens it is not also delivered to the pitch.
        // Setup owns the frame while it is up: no ticks, no pause menu, no HUD.
        if (setup.isOpen()) {
            // Browse the LAN while the screen is up. One datagram a second; the
            // list feeds the address row, which only shows in Join mode anyway.
            if (!lanBrowser.isOpen()) lanBrowser.open();
            if (now >= nextLanProbe) {
                lanBrowser.probe();
                nextLanProbe = now + 1.0;
            }
            lanBrowser.poll();
            setup.setDiscovered(lanBrowser.hosts());

            const fb::SetupScreen::Result result =
                setup.update(devices, sim.world(), matchSetup);
            if (result == fb::SetupScreen::Result::Quit) break;
            if (result == fb::SetupScreen::Result::Start) {
                lanBrowser.close();
                if (matchSetup.network == fb::NetworkRole::Local) {
                    startMatch(matchSetup, 0x5052494b45525321ULL);
                } else {
                    beginOnline(matchSetup);
                }
            }

            BeginDrawing();
            setup.draw(renderer.type(), sim.world());
            EndDrawing();

            ++frame;
            if (opts.screenshotPath && frame == opts.screenshotFrame) {
                TakeScreenshot(opts.screenshotPath);
            }
            if (opts.screenshotPath && opts.screenshotAtSeconds > 0.0 && !timedShotTaken &&
                now - startedAt >= opts.screenshotAtSeconds) {
                TakeScreenshot(opts.screenshotPath);
                timedShotTaken = true;
            }
            // The frame limit applies here too. Without it, --frames on a build that
            // opens on the setup screen never exits, which is a smoke test that
            // hangs rather than one that passes.
            if (opts.exitAfterFrames > 0 && frame >= opts.exitAfterFrames) break;
            continue;
        }

        // Waiting for the other end. No ticks and no world yet: a joiner does not
        // know what match it is joining until the Welcome arrives, and a host does
        // not know how many humans are in it until someone does.
        if (session && awaitingSession) {
            session->pump();

            // A lobby you cannot leave is a bug by another name: a host waiting on
            // a port had no way back to the menu short of quitting the game.
            bool cancelled = IsKeyPressed(KEY_ESCAPE);
            for (int pad = 0; pad < 8 && !cancelled; ++pad) {
                cancelled = IsGamepadAvailable(pad) &&
                            IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT);
            }
            if (cancelled) {
                lanResponder.close();
                session.reset();
                transport.reset();
                awaitingSession = false;
                netText.clear();
                setup.open(devices, sim.world());
                continue;
            }

            lanResponder.poll();

            if (session->state() == fb::SessionState::Failed) {
                netText = "connection failed: " + session->failureText();
                fb::logError("{}", netText);
                lanResponder.close();
                session.reset();
                transport.reset();
                awaitingSession = false;
                setup.open(devices, sim.world());
                continue;
            }

            // The host waits for somebody; a joiner waits to be told who it is.
            const std::vector<fb::SessionPeerView> peers = session->peers();
            const bool guestReady = !(matchSetup.network == fb::NetworkRole::Host) &&
                                    session->state() == fb::SessionState::Lobby;
            bool hostReady = false;
            int remotePlayers = 0;
            for (const fb::SessionPeerView& peer : peers) {
                if (peer.ready && peer.connected) {
                    hostReady = true;
                    remotePlayers += peer.localPlayers;
                }
            }

            if (guestReady || ((matchSetup.network == fb::NetworkRole::Host) && hostReady)) {
                fb::MatchSetup agreed = matchSetup;
                const fb::SessionMatch& settings = session->match();
                agreed.aiDifficulty = settings.aiDifficulty;
                agreed.halfLengthTicks = settings.halfLengthTicks;
                agreed.squads = {settings.squads[0], settings.squads[1]};
                agreed.arena = settings.arena;
                // Every peer spawns the same scene: one character per human in the
                // session, in slot order, on both machines.
                agreed.humanSlots = session->localPlayers() + remotePlayers;

                // Sides are derived from the session slot, not from either menu:
                // both peers must place the same people on the same teams, and each
                // one's own setup screen knows only what it picked locally. Slot 0
                // is home, slot 1 away, so a host and a joiner are opponents by
                // default rather than sharing a side.
                for (int slot = 0; slot < fb::kMaxHumanSlots; ++slot) {
                    agreed.slotTeams[static_cast<std::size_t>(slot)] =
                        static_cast<fb::TeamId>(slot % 2);
                }

                startMatch(agreed, settings.seed);
                session->beginMatch(sim);
                awaitingSession = false;
                netText.clear();
                // Stop advertising: a join attempt now would be refused as
                // already started, so appearing in browse lists is only bait.
                lanResponder.close();
            } else {
                BeginDrawing();
                lobby.draw(renderer.type(), fb::lobbySides(onlineIdentity, session->peers()),
                           netText);
                EndDrawing();
                ++frame;
                if (opts.exitAfterFrames > 0 && frame >= opts.exitAfterFrames) break;
                continue;
            }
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
            // The debug page's catalogue: whatever the item table has registered
            // right now, with the mod prefix trimmed for reading.
            {
                std::vector<fb::PauseMenu::DebugItem> catalog;
                const fb::World& w = sim.world();
                for (int i = 0; i < w.itemTable.count; ++i) {
                    std::string name = w.contentName(w.itemTable.ids[i]);
                    if (const auto slash = name.rfind('/'); slash != std::string::npos) {
                        name.erase(0, slash + 1);
                    }
                    catalog.push_back({w.itemTable.ids[i], std::move(name)});
                }
                menu.setDebugItems(std::move(catalog));
            }

            const fb::MenuAction action = menu.update(devices, masterVolume,
                                                      audioEnabled);
            audio.setEnabled(audioEnabled);
            audio.setMasterVolume(masterVolume);

            // Debug grants apply offline only: a bomb one peer never heard
            // about is a desync with extra steps.
            if (action == fb::MenuAction::GrantItem || action == fb::MenuAction::ClearPockets) {
                if (session) {
                    fb::logInfo("debug menu: disabled during online play");
                } else {
                    fb::World& w = sim.world();
                    fb::TeamId myTeam = 0;
                    for (auto [entity, human, team] :
                         w.registry.view<fb::CHumanControlled, fb::CTeam>().each()) {
                        if (!human.aiDriven && team.team < 2) {
                            myTeam = team.team;
                            break;
                        }
                    }
                    if (action == fb::MenuAction::ClearPockets) {
                        w.teamItems = {};
                        fb::logInfo("debug: both pockets cleared");
                    } else {
                        const fb::TeamId target =
                            menu.grantToOpponents() ? static_cast<fb::TeamId>(1 - myTeam)
                                                    : myTeam;
                        if (w.teamItems[target].add(menu.grantItem())) {
                            fb::logInfo("debug: '{}' granted to team {}",
                                        w.contentName(menu.grantItem()), target);
                        } else {
                            fb::logInfo("debug: team {} pocket is full", target);
                        }
                    }
                }
            }

            if (action == fb::MenuAction::RestartMatch) {
                menu.close();
                setup.open(devices, sim.world());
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

        // Polled into a scratch array rather than straight into the world, because
        // online the driver owns world.humanInput: it writes every slot every tick,
        // including the remote ones, and anything written there beforehand is either
        // overwritten or — worse — survives into a slot it does not belong to.
        std::array<fb::InputFrame, fb::kMaxHumanSlots> polled{};
        devices.poll(polled);
        // A paused world takes no input at all: the frames that reach the tick
        // while a menu is up would otherwise be whatever the sticks happen to be
        // resting on.
        if (menu.isOpen()) polled = {};
        if (!session) sim.world().humanInput = polled;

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

        // Opening the menu online is a request, not a freeze. Stopping our own
        // simulation while the other machine plays on would just be falling behind,
        // so the vote goes out and the match keeps running until everybody stops on
        // the same tick — usually within a fifth of a second.
        if (session) {
            static bool votedPause = false;
            if (menu.isOpen() != votedPause) {
                votedPause = menu.isOpen();
                session->votePause(votedPause);
            }
        }

        // Slow motion is applied here, in the outer loop, never inside the
        // simulation: it changes how much real time feeds the accumulator, so
        // the tick sequence is untouched and a replay still holds. Online the menu
        // does not stop the clock by itself: the session decides when to stop, and
        // the ticks it declines to run are what actually pauses the match.
        timestep.setTimeScale((menu.isOpen() && !session) ? 0.0 : renderer.timeScale());

        const fb::FixedTimestep::Step step = timestep.advance(realDt);
        if (session) {
            session->pump();

            if (session->state() == fb::SessionState::Failed ||
                session->state() == fb::SessionState::Ended) {
                // A desync, a refusal, or the other side leaving. Say what happened
                // and go back to setup rather than carrying on with a match that is
                // no longer shared.
                fb::logError("net: session over — {}", session->failureText().empty()
                                                            ? "the other player left"
                                                            : session->failureText());
                session->leave();
                session.reset();
                transport.reset();
                setup.open(devices, sim.world());
                continue;
            }

            // Online the stall is the whole point: past the rollback window the
            // simulation waits rather than mispredicting further, and the frame is
            // drawn again with an indicator instead of the match running on a guess.
            netStalling = false;
            for (int i = 0; i < step.ticks; ++i) {
                const fb::TickOutcome outcome = session->advance(std::span<const fb::InputFrame>(
                    polled.data(), static_cast<std::size_t>(session->localPlayers())));
                // Only a real stall is worth telling the player about. A tick given
                // back to stay level with the other machine is the pacing working,
                // and flashing a connection warning for it would light the indicator
                // up on every healthy session.
                if (outcome == fb::TickOutcome::Stalled) netStalling = true;
                if (outcome != fb::TickOutcome::Advanced) break;
            }

            // A line a second while online, so a session that goes wrong in the
            // field leaves something to read afterwards. The numbers are the ones
            // that explain a stall: where we are, what we are waiting for, and how
            // the two clocks compare.
            static double nextNetLog = 0.0;
            if (opts.netDebug && now >= nextNetLog) {
                nextNetLog = now + 1.0;
                const fb::RollbackDriver* d = session->driver();
                fb::logInfo("net: tick {} confirmed {} gap0 {} gap1 {} stalls {} "
                            "advantage {} transfer {}",
                            d != nullptr ? d->currentTick() : 0,
                            d != nullptr ? d->confirmedTick() : 0,
                            d != nullptr ? d->firstMissing(0, d->confirmedTick()) : 0,
                            d != nullptr ? d->firstMissing(1, d->confirmedTick()) : 0,
                            d != nullptr ? d->stats().stalls : 0,
                            session->clock().frameAdvantage,
                            static_cast<int>(session->transfer()));
            }

            const std::vector<fb::SessionPeerView> peers = session->peers();
            int rtt = -1;
            for (const fb::SessionPeerView& peer : peers) {
                if (peer.connected) rtt = std::max(rtt, peer.roundTripMs);
            }
            netText = session->isPaused()  ? "paused"
                      : netStalling          ? "waiting for the network"
                      : (rtt >= 0 ? std::to_string(rtt) + " ms" : "online");
            if (!netStalling && session->clock().frameAdvantage > 0) {
                netText += "  +" + std::to_string(session->clock().frameAdvantage);
            }
        } else {
            for (int i = 0; i < step.ticks; ++i) {
                sim.tick();
            }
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
            if (command.isAudio) {
                audio.playNamed(command.path, command.volume, command.pitch);
            } else if (command.hasPos) {
                // Visual effects used to be dropped on the floor here — every
                // fx.play in every mod did nothing, which is how "is the banana
                // missing a model?" got asked about an item whose every effect
                // was invisible.
                renderer.modFxBurst(command.path, command.pos, sim.world().tuning.juice);
            }
        }

        fb::RenderStats stats;
        stats.alpha = step.alpha;
        stats.simTicksThisFrame = step.ticks;
        if (session && session->state() == fb::SessionState::Playing) {
            stats.net.online = true;
            int rtt = -1;
            for (const fb::SessionPeerView& peer : session->peers()) {
                if (peer.connected) rtt = std::max(rtt, peer.roundTripMs);
            }
            stats.net.roundTripMs = rtt;
            stats.net.frameAdvantage = session->clock().frameAdvantage;
            stats.net.ticksGivenBack = session->clock().ticksGivenBack;
            if (const fb::RollbackDriver* d = session->driver()) {
                // The meter is a rate, sampled once a second: the totals only ever
                // grow, and "how bad has it ever been" is the log's job.
                static double nextRollbackSample = 0.0;
                static int lastRolledBackTicks = 0;
                static int rolledBackPerSecond = 0;
                if (now >= nextRollbackSample) {
                    rolledBackPerSecond = d->stats().rolledBackTicks - lastRolledBackTicks;
                    lastRolledBackTicks = d->stats().rolledBackTicks;
                    nextRollbackSample = now + 1.0;
                }
                stats.net.rolledBackPerSecond = rolledBackPerSecond;
                stats.net.deepestRollback = d->stats().deepestRollback;
                stats.net.stalls = d->stats().stalls;
                stats.net.confirmedBehind = d->currentTick() > d->confirmedTick()
                                                ? d->currentTick() - d->confirmedTick()
                                                : 0;
            }
        }
        stats.clamped = step.clamped;
        stats.tuningReloads = tuning.reloadCount();
        stats.netText = session ? netText : std::string();
        stats.netStalling = netStalling;

        renderer.drawFrame(sim.world(), step.alpha, stats);

        ++frame;
        if (opts.screenshotPath && frame == opts.screenshotFrame) {
            TakeScreenshot(opts.screenshotPath);
            fb::logInfo("screenshot written to {}", opts.screenshotPath);
        }
        if (opts.screenshotPath && opts.screenshotAtSeconds > 0.0 && !timedShotTaken &&
            now - startedAt >= opts.screenshotAtSeconds) {
            TakeScreenshot(opts.screenshotPath);
            timedShotTaken = true;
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
