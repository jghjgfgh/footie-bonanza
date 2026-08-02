#pragma once

// Match setup and press-to-join (DESIGN.md 3.6).
//
// The gap this closes: the game claimed every connected device at startup and
// dealt them into alternating teams, which is a Phase 1 stand-in whose own comment
// said Phase 4 would replace it. It never did, so couch multiplayer — the reason
// controller support exists at all — had no way in. `pollForJoin` was written and
// never called by anything.
//
// Built on the same pieces as the pause menu: raw device input rather than bound
// actions (a player rebinding Pass to Enter must still be able to press Enter to
// join), focus navigation that works from a pad, and the same panel look.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "footie/core/tuning.h"
#include "footie/net/discovery.h"
#include "footie/render/input_devices.h"
#include "footie/render/typography.h"
#include "footie/sim/input.h"
#include "footie/sim/world.h"

namespace fb {

// Whether this match is played on one machine or across the network
// (DESIGN.md 3.7). Hosting and joining are the same match: the only difference is
// who decides the settings and who is told them.
enum class NetworkRole : std::uint8_t { Local, Host, Join };

// What the setup screen hands back to the host when it is done.
struct MatchSetup {
    int humanSlots = 0;
    int aiDifficulty = 0;
    TickCount halfLengthTicks = 0;  // 0 leaves the tuned value alone

    // Which squad each side plays as. kNoContent means "whatever is registered",
    // which is also what an unmodded build gets.
    std::array<ContentId, 2> squads{};
    ContentId arena = kNoContent;

    // Which side each human slot plays for, in slot order. Filled from the join
    // list, so the team a player picked on the setup screen is the team they get.
    std::array<TeamId, kMaxHumanSlots> slotTeams{};

    NetworkRole network = NetworkRole::Local;
    std::string address = "127.0.0.1";
    std::uint16_t port = 7777;
};

class SetupScreen {
public:
    enum class Result { Waiting, Start, Quit };

    // `difficulty` is the level the world is currently on, so the screen opens
    // showing what you would get by pressing start.
    // `roster` supplies the squads to choose between; an empty one just hides the
    // rows, since a build with no characters has nothing to pick.
    void open(InputDevices& devices, const World& world);

    // Jumps the network row to a given mode. For the layout tool, which
    // screenshots the join screen — discovered hosts and all — without a hand
    // on a keyboard.
    void presetNetwork(NetworkRole role) { network_ = static_cast<int>(role); }
    bool isOpen() const { return open_; }
    void close() { open_ = false; }

    // Polls devices, handles joining, leaving and team changes. Returns Start when
    // the players have said they are ready.
    Result update(InputDevices& devices, const World& world, MatchSetup& setup);
    // Takes the world rather than the pieces: it needs the roster, the difficulty
    // names *and* the content-name lookup, and that lookup lives on World precisely
    // so presentation does not have to link the modding layer to read a string.
    void draw(const Typography& type, const World& world) const;

private:
    // The settings rows that exist right now. Built once and used by both the
    // input handling and the drawing, because the two reading the same list from
    // different ends is how a row gets edited while a different one is highlighted
    // — which is what happened the moment the online rows were added to a switch
    // that indexed rows by hand.
    enum class Row : std::uint8_t {
        Difficulty,
        HalfLength,
        HomeSquad,
        AwaySquad,
        Arena,
        Network,
        Address,
    };
    std::vector<Row> rows(const World& world) const;

    struct SlotView {
        bool joined = false;
        int deviceId = 0;
        std::string deviceName;
        TeamId team = 0;
        bool ready = false;
    };

    void refreshSlots(const InputDevices& devices);

public:
    // The current LAN browse results. The screen only reads them; the browser —
    // its socket, its cadence — belongs to the app, which knows when the screen
    // is open and what the machine is doing.
    void setDiscovered(std::vector<DiscoveredHost> hosts);

private:

    bool open_ = false;
    std::array<SlotView, kMaxHumanSlots> slots_{};

    // Difficulty and half length sit under the join list, driven by whoever is in
    // slot 0 — someone has to own the match settings, and the first player in is
    // the least surprising answer.
    int focus_ = 0;
    int difficulty_ = 0;
    int halfMinutes_ = 3;
    std::array<int, 2> squad_{};   // index into the roster's presets, per team
    int arena_ = 0;                // index into the arena table
    int network_ = 0;              // NetworkRole
    std::string address_ = "127.0.0.1";
    bool editingAddress_ = false;

    // Hosts found on the local network, fed in by whoever runs the browser. On
    // the address row, left and right step through these instead of nothing —
    // typing an address stays possible and stays the fallback.
    std::vector<DiscoveredHost> discovered_;
    bool addressUntouched_ = false;   // first keystroke replaces rather than appends
    std::string addressBefore_;       // restored if the edit is cancelled
    float repeatCooldown_ = 0.0f;
};

}  // namespace fb
