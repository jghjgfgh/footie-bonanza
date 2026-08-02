#include "footie/render/setup_screen.h"

#include <algorithm>
#include <cmath>

#include <raylib.h>

namespace fb {
namespace {

// Raw device input again, for the same reason the pause menu uses it: the bindings
// are a thing the player edits, and joining must not depend on them being sane.
struct SetupInput {
    bool confirm = false;
    bool back = false;
    bool left = false;
    bool right = false;
    bool up = false;
    bool down = false;
    bool start = false;
};

SetupInput readInput() {
    SetupInput in;
    in.confirm = IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_SPACE);
    in.back = IsKeyPressed(KEY_ESCAPE);
    in.start = IsKeyPressed(KEY_F1);

    // The match settings are driven by the arrow keys, and by nothing else.
    //
    // They used to answer to A/D and W/S as well, and to every gamepad's d-pad,
    // which collided with the one other thing those do on this screen: change the
    // team of the player holding them. A pad player picking a side also stepped the
    // difficulty, and — worse — the settings were disabled outright whenever the
    // keyboard was a player, to stop the same thing happening there. That made the
    // address field unreachable for anyone playing on the keyboard, which is to say
    // it made joining an online match by typing an address impossible.
    in.left = IsKeyPressed(KEY_LEFT);
    in.right = IsKeyPressed(KEY_RIGHT);
    in.up = IsKeyPressed(KEY_UP);
    in.down = IsKeyPressed(KEY_DOWN);

    for (int pad = 0; pad < 8; ++pad) {
        if (!IsGamepadAvailable(pad)) continue;
        in.confirm |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_DOWN);
        in.back |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT);
        in.start |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_MIDDLE_RIGHT);
    }
    return in;
}

// Which device, if any, is asking to change its own team this frame. Team choice
// has to come from the pad that owns the slot, not from whoever happens to be
// holding the keyboard — four players changing each other's teams is chaos.
bool deviceWantsTeamChange(int deviceId, int& direction) {
    if (deviceId == kKeyboardDeviceId) {
        // A and D, not the arrows: the arrows belong to the settings list, and a
        // keyboard player has to be able to reach it.
        if (IsKeyPressed(KEY_A)) { direction = -1; return true; }
        if (IsKeyPressed(KEY_D)) { direction = 1; return true; }
        return false;
    }
    if (IsGamepadButtonPressed(deviceId, GAMEPAD_BUTTON_LEFT_FACE_LEFT)) {
        direction = -1;
        return true;
    }
    if (IsGamepadButtonPressed(deviceId, GAMEPAD_BUTTON_LEFT_FACE_RIGHT)) {
        direction = 1;
        return true;
    }
    return false;
}

bool deviceWantsLeave(int deviceId) {
    if (deviceId == kKeyboardDeviceId) return IsKeyPressed(KEY_BACKSPACE);
    return IsGamepadButtonPressed(deviceId, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT);
}

}  // namespace

void SetupScreen::open(InputDevices& devices, const World& world) {
    open_ = true;
    focus_ = 0;
    // Opens on the level the match would actually use, clamped the same way every
    // other read of this index is.
    difficulty_ = std::clamp(world.aiDifficulty, 0,
                             std::max(0, world.tuning.difficulty.levelCount - 1));
    arena_ = 0;

    const World::Roster& roster = world.roster;
    // Two different squads by default when there are two to have: a match between
    // identical teams is the thing the roster exists to stop.
    squad_[0] = 0;
    squad_[1] = roster.presetCount > 1 ? 1 : 0;

    devices.refresh();
    refreshSlots(devices);
}

void SetupScreen::refreshSlots(const InputDevices& devices) {
    for (SlotView& slot : slots_) slot = SlotView{};

    for (const DeviceAssignment& assignment : devices.assignments()) {
        if (assignment.humanSlot < 0 || assignment.humanSlot >= kMaxHumanSlots) continue;
        SlotView& slot = slots_[static_cast<std::size_t>(assignment.humanSlot)];
        slot.joined = true;
        slot.deviceId = assignment.deviceId;
        slot.team = assignment.team;

        for (const DeviceInfo& device : devices.devices()) {
            if (device.id == assignment.deviceId) slot.deviceName = device.name;
        }
        if (slot.deviceName.empty()) slot.deviceName = "device";
    }
}

