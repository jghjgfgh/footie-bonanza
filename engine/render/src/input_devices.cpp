#include "footie/render/input_devices.h"

#include <algorithm>
#include <cmath>

#include <raylib.h>

#include "footie/core/log.h"

namespace fb {
namespace {

// Phase 1 binding tables. Deliberately plain data: Phase 2's tuning loader
// replaces the initialisers with values read from tuning/input.lua.
struct GamepadBinding {
    Button action;
    GamepadButton button;
};

constexpr GamepadBinding kGamepadBindings[] = {
    {Button::Sprint,     GAMEPAD_BUTTON_RIGHT_TRIGGER_1},   // RB
    {Button::LobShot,    GAMEPAD_BUTTON_RIGHT_TRIGGER_2},   // RT — lofted shot
    {Button::Pass,       GAMEPAD_BUTTON_RIGHT_FACE_LEFT},   // X / Square
    {Button::Lob,        GAMEPAD_BUTTON_RIGHT_FACE_UP},     // Y / Triangle
    {Button::Shoot,      GAMEPAD_BUTTON_RIGHT_FACE_DOWN},   // A / Cross
    {Button::Tackle,     GAMEPAD_BUTTON_RIGHT_FACE_RIGHT},  // B / Circle — heavy
    {Button::Slide,      GAMEPAD_BUTTON_LEFT_FACE_UP},      // d-pad up — light slide
    {Button::Dodge,      GAMEPAD_BUTTON_LEFT_TRIGGER_1},
    {Button::UseItem,    GAMEPAD_BUTTON_LEFT_FACE_DOWN},
    {Button::Switch,     GAMEPAD_BUTTON_LEFT_TRIGGER_2},
    {Button::CallKeeper, GAMEPAD_BUTTON_MIDDLE_RIGHT},
};

struct KeyBinding {
    Button action;
    KeyboardKey key;
};

constexpr KeyBinding kKeyBindings[] = {
    {Button::Sprint,     KEY_LEFT_SHIFT},
    {Button::Pass,       KEY_J},
    {Button::Lob,        KEY_K},
    {Button::Shoot,      KEY_SPACE},
    {Button::LobShot,    KEY_I},
    {Button::Tackle,     KEY_L},       // heavy challenge
    {Button::Slide,      KEY_O},       // light slide
    {Button::Dodge,      KEY_LEFT_CONTROL},
    {Button::UseItem,    KEY_E},
    {Button::Switch,     KEY_Q},
    {Button::CallKeeper, KEY_R},
};

constexpr int kNoJoin = -1000;

}  // namespace

void InputDevices::refresh() {
    devices_.clear();

    devices_.push_back(DeviceInfo{kKeyboardDeviceId, "Keyboard", true});

    // raylib exposes a fixed number of gamepad slots; walk them all so hot-plug
    // is picked up without any platform-specific device notification.
    for (int i = 0; i < 8; ++i) {
        if (!IsGamepadAvailable(i)) continue;
        const char* name = GetGamepadName(i);
        devices_.push_back(DeviceInfo{i, name ? name : "Gamepad", true});
    }

    // Mark assignments whose device went away; the host pauses on this rather
    // than silently handing the character to the AI mid-play.
    for (auto& assignment : assignments_) {
        const bool present = std::any_of(devices_.begin(), devices_.end(),
                                         [&](const DeviceInfo& d) { return d.id == assignment.deviceId; });
        if (!present) {
            logWarn("input device {} for slot {} disconnected", assignment.deviceId, assignment.humanSlot);
        }
    }
}

bool InputDevices::isAssigned(int deviceId) const {
    return std::any_of(assignments_.begin(), assignments_.end(),
                       [&](const DeviceAssignment& a) { return a.deviceId == deviceId; });
}

int InputDevices::pollForJoin() const {
    for (const DeviceInfo& device : devices_) {
        if (isAssigned(device.id)) continue;
        if (device.id == kKeyboardDeviceId) {
            if (IsKeyPressed(KEY_ENTER)) return device.id;
        } else if (IsGamepadButtonPressed(device.id, GAMEPAD_BUTTON_RIGHT_FACE_DOWN)) {
            return device.id;
        }
    }
    return kNoJoin;
}

bool InputDevices::assign(int deviceId, int humanSlot, TeamId team) {
    if (humanSlot < 0 || humanSlot >= kMaxHumanSlots) return false;
    if (isAssigned(deviceId)) return false;

    unassign(humanSlot);
    assignments_.push_back(DeviceAssignment{deviceId, humanSlot, team});
    logInfo("device {} assigned to human slot {} (team {})", deviceId, humanSlot, team);
    return true;
}

void InputDevices::unassign(int humanSlot) {
    std::erase_if(assignments_,
                  [&](const DeviceAssignment& a) { return a.humanSlot == humanSlot; });
}

bool InputDevices::hasDisconnectedAssignment() const {
    return std::any_of(assignments_.begin(), assignments_.end(), [&](const DeviceAssignment& a) {
        return std::none_of(devices_.begin(), devices_.end(),
                            [&](const DeviceInfo& d) { return d.id == a.deviceId; });
    });
}

Vec2 InputDevices::processStick(Vec2 raw) const {
    const float magnitude = length(raw);
    if (magnitude <= stick_.deadZone) return Vec2{};

    // Radial dead zone rescaled to the full range, so the stick does not jump
    // to a large value the instant it leaves the dead zone.
    const float normalisedMag =
        std::min(1.0f, (magnitude - stick_.deadZone) / (stick_.saturation - stick_.deadZone));
    const float curved = std::pow(normalisedMag, stick_.responseExponent);
    return normalized(raw) * curved;
}

InputFrame InputDevices::readDevice(int deviceId) const {
    InputFrame frame;

    if (deviceId == kKeyboardDeviceId) {
        Vec2 raw{};
        if (IsKeyDown(KEY_A) || IsKeyDown(KEY_LEFT))  raw.x -= 1.0f;
        if (IsKeyDown(KEY_D) || IsKeyDown(KEY_RIGHT)) raw.x += 1.0f;
        if (IsKeyDown(KEY_W) || IsKeyDown(KEY_UP))    raw.y += 1.0f;
        if (IsKeyDown(KEY_S) || IsKeyDown(KEY_DOWN))  raw.y -= 1.0f;
        // Digital input is already clean; normalising keeps diagonals from
        // being 1.41x faster than cardinals.
        frame.move = normalized(raw);

        for (const KeyBinding& binding : kKeyBindings) {
            if (IsKeyDown(binding.key)) frame.held |= bit(binding.action);
        }
        return frame;
    }

    const Vec2 raw{GetGamepadAxisMovement(deviceId, GAMEPAD_AXIS_LEFT_X),
                   -GetGamepadAxisMovement(deviceId, GAMEPAD_AXIS_LEFT_Y)};
    frame.move = processStick(raw);

    for (const GamepadBinding& binding : kGamepadBindings) {
        if (IsGamepadButtonDown(deviceId, binding.button)) frame.held |= bit(binding.action);
    }

    // Pads that report the right trigger only as an axis still need to reach the
    // lofted shot. Sprint is RB, deliberately not the trigger, so the two cannot
    // fire together.
    if (GetGamepadAxisMovement(deviceId, GAMEPAD_AXIS_RIGHT_TRIGGER) > 0.5f) {
        frame.held |= bit(Button::LobShot);
    }
    return frame;
}

void InputDevices::poll(std::array<InputFrame, kMaxHumanSlots>& out) const {
    // Edge detection happens against the caller's previous frame, so held/press
    // semantics survive a device disconnecting and reconnecting.
    std::array<InputFrame, kMaxHumanSlots> previous = out;
    out = {};

    for (const DeviceAssignment& assignment : assignments_) {
        if (assignment.humanSlot < 0 || assignment.humanSlot >= kMaxHumanSlots) continue;
        const auto slot = static_cast<std::size_t>(assignment.humanSlot);

        InputFrame frame = readDevice(assignment.deviceId);
        frame.deriveEdges(previous[slot].held);
        out[slot] = frame;
    }
}

}  // namespace fb
