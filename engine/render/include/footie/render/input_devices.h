#pragma once

// Device input layer (DESIGN.md 3.6).
//
// Enumerates every connected gamepad plus the keyboard as uniform devices,
// applies dead zones and response curves, and produces the device-agnostic
// InputFrame the simulation consumes. Nothing below this file knows what a
// gamepad is.
//
// Phase 1 hardcodes the binding tables below. They are laid out as data so that
// Phase 2's tuning loader can read them from tuning/input.lua without
// restructuring anything (DESIGN.md 3.6: bindings are data-driven and
// hot-reloadable).

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "footie/core/event_catalog.h"  // TeamId
#include "footie/sim/input.h"

namespace fb {

inline constexpr int kKeyboardDeviceId = -1;

struct DeviceInfo {
    int id = kKeyboardDeviceId;  // raylib gamepad index, or kKeyboardDeviceId
    std::string name;
    bool connected = false;
};

struct StickSettings {
    float deadZone = 0.18f;      // ignore drift below this magnitude
    float saturation = 0.95f;    // treat this magnitude and above as full deflection
    float responseExponent = 1.6f;  // >1 gives finer control near centre
};

// Maps a device to a human player slot. Produced by the press-to-join flow;
// persists for the session and is restored by device name on reconnect.
struct DeviceAssignment {
    int deviceId = kKeyboardDeviceId;
    int humanSlot = kNoHumanSlot;
    TeamId team = 0;
};

// The bindings, as data rather than a constant table, because they are about to
// become something a player edits. One entry per button per device kind; the
// defaults are the tables the game shipped with.
struct Bindings {
    std::array<int, kButtonCount> keys{};      // raylib KeyboardKey
    std::array<int, kButtonCount> pads{};      // raylib GamepadButton

    // Movement is not a Button — it is a stick, and on a keyboard four keys
    // pretending to be one. It still has to be rebindable: a Controls page that
    // covers every action except walking is a Controls page that has missed the
    // point for anyone who does not use WASD.
    enum class Move { Up, Down, Left, Right, Count };
    std::array<int, static_cast<std::size_t>(Move::Count)> moveKeys{};

    Bindings();  // the defaults

    void resetToDefaults() { *this = Bindings{}; }

    // Reading and writing the settings file. Text, one setting per line, because a
    // player who has bound something unreachable needs to be able to fix it in an
    // editor without launching the game.
    //
    // Volume and sound ride along rather than living in a second file: from a
    // player's side there is one lot of settings, and two files is two things to
    // lose.
    bool save(const std::string& path, float masterVolume, bool audioEnabled) const;
    bool load(const std::string& path, float& masterVolume, bool& audioEnabled);
};

// Human-readable names for what a binding is currently set to, for the menu.
//
// By value, not by pointer. These used to hand back a pointer into a shared static
// buffer for letters and digits, so `keyName(w) + keyName(a) + keyName(s)` produced
// "www" — the movement row in the controls panel read "WWWW".
std::string keyName(int key);
std::string padButtonName(int button);
const char* actionName(Button button);
const char* moveName(Bindings::Move direction);

class InputDevices {
public:
    void refresh();

    const std::vector<DeviceInfo>& devices() const { return devices_; }

    // Press-to-join: returns the id of a device pressing its confirm button and
    // not already assigned, or a sentinel when nobody is joining this frame.
    int pollForJoin() const;

    bool assign(int deviceId, int humanSlot, TeamId team);
    void unassign(int humanSlot);
    const std::vector<DeviceAssignment>& assignments() const { return assignments_; }
    bool isAssigned(int deviceId) const;

    // Reads every assigned device and writes each one's processed intent into
    // `out` at its human slot. Slots with no device get a neutral frame.
    void poll(std::array<InputFrame, kMaxHumanSlots>& out) const;

    // True when a device that was assigned has vanished; the host pauses and
    // shows a reconnect prompt rather than dropping the player mid-match.
    bool hasDisconnectedAssignment() const;

    StickSettings& stickSettings() { return stick_; }

    Bindings& bindings() { return bindings_; }
    const Bindings& bindings() const { return bindings_; }

private:
    InputFrame readDevice(int deviceId) const;
    Vec2 processStick(Vec2 raw) const;

    Bindings bindings_;
    std::vector<DeviceInfo> devices_;
    std::vector<DeviceAssignment> assignments_;
    StickSettings stick_;
};

}  // namespace fb
