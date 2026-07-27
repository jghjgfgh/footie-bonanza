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
    in.left = IsKeyPressed(KEY_LEFT) || IsKeyPressed(KEY_A);
    in.right = IsKeyPressed(KEY_RIGHT) || IsKeyPressed(KEY_D);
    in.up = IsKeyPressed(KEY_UP) || IsKeyPressed(KEY_W);
    in.down = IsKeyPressed(KEY_DOWN) || IsKeyPressed(KEY_S);
    in.start = IsKeyPressed(KEY_F1);

    for (int pad = 0; pad < 8; ++pad) {
        if (!IsGamepadAvailable(pad)) continue;
        in.confirm |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_DOWN);
        in.back |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT);
        in.left |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_FACE_LEFT);
        in.right |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_FACE_RIGHT);
        in.up |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_FACE_UP);
        in.down |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_FACE_DOWN);
        in.start |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_MIDDLE_RIGHT);
    }
    return in;
}

// Which device, if any, is asking to change its own team this frame. Team choice
// has to come from the pad that owns the slot, not from whoever happens to be
// holding the keyboard — four players changing each other's teams is chaos.
bool deviceWantsTeamChange(int deviceId, int& direction) {
    if (deviceId == kKeyboardDeviceId) {
        if (IsKeyPressed(KEY_LEFT) || IsKeyPressed(KEY_A)) { direction = -1; return true; }
        if (IsKeyPressed(KEY_RIGHT) || IsKeyPressed(KEY_D)) { direction = 1; return true; }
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

void SetupScreen::open(InputDevices& devices, const DifficultyTuning& levels, int difficulty) {
    open_ = true;
    focus_ = 0;
    // Opens on the level the match would actually use, clamped the same way every
    // other read of this index is.
    difficulty_ = std::clamp(difficulty, 0, std::max(0, levels.levelCount - 1));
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

SetupScreen::Result SetupScreen::update(InputDevices& devices, const DifficultyTuning& levels,
                                        MatchSetup& setup) {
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
    // Only the keyboard drives these, and only when it is not also a player's
    // controller — otherwise picking a team would change the difficulty too.
    const bool keyboardIsPlaying =
        std::any_of(slots_.begin(), slots_.end(),
                    [](const SlotView& s) { return s.joined && s.deviceId == kKeyboardDeviceId; });

    if (!keyboardIsPlaying) {
        if (in.up) focus_ = (focus_ + 1) % 2;
        if (in.down) focus_ = (focus_ + 1) % 2;
        const int step = in.right ? 1 : (in.left ? -1 : 0);
        if (step != 0) {
            if (focus_ == 0) {
                difficulty_ = std::clamp(difficulty_ + step, 0,
                                         std::max(0, levels.levelCount - 1));
            }
            if (focus_ == 1) halfMinutes_ = std::clamp(halfMinutes_ + step, 1, 10);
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
    if (in.start) {
        setup.humanSlots = joined;
        setup.aiDifficulty = difficulty_;
        setup.halfLengthTicks = static_cast<TickCount>(halfMinutes_) * 60u * 60u;
        open_ = false;
        return Result::Start;
    }
    return Result::Waiting;
}

void SetupScreen::draw(const Typography& type, const DifficultyTuning& levels) const {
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

        const char* hint = "left / right to swap team";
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
    const std::string difficultyRow = std::string("AI difficulty      ") + difficultyText;
    const std::string lengthRow = "Half length        " + std::to_string(halfMinutes_) + " min";

    const Vector2 rowSize = type.measure(TypeFace::Ui, difficultyRow.c_str(), settingSize);
    const float rowX = (width - rowSize.x) * 0.5f;

    type.draw(focus_ == 0 ? TypeFace::UiBold : TypeFace::Ui, difficultyRow.c_str(),
              Vector2{rowX, settingsY}, settingSize,
              focus_ == 0 ? Color{255, 235, 175, 255} : Color{190, 200, 220, 255});
    type.draw(focus_ == 1 ? TypeFace::UiBold : TypeFace::Ui, lengthRow.c_str(),
              Vector2{rowX, settingsY + settingSize * 1.6f}, settingSize,
              focus_ == 1 ? Color{255, 235, 175, 255} : Color{190, 200, 220, 255});

    const int joined = static_cast<int>(std::count_if(
        slots_.begin(), slots_.end(), [](const SlotView& s) { return s.joined; }));
    const char* startHint = joined > 0 ? "START or F1 to kick off    ESC to quit"
                                       : "nobody has joined — START or F1 plays AI vs AI";
    type.drawCentred(TypeFace::Ui, startHint, height * 0.9f, 18.0f * scale,
                     Color{150, 165, 190, 255});
}

}  // namespace fb
