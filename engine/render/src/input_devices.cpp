#include "footie/render/input_devices.h"

#include <algorithm>
#include <fstream>
#include <sstream>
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

// The modern-pad layout matches the GameCube's by LETTER, not by position:
// A passes, B shoots, X uses the item, Y dekes — the same letters the manual
// taught, on whatever button carries that letter here. The first version
// mapped by physical position (Xbox X where the GameCube's B sits), and the
// first person to hold both pads called it garbage, which is the correct name
// for a layout that makes B mean two different things on two controllers.
// PlayStation pads have no letters to disagree with, so they follow the Xbox
// positions those letters live on. The context-shared buttons work exactly as
// on the GameCube — two entries, one button, the sim keeps whichever applies.
//
// CallKeeper sits on LB, not Start: Start is the pause button in the app, and
// one press doing both was a latent double-booking.
constexpr GamepadBinding kGamepadBindings[] = {
    {Button::Pass,       GAMEPAD_BUTTON_RIGHT_FACE_DOWN},   // A / Cross — and the switch
    {Button::Switch,     GAMEPAD_BUTTON_RIGHT_FACE_DOWN},
    {Button::Shoot,      GAMEPAD_BUTTON_RIGHT_FACE_RIGHT},  // B / Circle — and the slide
    {Button::Slide,      GAMEPAD_BUTTON_RIGHT_FACE_RIGHT},
    {Button::Dodge,      GAMEPAD_BUTTON_RIGHT_FACE_UP},     // Y / Triangle — deke, big hit
    {Button::Tackle,     GAMEPAD_BUTTON_RIGHT_FACE_UP},
    {Button::UseItem,    GAMEPAD_BUTTON_RIGHT_FACE_LEFT},   // X / Square
    {Button::SwitchItem, GAMEPAD_BUTTON_RIGHT_TRIGGER_1},   // RB, where the GC's Z sits
    {Button::CallKeeper, GAMEPAD_BUTTON_LEFT_TRIGGER_1},    // LB
    // Lob, LobShot and Sprint have no rows: LT is the lob modifier, RT is
    // turbo — applyPadGrammar, same as the GameCube's L and R.
};

// The GameCube layout, transcribed from the Super Mario Strikers manual (page 8)
// rather than guessed. An earlier version of this table put the shot on A "because
// that is what Strikers used it for" — the manual says otherwise: A passes, B
// shoots, and most buttons mean two things depending on whether you have the ball.
// The sim already decides by context (a tackle refuses to fire while carrying, a
// shot means nothing without the ball), so a button meaning two actions is two
// entries naming the same button, and the sim keeps whichever applies.
//
// The chords are not in this table because they are grammar, not bindings: the L
// trigger turns the pass into a lob and the shot into a lob shot, R is turbo, and
// a C-stick flick is the deke. That lives in heldFromGcPad, keyed to the actions
// rather than the physical buttons, so it survives rebinding.
struct GcBinding {
    Button action;
    GcButton button;
};

constexpr GcBinding kGcBindings[] = {
    {Button::Pass,       GcButton::A},       // and, off the ball, the switch
    {Button::Switch,     GcButton::A},
    {Button::Shoot,      GcButton::B},       // and, off the ball, the slide tackle
    {Button::Slide,      GcButton::B},
    {Button::Dodge,      GcButton::Y},       // the deke; off the ball, the big hit
    {Button::Tackle,     GcButton::Y},
    {Button::UseItem,    GcButton::X},
    {Button::SwitchItem, GcButton::Z},
    {Button::CallKeeper, GcButton::DpadUp},
    // Start is the pause button and is deliberately not an action. Lob, LobShot
    // and Sprint have no rows: they are the L and R chords in heldFromGcPad.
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
    {Button::SwitchItem, KEY_T},   // beside E: choose with T, commit with E
    {Button::Switch,     KEY_Q},
    {Button::CallKeeper, KEY_R},
};

