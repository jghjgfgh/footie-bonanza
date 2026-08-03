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
#include "footie/render/gc_adapter.h"
#include "footie/sim/input.h"

namespace fb {

inline constexpr int kKeyboardDeviceId = -1;

// GameCube pads are numbered above the raylib gamepads they sit alongside, because
// they do not come from raylib at all: the adapter is read over USB directly (see
// gc_adapter.h) and its four ports are devices in their own right.
inline constexpr int kGcDeviceIdBase = 100;
inline constexpr bool isGcDevice(int id) { return id >= kGcDeviceIdBase; }
inline constexpr int gcPortOf(int id) { return id - kGcDeviceIdBase; }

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
// The GameCube pad's held-button mask, as a pure function of the pad and the
// bindings — split from the device plumbing so the manual's chords can be tested
// against packets built by hand, the same treatment the adapter's wire decode
// gets. The stick is not here: dead zones are tuning, and this is not.
//
// Beyond the plain table lookup this is where the Strikers manual's grammar
// lives: the L trigger is the lob modifier (a pass becomes a lob, a shot becomes
// a lob shot), the R trigger is turbo, and a C-stick flick is the deke.
struct Bindings;
std::uint32_t heldFromGcPad(const GcPadState& pad, const Bindings& bindings);


struct Bindings {
    // Bumped when the shipped defaults change meaningfully. A settings file is
    // a snapshot of the defaults it was written under plus whatever the player
    // changed, and it cannot tell those apart — so when the defaults move, a
    // file from the old era would quietly pin every player to the old layout
    // forever. The controls menu showing a layout two redesigns stale, on the
    // machine of the one person testing pads, is how this constant was learned.
    // A version mismatch on load keeps volume and sound and resets bindings to
    // the current defaults, and says so in the log.
    // v3: erases the v2 era's files wholesale. A real machine surfaced a v2
    // file carrying the ancient table's "lob shot on RT" row — however it got
    // there, honouring it verbatim produced a bug report nobody could see the
    // cause of. One more reset costs one person their custom bindings; the
    // alternative cost that same person three rounds of remote archaeology.
    static constexpr int kVersion = 3;

    std::array<int, kButtonCount> keys{};      // raylib KeyboardKey
    std::array<int, kButtonCount> pads{};      // raylib GamepadButton

    // The GameCube pad needs its own map. Its face buttons are not laid out like
    // anything else — one big A, a smaller B beside it, X and Y wrapped around them
    // — so borrowing the Xbox mapping puts shoot somewhere nobody would look for it.
    // Values are GcButton.
    std::array<int, kButtonCount> gcPads{};

    // Movement is not a Button — it is a stick, and on a keyboard four keys
    // pretending to be one. It still has to be rebindable: a Controls page that
    // covers every action except walking is a Controls page that has missed the
    // point for anyone who does not use WASD.
    enum class Move { Up, Down, Left, Right, Count };
    std::array<int, static_cast<std::size_t>(Move::Count)> moveKeys{};

    Bindings();  // the defaults