std::vector<SetupScreen::Row> SetupScreen::rows(const World& world) const {
    std::vector<Row> out{Row::Difficulty, Row::HalfLength};
    if (world.roster.presetCount > 0) {
        out.push_back(Row::HomeSquad);
        out.push_back(Row::AwaySquad);
    }
    if (world.arenaTable.count > 0) out.push_back(Row::Arena);
    out.push_back(Row::Network);
    // Only worth showing when there is something to type into.
    if (network_ == static_cast<int>(NetworkRole::Join)) out.push_back(Row::Address);
    return out;
}

void SetupScreen::setDiscovered(std::vector<DiscoveredHost> hosts) {
    discovered_ = std::move(hosts);
}

SetupScreen::Result SetupScreen::update(InputDevices& devices, const World& world,
                                        MatchSetup& setup) {
    const DifficultyTuning& levels = world.tuning.difficulty;
    const World::Roster& roster = world.roster;
    const World::ArenaTable& arenas = world.arenaTable;
    if (!open_) return Result::Waiting;

    // Devices are re-scanned every frame here rather than once a second: this is
    // the screen where someone is plugging a pad in, and a second's delay reads as
    // the game not noticing.
    devices.refresh();
    refreshSlots(devices);

    const SetupInput in = readInput();

    // --- joining -----------------------------------------------------------
    const int joining = devices.pollForJoin();
    if (joining != -1000) {
        for (int slotIndex = 0; slotIndex < kMaxHumanSlots; ++slotIndex) {
            if (slots_[static_cast<std::size_t>(slotIndex)].joined) continue;
            // Alternating teams as a starting point, which is what two people
            // sitting down usually want; either can change it immediately.
            devices.assign(joining, slotIndex, static_cast<TeamId>(slotIndex % 2));
            refreshSlots(devices);
            break;
        }
    }

    // --- leaving and team changes, from the device that owns the slot -------
    for (int slotIndex = 0; slotIndex < kMaxHumanSlots; ++slotIndex) {
        SlotView& slot = slots_[static_cast<std::size_t>(slotIndex)];
        if (!slot.joined) continue;

        if (deviceWantsLeave(slot.deviceId)) {
            devices.unassign(slotIndex);
            refreshSlots(devices);
            continue;
        }

        int direction = 0;
        if (deviceWantsTeamChange(slot.deviceId, direction) && direction != 0) {
            const TeamId team = slot.team == 0 ? 1 : 0;
            devices.unassign(slotIndex);
            devices.assign(slot.deviceId, slotIndex, team);
            refreshSlots(devices);
        }
    }

    // --- match settings ------------------------------------------------------
    // The arrow keys, whether or not the keyboard is also playing. Team changes use
    // A/D and the pads' own d-pads, so there is nothing left to collide with.
    const std::vector<Row> settingRows = rows(world);
    const int settingCount = static_cast<int>(settingRows.size());
    focus_ = std::clamp(focus_, 0, settingCount - 1);

    // Typing an address takes the keyboard away from everything else, including
    // the arrow keys — otherwise entering "1" in an address would also step the
    // difficulty.
    if (editingAddress_) {
        for (int c = GetCharPressed(); c > 0; c = GetCharPressed()) {
            const bool allowed = (c >= '0' && c <= '9') || c == '.' || c == ':' ||
                                 (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-';
            if (!allowed) continue;
            // The first character typed replaces what was there. A field that opens
            // holding "127.0.0.1" and appends produces "127.0.0.1192.168.1.23",
            // which is exactly what typing an address into it used to do.
            if (addressUntouched_) {
                address_.clear();
                addressUntouched_ = false;
            }
            if (address_.size() < 40) address_.push_back(static_cast<char>(c));
        }
        if (IsKeyPressed(KEY_BACKSPACE)) {
            addressUntouched_ = false;   // correcting the old value, not replacing it
            if (!address_.empty()) address_.pop_back();
        }
        if (IsKeyPressed(KEY_ENTER)) editingAddress_ = false;
        if (IsKeyPressed(KEY_ESCAPE)) {
            // Cancels the edit and nothing else. Escape is also "leave the setup
            // screen", and without stopping here it did both at once.
            address_ = addressBefore_;
            editingAddress_ = false;
        }
        return Result::Waiting;
    }
    {
        if (in.up) focus_ = (focus_ + settingCount - 1) % settingCount;
        if (in.down) focus_ = (focus_ + 1) % settingCount;

        const Row focused = settingRows[static_cast<std::size_t>(focus_)];
        if (focused == Row::Address && in.confirm) {
            editingAddress_ = true;
            addressUntouched_ = true;
            addressBefore_ = address_;
        }

        const int step = in.right ? 1 : (in.left ? -1 : 0);
        if (step != 0) {
            const int presets = std::max(1, roster.presetCount);
            const int arenaCount = std::max(1, arenas.count);
            switch (focused) {
                case Row::Difficulty:
                    difficulty_ = std::clamp(difficulty_ + step, 0,
                                             std::max(0, levels.levelCount - 1));
                    break;
                case Row::HalfLength:
                    halfMinutes_ = std::clamp(halfMinutes_ + step, 1, 10);
                    break;
                case Row::HomeSquad: squad_[0] = (squad_[0] + step + presets) % presets; break;
                case Row::AwaySquad: squad_[1] = (squad_[1] + step + presets) % presets; break;
                case Row::Arena: arena_ = (arena_ + step + arenaCount) % arenaCount; break;
                case Row::Network: network_ = (network_ + step + 3) % 3; break;
                case Row::Address: {
                    // Stepping cycles the hosts found on the network; typing is
                    // still there for the address nobody broadcast.
                    if (!discovered_.empty()) {
                        const int count = static_cast<int>(discovered_.size());
                        int at = -1;
                        for (int i = 0; i < count; ++i) {
                            if (discovered_[static_cast<std::size_t>(i)].address == address_) {
                                at = i;
                                break;
                            }
                        }
                        at = (at + step + count + 1) % (count + 1) - 1;
                        // One notch past the end is "type it yourself" again.
                        if (at >= 0) {
                            address_ = discovered_[static_cast<std::size_t>(at)].address;
                        }
                    }
                    break;
                }
            }
        }
    }

    const int joined = static_cast<int>(std::count_if(
        slots_.begin(), slots_.end(), [](const SlotView& s) { return s.joined; }));

    if (in.back) {
        open_ = false;
        return Result::Quit;
    }

    // Start is deliberately its own button rather than "everyone presses confirm":
    // confirm is how you join, and overloading it means the first player starts the
    // match by trying to pick a team.
    if (in.start && !editingAddress_) {
        setup.network = static_cast<NetworkRole>(network_);
        setup.address = address_;
        // A host picked from the browse list carries its own port; a typed
        // address keeps whatever the port already was.
        for (const DiscoveredHost& host : discovered_) {
            if (host.address == address_) {
                setup.port = host.gamePort;
                break;
            }
        }
        setup.humanSlots = joined;
        for (int slot = 0; slot < kMaxHumanSlots; ++slot) {
            const SlotView& view = slots_[static_cast<std::size_t>(slot)];
            setup.slotTeams[static_cast<std::size_t>(slot)] =
                view.joined ? view.team : static_cast<TeamId>(slot % 2);
        }
        setup.aiDifficulty = difficulty_;
        setup.halfLengthTicks = static_cast<TickCount>(halfMinutes_) * 60u * 60u;
        setup.arena = arena_ < arenas.count
                          ? arenas.arenas[static_cast<std::size_t>(arena_)].id
                          : kNoContent;
        for (int team = 0; team < 2; ++team) {
            const int index = squad_[static_cast<std::size_t>(team)];
            setup.squads[static_cast<std::size_t>(team)] =
                index < roster.presetCount
                    ? roster.presets[static_cast<std::size_t>(index)].id
                    : kNoContent;
        }
        open_ = false;
        return Result::Start;
    }
    return Result::Waiting;
}

void SetupScreen::draw(const Typography& type, const World& world) const {
    const DifficultyTuning& levels = world.tuning.difficulty;
    const World::Roster& roster = world.roster;
    if (!open_) return;

    const float width = static_cast<float>(GetScreenWidth());
    const float height = static_cast<float>(GetScreenHeight());
    const float scale = height >= 1300 ? 1.4f : (height >= 760 ? 1.0f : 0.75f);

    ClearBackground(Color{9, 12, 18, 255});

    type.drawCentred(TypeFace::Display, "FOOTIE BONANZA", height * 0.06f, 78.0f * scale,
                     Color{255, 225, 140, 255});
    type.drawCentred(TypeFace::Ui, "press your confirm button to join", height * 0.19f,
                     20.0f * scale, Color{170, 185, 210, 255});

    // One card per slot, laid out across the screen. Empty cards are drawn too:
    // four outlines is how a player knows a fourth can join at all.
    const float cardWidth = width * 0.19f;
    const float cardHeight = height * 0.26f;
    const float gap = width * 0.02f;
    const float totalWidth = cardWidth * kMaxHumanSlots + gap * (kMaxHumanSlots - 1);
    const float left = (width - totalWidth) * 0.5f;
    const float top = height * 0.27f;

    for (int i = 0; i < kMaxHumanSlots; ++i) {
        const SlotView& slot = slots_[static_cast<std::size_t>(i)];
        const float x = left + static_cast<float>(i) * (cardWidth + gap);

        const Color teamColour = slot.team == 0 ? Color{225, 70, 70, 255} : Color{70, 120, 235, 255};
        const Color border = slot.joined ? teamColour : Color{60, 72, 92, 255};

        DrawRectangleRounded(Rectangle{x, top, cardWidth, cardHeight}, 0.06f, 8,
                             slot.joined ? Color{18, 22, 32, 235} : Color{13, 16, 24, 180});
        DrawRectangleRoundedLines(Rectangle{x, top, cardWidth, cardHeight}, 0.06f, 8, border);

        const float labelSize = 19.0f * scale;
        type.draw(TypeFace::UiBold, TextFormat("P%d", i + 1),
                  Vector2{x + labelSize * 0.7f, top + labelSize * 0.6f}, labelSize,
                  slot.joined ? Color{235, 240, 250, 255} : Color{90, 105, 130, 255});

        if (!slot.joined) {
            const Vector2 measured = type.measure(TypeFace::Ui, "open", labelSize);
            type.draw(TypeFace::Ui, "open",
                      Vector2{x + (cardWidth - measured.x) * 0.5f, top + cardHeight * 0.45f},
                      labelSize, Color{80, 95, 120, 255});
            continue;
        }

        // Team, big, in its colour: the thing a player is looking at from a sofa.
        const char* teamText = slot.team == 0 ? "HOME" : "AWAY";
        const Vector2 teamSize = type.measure(TypeFace::Display, teamText, 40.0f * scale);
        type.draw(TypeFace::Display, teamText,
                  Vector2{x + (cardWidth - teamSize.x) * 0.5f, top + cardHeight * 0.32f},
                  40.0f * scale, teamColour);

        const std::string device =
            slot.deviceId == kKeyboardDeviceId ? "keyboard" : slot.deviceName;
        const Vector2 deviceSize = type.measure(TypeFace::Ui, device.c_str(), labelSize * 0.8f);
        type.draw(TypeFace::Ui, device.c_str(),
                  Vector2{x + (cardWidth - deviceSize.x) * 0.5f, top + cardHeight * 0.62f},
                  labelSize * 0.8f, Color{150, 165, 190, 255});

        const char* hint = "A / D to swap team";
        const Vector2 hintSize = type.measure(TypeFace::Ui, hint, labelSize * 0.7f);
        type.draw(TypeFace::Ui, hint,
                  Vector2{x + (cardWidth - hintSize.x) * 0.5f, top + cardHeight * 0.78f},
                  labelSize * 0.7f, Color{110, 125, 150, 255});
    }

    // --- match settings ------------------------------------------------------
    const float settingsY = top + cardHeight + height * 0.06f;
    const float settingSize = 22.0f * scale;

    // The level's own name from tuning/difficulty.lua — "practice", "hard" — rather
    // than a number or the word "default". "Default" was what this said, which is
    // both uninformative and the exact string the game prints when difficulty.lua
    // fails to load: a display choice that looked identical to a real bug.
    const char* difficultyText = levels.levelCount > 0 ? levels.name(difficulty_)
                                                       : "no levels loaded";

    // Squad names come from the content ids the roster mod registered, minus the
    // mod prefix: "base-roster/reds" is how the engine refers to it and not how a
    // player should have to.
    // The name the registration meant for people, when it gave one; the id's
    // tail otherwise. "The Reds", not "reds" — a screenshot of this screen
    // showing raw ids is what added the display-name registry.
    const auto prettyName = [&world](ContentId id) -> std::string {
        if (const char* display = world.displayName(id)) return display;
        const std::string full = world.contentName(id);
        const std::size_t slash = full.find('/');
        return slash == std::string::npos ? full : full.substr(slash + 1);
    };

    const auto squadName = [&roster, &prettyName](int index) -> std::string {
        if (index >= roster.presetCount) return "default";
        return prettyName(roster.presets[static_cast<std::size_t>(index)].id);
    };

    const auto arenaName = [&](int index) -> std::string {
        if (world.arenaTable.count == 0) return "default";
        const World::ArenaDef& arena = world.arenaTable.arenas[static_cast<std::size_t>(
            std::min(index, world.arenaTable.count - 1))];
        return prettyName(arena.id);
    };

    struct SettingRow {
        std::string label;
        std::string value;
    };
    std::vector<SettingRow> rows;
    for (const Row row : this->rows(world)) {
        switch (row) {
            case Row::Difficulty: rows.push_back({"AI difficulty", difficultyText}); break;
            case Row::HalfLength:
                rows.push_back({"Half length", std::to_string(halfMinutes_) + " min"});
                break;
            case Row::HomeSquad: rows.push_back({"Home squad", squadName(squad_[0])}); break;
            case Row::AwaySquad: rows.push_back({"Away squad", squadName(squad_[1])}); break;
            case Row::Arena: rows.push_back({"Arena", arenaName(arena_)}); break;
            case Row::Network:
                rows.push_back({"Match", network_ == 0   ? "on this machine"
                                         : network_ == 1 ? "host online"
                                                         : "join online"});
                break;
            case Row::Address: {
                // The caret is the only signal that typing goes here rather than to
                // the row list, so it is not decoration. A host found on the
                // network is shown by name beside its address — a name is what a
                // person recognises; the address is what the socket needs.
                std::string shown = editingAddress_ ? address_ + "_" : address_;
                if (!editingAddress_) {
                    for (const DiscoveredHost& host : discovered_) {
                        if (host.address == address_) {
                            shown += "  (" + host.name + ")";
                            break;
                        }
                    }
                    if (!discovered_.empty()) {
                        shown += "   < " + std::to_string(discovered_.size()) +
                                 " found on this network >";
                    }
                }
                rows.push_back({"Address", shown});
                break;
            }
        }
    }

    float labelWidth = 0.0f;
    for (const SettingRow& row : rows) {
        labelWidth = std::max(labelWidth, type.measure(TypeFace::Ui, row.label.c_str(),
                                                       settingSize).x);
    }
    const float rowX = (width - (labelWidth + settingSize * 8.0f)) * 0.5f;

    for (std::size_t i = 0; i < rows.size(); ++i) {
        const bool focused = static_cast<int>(i) == focus_;
        const float y = settingsY + static_cast<float>(i) * settingSize * 1.6f;
        const Color colour = focused ? Color{255, 235, 175, 255} : Color{190, 200, 220, 255};

        type.draw(focused ? TypeFace::UiBold : TypeFace::Ui, rows[i].label.c_str(),
                  Vector2{rowX, y}, settingSize, colour);
        type.draw(focused ? TypeFace::UiBold : TypeFace::Ui, rows[i].value.c_str(),
                  Vector2{rowX + labelWidth + settingSize * 1.2f, y}, settingSize,
                  focused ? colour : Color{150, 190, 235, 255});
    }

    const int joined = static_cast<int>(std::count_if(
        slots_.begin(), slots_.end(), [](const SlotView& s) { return s.joined; }));
    const char* startHint = joined > 0 ? "START or F1 to kick off    ESC to quit"
                                       : "nobody has joined — START or F1 plays AI vs AI";
    type.drawCentred(TypeFace::Ui, startHint, height * 0.9f, 18.0f * scale,
                     Color{150, 165, 190, 255});
}

}  // namespace fb