constexpr int kNoJoin = -1000;

}  // namespace

Bindings::Bindings() {
    keys.fill(0);
    pads.fill(-1);
    for (const KeyBinding& binding : kKeyBindings) keys[buttonIndex(binding.action)] = binding.key;
    for (const GamepadBinding& binding : kGamepadBindings) {
        pads[buttonIndex(binding.action)] = binding.button;
    }
    gcPads.fill(static_cast<int>(GcButton::None));
    for (const GcBinding& binding : kGcBindings) {
        gcPads[buttonIndex(binding.action)] = static_cast<int>(binding.button);
    }

    moveKeys[static_cast<std::size_t>(Move::Up)] = KEY_W;
    moveKeys[static_cast<std::size_t>(Move::Down)] = KEY_S;
    moveKeys[static_cast<std::size_t>(Move::Left)] = KEY_A;
    moveKeys[static_cast<std::size_t>(Move::Right)] = KEY_D;
}

std::string gcButtonName(int button) {
    switch (static_cast<GcButton>(button)) {
        case GcButton::A:          return "A";
        case GcButton::B:          return "B";
        case GcButton::X:          return "X";
        case GcButton::Y:          return "Y";
        case GcButton::Z:          return "Z";
        case GcButton::L:          return "L click";
        case GcButton::R:          return "R click";
        case GcButton::Start:      return "Start";
        case GcButton::DpadUp:     return "D-pad up";
        case GcButton::DpadDown:   return "D-pad down";
        case GcButton::DpadLeft:   return "D-pad left";
        case GcButton::DpadRight:  return "D-pad right";
        case GcButton::None:
        case GcButton::Count:      break;
    }
    return "unbound";
}

const char* moveName(Bindings::Move direction) {
    switch (direction) {
        case Bindings::Move::Up:    return "move_up";
        case Bindings::Move::Down:  return "move_down";
        case Bindings::Move::Left:  return "move_left";
        case Bindings::Move::Right: return "move_right";
        case Bindings::Move::Count: break;
    }
    return "?";
}

bool Bindings::save(const std::string& path, float masterVolume, bool audioEnabled) const {
    std::ofstream file(path, std::ios::trunc);
    if (!file) return false;

    file << "# Footie Bonanza settings.\n";
    file << "# key <action> <raylib key code>, pad <action> <raylib gamepad button>,\n";
    file << "# gc <action> <GameCube button: A B X Y Z L R Start, then the d-pad>\n";
    file << "set volume " << masterVolume << "\n";
    file << "set sound " << (audioEnabled ? 1 : 0) << "\n";
    file << "set bindings_version " << kVersion << "\n";
    for (int i = 0; i < kButtonCount; ++i) {
        const auto action = static_cast<Button>(1u << i);
        file << "key " << actionName(action) << " " << keys[static_cast<std::size_t>(i)] << "\n";
        file << "pad " << actionName(action) << " " << pads[static_cast<std::size_t>(i)] << "\n";
        file << "gc " << actionName(action) << " " << gcPads[static_cast<std::size_t>(i)] << "\n";
    }
    for (int i = 0; i < static_cast<int>(Move::Count); ++i) {
        file << "key " << moveName(static_cast<Move>(i)) << " "
             << moveKeys[static_cast<std::size_t>(i)] << "\n";
    }
    return true;
}