    // The version of the file load() last parsed (kVersion when none seen), so
    // the startup log can say what the FILE is — printing the build's own
    // constant there, as an early version did, tells you nothing.
    int loadedFileVersion = 0;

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

// A GameCube pad's buttons, in the order the adapter reports them. Not raylib's
// enumeration, because this pad is not one of raylib's.
enum class GcButton : int {
    None = -1,
    A = 0,
    B,
    X,
    Y,
    Z,
    L,          // the click at the bottom of the analog trigger
    R,
    Start,
    DpadUp,
    DpadDown,
    DpadLeft,
    DpadRight,
    Count,
};

// Trigger travel from a rest value: 0 at rest, 1 at full pull. Pure so the two
// facts it encodes stay tested: an Xbox trigger rests at -1 and travels to +1,
// and a device with no trigger axis at all reports a constant 0 — which a naive
// (axis+1)/2 read as a permanent half-pull. The Framework laptop's keyboard
// modules present as gamepads with exactly that shape, and every one of them
// held the lob modifier and turbo forever.
float triggerTravelFrom(float axis, float rest);

// The grammar on its own, for any pad with the parts: a lob-modifier trigger
// (the pass becomes the lob, the shot becomes the lob shot), a turbo trigger,
// and a second stick whose flick is the deke. The GameCube composer above is
// this plus the button table; a modern pad is this plus its own table, with LT
// and RT standing in for L and R and the right stick for the C stick.
std::uint32_t applyPadGrammar(std::uint32_t held, bool lobModifier, bool turbo, Vec2 flick);

// The whole of a regular pad's button reading: the binding table applied to a
// bitmask of down buttons (indexed by the windowing layer's button ids), then
// the grammar. Pure so a test can hold the sim's side of the contract — an
// action the sim receives that this function cannot produce is a routing bug,
// not a binding.
std::uint32_t heldFromPadButtons(std::uint32_t buttonsDown, const Bindings& bindings,
                                 bool lobModifier, bool turbo, Vec2 flick);

// One GameCube button, as a predicate — shared by the composer and the rebind
// screen, which needs to watch for presses on a device raylib cannot see.
bool gcButtonDown(const GcPadState& pad, GcButton button);

// Human-readable names for what a binding is currently set to, for the menu.
//
// By value, not by pointer. These used to hand back a pointer into a shared static
// buffer for letters and digits, so `keyName(w) + keyName(a) + keyName(s)` produced
// "www" — the movement row in the controls panel read "WWWW".
std::string keyName(int key);
std::string padButtonName(int button);
std::string gcButtonName(int button);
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

    // Reads the GameCube adapter, if one is plugged in. Called from refresh(),
    // which is already the once-a-second hot-plug scan, so an adapter appearing is
    // picked up the same way a USB pad is.
    const GcAdapter& gcAdapter() const { return gc_; }

    // Reads the adapter once a frame. refresh() is the once-a-second hot-plug
    // scan; this is the input path. Folding the poll into refresh had the
    // GameCube pads updating at one hertz — enumeration is expensive and polling
    // is not, and they were living on the same clock.
    void pollFrame();

    // Teaches the windowing layer about controllers it was not born knowing.
    // GLFW only reports buttons for pads whose GUID it has a mapping for; this
    // loads the community database (gamecontrollerdb.txt, searched in the given
    // directories in order) and appends $SDL_GAMECONTROLLERCONFIG last, so a
    // player's own mapping line — the same convention Dolphin and every SDL
    // game honour — wins over everything. Call once, after the window exists.
    void loadGamepadMappings(const std::vector<std::string>& searchDirectories);

    // This pad's trigger travel, measured from where that trigger rested when
    // the pad was first seen — the same first-sighting calibration the GameCube
    // adapter uses for its stick centres, and for the same reason: the hardware
    // does not agree on where "released" is. A ghost device with no trigger
    // axis rests at a constant and therefore never travels.
    float triggerTravel(int pad, int axis) const;

    // Logs every binding that differs from the shipped defaults, one line each.
    // A settings file is honoured verbatim once it is the current version — so
    // when a button misbehaves, the first question is whether the file binds
    // something nobody remembers binding, and this answers it from the log
    // alone. Silent when everything is default.
    void logBindingDivergences() const;

private:
    InputFrame readDevice(int deviceId) const;
    Vec2 processStick(Vec2 raw) const;

    GcAdapter gc_;

    struct TriggerRest {
        bool seen = false;
        float left = -1.0f;
        float right = -1.0f;
    };
    mutable std::array<TriggerRest, 8> triggerRest_{};
    double nextGcOpenAttempt_ = 0.0;

    // A press, not a hold: the adapter reports level state, so the edge has to be
    // found here or holding A would join a slot every frame.
    mutable std::array<bool, kGcPorts> gcJoinHeld_{};
    Bindings bindings_;
    std::vector<DeviceInfo> devices_;
    std::vector<DeviceAssignment> assignments_;
    StickSettings stick_;
};

}  // namespace fb
