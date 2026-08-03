// Screenshots of the UI layouts nobody can eyeball from a headless box.
//
// The menu's three-column controls page, and the online lobby, drawn at the
// window sizes players actually use and written out as PNGs. Runs under Xvfb
// with software GL, which is how a development machine with no display gets to
// answer "does the third column fit at 1024 wide" with a picture instead of a
// guess.
//
// Usage: layout-shot <output-directory>

#include <cstdio>
#include <string>
#include <vector>

#include <raylib.h>

#include "footie/core/paths.h"
#include "footie/core/tuning.h"
#include "footie/net/discovery.h"
#include "footie/net/session.h"
#include "footie/render/input_devices.h"
#include "footie/render/lobby_screen.h"
#include "footie/render/menu.h"
#include "footie/render/renderer.h"
#include "footie/render/setup_screen.h"
#include "footie/script/mod_host.h"
#include "footie/script/mod_manifest.h"
#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

int main(int argc, char** argv) {
    const std::string outDir = argc > 1 ? argv[1] : ".";

    struct Size {
        int width;
        int height;
        const char* name;
    };
    const std::vector<Size> sizes = {
        {800, 600, "800x600"},        {1024, 768, "1024x768"},
        {1280, 720, "1280x720"},      {1920, 1080, "1920x1080"},
        {2560, 1440, "2560x1440"},
    };

    fb::Renderer renderer;
    if (!renderer.init(sizes.front().width, sizes.front().height, "layout check")) {
        std::fprintf(stderr, "no window; is a display available?\n");
        return 1;
    }
    const std::string assets = fb::resolveDataDirectory(
        FOOTIE_ASSETS_DIR, GetApplicationDirectory(), "assets",
        [](const std::filesystem::path& candidate) {
            return fb::directoryHolds(candidate, "characters/skeleton.ozz");
        });
    renderer.loadFonts(assets);

    fb::InputDevices devices;
    fb::PauseMenu menu;
    float volume = 1.0f;
    bool audio = true;

    // A lobby with enough in it to stress the cards: two machines, full mod
    // lists, a ping, and the parity line.
    fb::SessionIdentity self;
    self.displayName = "wesley";
    self.buildLabel = "84c76fd";
    self.content = {{"base-items", "1.0.0", 1}, {"base-hazards", "1.0.0", 2},
                    {"base-arenas", "1.0.0", 3}, {"base-roster", "1.0.0", 4},
                    {"example-beachball", "1.0.0", 5}};
    fb::SessionPeerView peer;
    peer.name = "challenger";
    peer.buildLabel = "84c76fd";
    peer.content = self.content;
    peer.connected = true;
    peer.ready = true;
    peer.roundTripMs = 34;
    const std::vector<fb::LobbySide> sides = fb::lobbySides(self, {peer});
    fb::LobbyScreen lobby;

    // A real match, mods and all, run past kickoff so the pitch has a game on
    // it: the HUD and the debug overlay are drawn over what they would really
    // cover, not over an empty arena.
    fb::Simulation sim(0x5C0075ULL);
    fb::TuningStore tuning;
    tuning.loadAll(fb::resolveTuningDirectory(FOOTIE_TUNING_DIR, "."));
    sim.world().tuning = tuning.tables();
    fb::ModHost mods;
    mods.attach(sim.world());
    fb::ModHostOptions modOptions;
    modOptions.modsDirectory = fb::resolveModsDirectory(FOOTIE_MODS_DIR, ".");
    modOptions.seed = 0x5C0075ULL;
    mods.loadAll(modOptions);
    sim.world().arenaTable.chosen = fb::ModHost::internContent("base-arenas/thunder-dome");
    spawnMatchScene(sim.world(), 1);
    for (int i = 0; i < 700; ++i) {
        sim.tick();
        sim.world().bus.clearFrameEvents();
    }
    // Two items in the home team's pocket, so the match shots show the HUD row
    // the debug overlay used to monopolise — the "+1" tail included.
    {
        fb::World& w = sim.world();
        if (w.itemTable.count > 0) {
            w.teamItems[0].add(w.itemTable.ids[0]);
            w.teamItems[0].add(w.itemTable.ids[w.itemTable.count > 1 ? 1 : 0]);
        }

        // A status aura on one player and a trap marker on the pitch, so the
        // item-presentation layer is in the pictures too.
        for (auto [entity, team, statuses] :
             w.registry.view<fb::CTeam, fb::CStatusEffects>().each()) {
            if (team.team != 0) continue;
            statuses.slots[0].id = fb::ModHost::internContent("base-items/boosted");
            statuses.slots[0].remaining = 100000;
            statuses.slots[0].color = 0xFFD75Au;
            break;
        }
        const entt::entity marker = w.registry.create();
        w.registry.emplace<fb::CTransform>(marker,
                                           fb::CTransform{fb::Vec3{2.0f, 0.0f, 3.0f}, fb::Quat{}});
        w.registry.emplace<fb::CRenderable>(marker,
                                            fb::CRenderable{fb::RenderKind::Marker});
        w.registry.emplace<fb::CModMarker>(marker, fb::CModMarker{});

        // The renderer draws from the snapshot, which is pushed at the end of a
        // tick — staging after the last tick would leave all of this invisible,
        // which is exactly the mistake this tool exists to catch in others.
        for (int i = 0; i < 5; ++i) {
            sim.tick();
            sim.world().bus.clearFrameEvents();
        }
    }

    fb::RenderStats stats;
    stats.alpha = 0.5f;
    stats.simTicksThisFrame = 1;
    stats.netText = "34 ms";
    stats.net.online = true;
    stats.net.roundTripMs = 34;
    stats.net.frameAdvantage = 1;
    stats.net.rolledBackPerSecond = 12;
    stats.net.deepestRollback = 4;
    stats.net.confirmedBehind = 6;

    fb::SetupScreen setup;

    for (const Size& size : sizes) {
        SetWindowSize(size.width, size.height);

        // Two frames per size: raylib applies the resize on the frame after the
        // request, and a screenshot of the old size with the new name would be
        // exactly the kind of lie this tool exists to prevent.
        for (int settle = 0; settle < 2; ++settle) {
            BeginDrawing();
            ClearBackground(Color{9, 12, 18, 255});
            EndDrawing();
        }

        menu.openControls();
        BeginDrawing();
        ClearBackground(Color{30, 60, 35, 255});   // pitch-green, so the scrim reads
        menu.update(devices, volume, audio);
        menu.draw(renderer.type());
        EndDrawing();
        TakeScreenshot((outDir + "/menu-" + size.name + ".png").c_str());

        // The debug page, fed the real item table the mods registered.
        {
            std::vector<fb::PauseMenu::DebugItem> catalog;
            fb::World& w = sim.world();
            for (int i = 0; i < w.itemTable.count; ++i) {
                std::string name = w.contentName(w.itemTable.ids[i]);
                if (const auto slash = name.rfind('/'); slash != std::string::npos) {
                    name.erase(0, slash + 1);
                }
                catalog.push_back({w.itemTable.ids[i], std::move(name)});
            }
            menu.setDebugItems(std::move(catalog));
        }
        menu.openDebug();
        BeginDrawing();
        ClearBackground(Color{30, 60, 35, 255});
        menu.update(devices, volume, audio);
        menu.draw(renderer.type());
        EndDrawing();
        TakeScreenshot((outDir + "/debug-" + size.name + ".png").c_str());

        menu.close();
        BeginDrawing();
        lobby.draw(renderer.type(), sides, "waiting for kickoff");
        EndDrawing();
        TakeScreenshot((outDir + "/lobby-" + size.name + ".png").c_str());

        // The match itself, HUD, overlay, connection badge and all.
        BeginDrawing();
        renderer.drawFrame(sim.world(), stats.alpha, stats);
        EndDrawing();
        TakeScreenshot((outDir + "/match-" + size.name + ".png").c_str());

        // The setup screen in join mode, with hosts found on the network: the
        // address row's busiest state.
        setup.open(devices, sim.world());
        setup.presetNetwork(fb::NetworkRole::Join);
        setup.setDiscovered({{"192.168.1.23", 7777, "wesley's match", "654f42c", 1, 0},
                             {"192.168.1.40", 7788, "lunchtime league", "654f42c", 2, 0}});
        fb::MatchSetup discard;
        setup.update(devices, sim.world(), discard);
        BeginDrawing();
        setup.draw(renderer.type(), sim.world());
        EndDrawing();
        TakeScreenshot((outDir + "/setup-" + size.name + ".png").c_str());
        setup.close();
    }

    CloseWindow();
    std::printf("wrote %d layouts to %s\n", static_cast<int>(sizes.size()) * 5, outDir.c_str());
    return 0;
}