bool Bindings::load(const std::string& path, float& masterVolume, bool& audioEnabled) {
    std::ifstream file(path);
    if (!file) return false;

    // Line at a time, not token at a time. Streaming tokens straight out of the
    // file died on the first comment — "# Footie Bonanza settings." parses as
    // kind="#", name="Footie", and then a failed float — which put the stream into
    // a fail state and ended the loop before a single binding was read. The file
    // this function writes starts with two comments, so nothing a player configured
    // ever came back.
    std::string line;
    int fileVersion = 1;   // the unversioned era wrote no line and shipped as v1
    loadedFileVersion = 1;
    while (std::getline(file, line)) {
        if (line.empty() || line[0] == '#') continue;

        std::istringstream parts(line);
        std::string kind;
        std::string name;
        float value = 0.0f;
        if (!(parts >> kind >> name >> value)) continue;

        if (kind == "set") {
            if (name == "volume") masterVolume = std::clamp(value, 0.0f, 1.0f);
            if (name == "sound") audioEnabled = value != 0.0f;
            if (name == "bindings_version") {
                fileVersion = static_cast<int>(value);
                loadedFileVersion = fileVersion;
            }
            continue;
        }
        for (int i = 0; i < kButtonCount; ++i) {
            if (name != actionName(static_cast<Button>(1u << i))) continue;
            const int code = static_cast<int>(value);
            if (kind == "key") keys[static_cast<std::size_t>(i)] = code;
            if (kind == "pad") pads[static_cast<std::size_t>(i)] = code;
            if (kind == "gc") gcPads[static_cast<std::size_t>(i)] = code;
        }
        for (int i = 0; i < static_cast<int>(Move::Count) && kind == "key"; ++i) {
            if (name != moveName(static_cast<Move>(i))) continue;
            moveKeys[static_cast<std::size_t>(i)] = static_cast<int>(value);
        }
    }

    // A file from an older defaults era: what it stored is indistinguishable
    // from a player's choices, and most of it is just the old defaults echoed
    // back — which would pin the old layout forever. Volume and sound survive;
    // the bindings go back to current defaults, and the next save writes the
    // new version so this runs once.
    if (fileVersion != kVersion) {
        logInfo("input: settings file is bindings v{} and this build is v{} — "
                "bindings reset to the new defaults (volume and sound kept)",
                fileVersion, kVersion);
        const float keepVolume = masterVolume;
        const bool keepAudio = audioEnabled;
        resetToDefaults();
        masterVolume = keepVolume;
        audioEnabled = keepAudio;
        loadedFileVersion = fileVersion;
        save(path, masterVolume, audioEnabled);
    }
    return true;
}

bool gcButtonDown(const GcPadState& pad, GcButton button) {
    switch (button) {
        case GcButton::A:         return pad.a;
        case GcButton::B:         return pad.b;
        case GcButton::X:         return pad.x;
        case GcButton::Y:         return pad.y;
        case GcButton::Z:         return pad.z;
        case GcButton::L:         return pad.l;
        case GcButton::R:         return pad.r;
        case GcButton::Start:     return pad.start;
        case GcButton::DpadUp:    return pad.dpadUp;
        case GcButton::DpadDown:  return pad.dpadDown;
        case GcButton::DpadLeft:  return pad.dpadLeft;
        case GcButton::DpadRight: return pad.dpadRight;
        case GcButton::None:
        case GcButton::Count:     break;
    }
    return false;
}

std::uint32_t applyPadGrammar(std::uint32_t held, bool lobModifier, bool turbo, Vec2 flick) {
    if (turbo) held |= bit(Button::Sprint);

    // The lob modifier turns the pass into the lob pass and the shot into the
    // lob shot. Keyed to the actions rather than to any physical button, so a
    // rebound pass still lobs under the modifier. The slide and the switch
    // riding the same physical buttons are left alone — they are off-ball
    // meanings, and off the ball a lob is nothing anyway.
    if (lobModifier) {
        if ((held & bit(Button::Pass)) != 0u) {
            held &= ~bit(Button::Pass);
            held |= bit(Button::Lob);
        }
        if ((held & bit(Button::Shoot)) != 0u) {
            held &= ~bit(Button::Shoot);
            held |= bit(Button::LobShot);
        }
    }

    // A flick of the second stick is the deke. The flick is the trigger, not
    // the direction: the dodge bursts the way the movement stick is pointing,
    // which is where the player is already going.
    if (flick.x * flick.x + flick.y * flick.y > 0.6f * 0.6f) {
        held |= bit(Button::Dodge);
    }
    return held;
}

