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

private:
    InputFrame readDevice(int deviceId) const;
    Vec2 processStick(Vec2 raw) const;

    std::vector<DeviceInfo> devices_;
    std::vector<DeviceAssignment> assignments_;
    StickSettings stick_;
};

}  // namespace fb
