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
#include "footie/net/session.h"
#include "footie/render/input_devices.h"
#include "footie/render/lobby_screen.h"
#include "footie/render/menu.h"
#include "footie/render/renderer.h"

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

        menu.close();
        BeginDrawing();
        lobby.draw(renderer.type(), sides, "waiting for kickoff");
        EndDrawing();
        TakeScreenshot((outDir + "/lobby-" + size.name + ".png").c_str());
    }

    CloseWindow();
    std::printf("wrote %d layouts to %s\n", static_cast<int>(sizes.size()) * 2, outDir.c_str());
    return 0;
}