std::uint32_t heldFromPadButtons(std::uint32_t buttonsDown, const Bindings& bindings,
                                 bool lobModifier, bool turbo, Vec2 flick) {
    std::uint32_t held = 0;
    for (int i = 0; i < kButtonCount; ++i) {
        const int button = bindings.pads[static_cast<std::size_t>(i)];
        if (button >= 0 && button < 32 && (buttonsDown & (1u << button)) != 0u) {
            held |= 1u << i;
        }
    }
    return applyPadGrammar(held, lobModifier, turbo, flick);
}

void InputDevices::pollFrame() {
    if (gc_.isOpen()) gc_.poll();

    // First sighting of a pad records where its triggers rest; losing the pad
    // forgets them, so a replacement in the same slot calibrates afresh.
    for (int pad = 0; pad < 8; ++pad) {
        TriggerRest& rest = triggerRest_[static_cast<std::size_t>(pad)];
        if (!IsGamepadAvailable(pad)) {
            rest.seen = false;
            continue;
        }
        if (!rest.seen) {
            rest.seen = true;
            rest.left = GetGamepadAxisMovement(pad, GAMEPAD_AXIS_LEFT_TRIGGER);
            rest.right = GetGamepadAxisMovement(pad, GAMEPAD_AXIS_RIGHT_TRIGGER);
        }
    }
}

float InputDevices::triggerTravel(int pad, int axis) const {
    if (pad < 0 || pad >= 8) return 0.0f;
    const TriggerRest& rest = triggerRest_[static_cast<std::size_t>(pad)];
    const float restValue = axis == GAMEPAD_AXIS_LEFT_TRIGGER ? rest.left : rest.right;
    return triggerTravelFrom(GetGamepadAxisMovement(pad, axis), rest.seen ? restValue : -1.0f);
}

float triggerTravelFrom(float axis, float rest) {
    const float range = 1.0f - rest;
    if (range < 0.05f) return 0.0f;   // a "trigger" with no travel is no trigger
    return std::clamp((axis - rest) / range, 0.0f, 1.0f);
}

void InputDevices::logBindingDivergences() const {
    const Bindings defaults;
    for (int i = 0; i < kButtonCount; ++i) {
        const auto action = static_cast<Button>(1u << i);
        const auto index = static_cast<std::size_t>(i);
        if (bindings_.keys[index] != defaults.keys[index]) {
            logInfo("input: '{}' key bound to {} (default {})", actionName(action),
                    keyName(bindings_.keys[index]), keyName(defaults.keys[index]));
        }
        if (bindings_.pads[index] != defaults.pads[index]) {
            logInfo("input: '{}' pad bound to {} (default {})", actionName(action),
                    padButtonName(bindings_.pads[index]), padButtonName(defaults.pads[index]));
        }
        if (bindings_.gcPads[index] != defaults.gcPads[index]) {
            logInfo("input: '{}' GC bound to {} (default {})", actionName(action),
                    gcButtonName(bindings_.gcPads[index]), gcButtonName(defaults.gcPads[index]));
        }
    }
}

void InputDevices::loadGamepadMappings(const std::vector<std::string>& searchDirectories) {
    std::string mappings;
    std::string foundAt;
    for (const std::string& directory : searchDirectories) {
        std::ifstream file(directory + "/gamecontrollerdb.txt");
        if (!file) continue;
        std::stringstream contents;
        contents << file.rdbuf();
        mappings = contents.str();
        foundAt = directory;
        break;
    }

    // The player's own mapping goes last, so it wins: the same convention every
    // SDL game and Dolphin honour, which matters because it is exactly the
    // player whose pad needed a custom line who knows this variable exists.
    if (const char* custom = std::getenv("SDL_GAMECONTROLLERCONFIG")) {
        mappings += "\n";
        mappings += custom;
    }

    if (mappings.empty()) {
        logInfo("input: no gamecontrollerdb.txt found — pads unknown to the "
                "windowing layer will have dead buttons");
        return;
    }

    if (SetGamepadMappings(mappings.c_str()) != 0) {
        const auto entries = static_cast<int>(std::count(mappings.begin(), mappings.end(), ','));
        logInfo("input: gamepad mappings loaded{}{}",
                foundAt.empty() ? " from SDL_GAMECONTROLLERCONFIG" : " from ",
                foundAt.empty() ? "" : foundAt);
        (void)entries;
    } else {
        logWarn("input: the windowing layer rejected the gamepad mappings");
    }
}

std::uint32_t heldFromGcPad(const GcPadState& pad, const Bindings& bindings) {
    std::uint32_t held = 0;
    for (int i = 0; i < kButtonCount; ++i) {
        const int button = bindings.gcPads[static_cast<std::size_t>(i)];
        if (button < 0 || button >= static_cast<int>(GcButton::Count)) continue;
        if (gcButtonDown(pad, static_cast<GcButton>(button))) held |= 1u << i;
    }
    // The click at the bottom of a trigger counts the same as the squeeze — a
    // chord should not depend on how hard it was held.
    return applyPadGrammar(held, pad.triggerL > 0.35f || pad.l, pad.triggerR > 0.35f || pad.r,
                           Vec2{pad.cStickX, pad.cStickY});
}

const char* actionName(Button button) {
    switch (button) {
        case Button::Sprint:     return "sprint";
        case Button::Pass:       return "pass";
        case Button::Lob:        return "lob";
        case Button::Shoot:      return "shoot";
        case Button::LobShot:    return "lob_shot";
        case Button::Tackle:     return "heavy_tackle";
        case Button::Slide:      return "slide_tackle";
        case Button::Dodge:      return "dodge";
        case Button::UseItem:    return "use_item";
        case Button::SwitchItem: return "switch_item";
        case Button::Switch:     return "switch_player";
        case Button::CallKeeper: return "call_keeper";
    }
    return "?";
}

std::string keyName(int key) {
    // Only the keys a player is likely to bind. Anything else shows its code,
    // which is ugly but honest and still tells them something changed.
    switch (key) {
        case KEY_SPACE: return "Space";
        case KEY_LEFT_SHIFT: return "L Shift";
        case KEY_RIGHT_SHIFT: return "R Shift";
        case KEY_LEFT_CONTROL: return "L Ctrl";
        case KEY_RIGHT_CONTROL: return "R Ctrl";
        case KEY_LEFT_ALT: return "L Alt";
        case KEY_ENTER: return "Enter";
        case KEY_TAB: return "Tab";
        case KEY_BACKSPACE: return "Backspace";
        case KEY_LEFT: return "Left";
        case KEY_RIGHT: return "Right";
        case KEY_UP: return "Up";
        case KEY_DOWN: return "Down";
        case KEY_SEMICOLON: return ";";
        case KEY_COMMA: return ",";
        case KEY_PERIOD: return ".";
        case KEY_SLASH: return "/";
        case 0: return "unbound";
        default: break;
    }
    if ((key >= KEY_A && key <= KEY_Z) || (key >= KEY_ZERO && key <= KEY_NINE)) {
        return std::string(1, static_cast<char>(key));
    }
    return "key " + std::to_string(key);
}

std::string padButtonName(int button) {
    switch (button) {
        case GAMEPAD_BUTTON_RIGHT_FACE_DOWN:  return "A / Cross";
        case GAMEPAD_BUTTON_RIGHT_FACE_RIGHT: return "B / Circle";
        case GAMEPAD_BUTTON_RIGHT_FACE_LEFT:  return "X / Square";
        case GAMEPAD_BUTTON_RIGHT_FACE_UP:    return "Y / Triangle";
        case GAMEPAD_BUTTON_LEFT_FACE_UP:     return "D-pad up";
        case GAMEPAD_BUTTON_LEFT_FACE_DOWN:   return "D-pad down";
        case GAMEPAD_BUTTON_LEFT_FACE_LEFT:   return "D-pad left";
        case GAMEPAD_BUTTON_LEFT_FACE_RIGHT:  return "D-pad right";
        case GAMEPAD_BUTTON_LEFT_TRIGGER_1:   return "LB";
        case GAMEPAD_BUTTON_LEFT_TRIGGER_2:   return "LT";
        case GAMEPAD_BUTTON_RIGHT_TRIGGER_1:  return "RB";
        case GAMEPAD_BUTTON_RIGHT_TRIGGER_2:  return "RT";
        case GAMEPAD_BUTTON_MIDDLE_LEFT:      return "Select";
        case GAMEPAD_BUTTON_MIDDLE_RIGHT:     return "Start";
        case GAMEPAD_BUTTON_LEFT_THUMB:       return "L3";
        case GAMEPAD_BUTTON_RIGHT_THUMB:      return "R3";
        default: break;
    }
    return "unbound";
}

void InputDevices::refresh() {
    devices_.clear();

    devices_.push_back(DeviceInfo{kKeyboardDeviceId, "Keyboard", true});

    // The GameCube adapter, if there is one. Retried on a timer rather than every
    // scan: when nobody owns one — which is most people — each attempt is a USB
    // enumeration that finds nothing, and doing that on a loop for the whole match
    // is a cost paid by everybody for a device almost nobody has plugged in.
    // Say what the windowing layer can see whenever that changes. A pad that
    // is in evdev but absent here has no GLFW mapping for its GUID — the fix is
    // gamecontrollerdb.txt beside the game, not a different cable.
    {
        std::string padsNow;
        for (int pad = 0; pad < 8; ++pad) {
            if (!IsGamepadAvailable(pad)) continue;
            const char* name = GetGamepadName(pad);
            padsNow += padsNow.empty() ? "" : ", ";
            padsNow += name != nullptr ? name : "?";
        }
        static std::string padsBefore = "\x01";   // never matches first time
        if (padsNow != padsBefore) {
            padsBefore = padsNow;
            logInfo("input: gamepads visible: {}",
                    padsNow.empty() ? "none (a pad in evdev but not here is "
                                      "missing a mapping — see gamecontrollerdb.txt "
                                      "in the README)"
                                    : padsNow);
        }
    }

    const double now = GetTime();
    if (!gc_.isOpen() && now >= nextGcOpenAttempt_) {
        nextGcOpenAttempt_ = now + 5.0;
        static bool saidWhyNot = false;
        if (!gc_.open() && !saidWhyNot) {
            saidWhyNot = true;
            logInfo("input: {}", gc_.status());
        }
    }
    if (gc_.isOpen()) {
        for (int port = 0; port < kGcPorts; ++port) {
            if (!gc_.pads()[static_cast<std::size_t>(port)].connected) continue;
            devices_.push_back(DeviceInfo{kGcDeviceIdBase + port,
                                          "GameCube pad " + std::to_string(port + 1), true});
        }
    }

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
        } else if (isGcDevice(device.id)) {
            // A, the big one, same as every other pad's confirm. Edge-detected here
            // rather than by the adapter, which reports level state only.
            const int port = gcPortOf(device.id);
            if (port < 0 || port >= kGcPorts) continue;
            const bool downNow = gc_.pads()[static_cast<std::size_t>(port)].a;
            const bool wasDown = gcJoinHeld_[static_cast<std::size_t>(port)];
            gcJoinHeld_[static_cast<std::size_t>(port)] = downNow;
            if (downNow && !wasDown) return device.id;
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
        // The bound keys, plus the arrows always: the arrows are the fallback that
        // gets a player moving again after binding movement somewhere they cannot
        // reach, which on a page full of rebindable rows is a thing that happens.
        const auto held = [&](Bindings::Move direction) {
            const int key = bindings_.moveKeys[static_cast<std::size_t>(direction)];
            return key != 0 && IsKeyDown(key);
        };
        if (held(Bindings::Move::Left) || IsKeyDown(KEY_LEFT))   raw.x -= 1.0f;
        if (held(Bindings::Move::Right) || IsKeyDown(KEY_RIGHT)) raw.x += 1.0f;
        if (held(Bindings::Move::Up) || IsKeyDown(KEY_UP))       raw.y += 1.0f;
        if (held(Bindings::Move::Down) || IsKeyDown(KEY_DOWN))   raw.y -= 1.0f;
        // Digital input is already clean; normalising keeps diagonals from
        // being 1.41x faster than cardinals.
        frame.move = normalized(raw);

        // The live bindings, not the shipped table: these are editable now.
        for (int i = 0; i < kButtonCount; ++i) {
            const int key = bindings_.keys[static_cast<std::size_t>(i)];
            if (key != 0 && IsKeyDown(key)) frame.held |= 1u << i;
        }
        return frame;
    }

    if (isGcDevice(deviceId)) {
        const int port = gcPortOf(deviceId);
        if (port < 0 || port >= kGcPorts) return frame;
        const GcPadState& pad = gc_.pads()[static_cast<std::size_t>(port)];

        // Through the same dead zone and curve as every other stick: the adapter
        // layer hands over a plain [-1, 1] with the pad's own centre already
        // removed, and how that becomes movement is a tuning decision that should
        // not depend on which controller is in your hands.
        frame.move = processStick(Vec2{pad.stickX, pad.stickY});
        frame.held = heldFromGcPad(pad, bindings_);
        return frame;
    }

    const Vec2 raw{GetGamepadAxisMovement(deviceId, GAMEPAD_AXIS_LEFT_X),
                   -GetGamepadAxisMovement(deviceId, GAMEPAD_AXIS_LEFT_Y)};
    frame.move = processStick(raw);

    // Everything a pad holds is decided in heldFromPadButtons, which is pure
    // and tested; what remains here is sensor reading only. Keep it that way:
    // the last action injected directly at this layer — a lob shot on the RT
    // axis, left over from the layout where RT was the shot rather than the
    // turbo — sat invisible to both the tests and the input-debug line, and
    // took a week of player logs to corner.
    std::uint32_t buttonsDown = 0;
    for (int button = GAMEPAD_BUTTON_LEFT_FACE_UP; button <= GAMEPAD_BUTTON_RIGHT_THUMB;
         ++button) {
        if (IsGamepadButtonDown(deviceId, button)) buttonsDown |= 1u << button;
    }

    // LT and RT stand in for the GameCube's L and R, the right stick for the C
    // stick. The triggers are read as axes at the same 0.35 of travel the
    // GameCube trigger uses: the axis rests at -1 and reaches +1, and the
    // windowing layer's own synthesized trigger "button" fires past half
    // travel — too deep a pull for a modifier held while passing. The button
    // is kept as a fallback for mappings without trigger axes.
    frame.held = heldFromPadButtons(
        buttonsDown, bindings_,
        triggerTravel(deviceId, GAMEPAD_AXIS_LEFT_TRIGGER) > 0.35f ||
            IsGamepadButtonDown(deviceId, GAMEPAD_BUTTON_LEFT_TRIGGER_2),
        triggerTravel(deviceId, GAMEPAD_AXIS_RIGHT_TRIGGER) > 0.35f ||
            IsGamepadButtonDown(deviceId, GAMEPAD_BUTTON_RIGHT_TRIGGER_2),
        Vec2{GetGamepadAxisMovement(deviceId, GAMEPAD_AXIS_RIGHT_X),
             -GetGamepadAxisMovement(deviceId, GAMEPAD_AXIS_RIGHT_Y)});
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
