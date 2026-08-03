#include "footie/render/menu.h"

#include <algorithm>
#include <cmath>

#include <raylib.h>

#include "footie/core/log.h"
#include "footie/sim/input.h"

namespace fb {
namespace {

// Every action a player can rebind, in the order the menu lists them. Grouped by
// what they are for rather than by the enum's order, because the enum's order is a
// bit-layout decision and this is a reading order.
constexpr Button kBindableActions[] = {
    Button::Sprint,  Button::Pass,    Button::Lob,        Button::Shoot,
    Button::LobShot, Button::Tackle,  Button::Slide,      Button::Dodge,
    Button::UseItem, Button::SwitchItem, Button::Switch, Button::CallKeeper,
};

const char* friendlyName(Button action) {
    switch (action) {
        case Button::Sprint:     return "Sprint";
        case Button::Pass:       return "Pass";
        case Button::Lob:        return "Lob pass";
        case Button::Shoot:      return "Shoot (ground)";
        case Button::LobShot:    return "Shoot (chip)";
        case Button::Tackle:     return "Heavy tackle";
        case Button::Slide:      return "Slide tackle";
        case Button::Dodge:      return "Dodge";
        case Button::UseItem:    return "Use item";
        case Button::SwitchItem: return "Next item";
        case Button::Switch:     return "Switch player";
        case Button::CallKeeper: return "Call keeper";
    }
    return "?";
}

// Navigation is read from *any* device, deliberately: whoever hit pause should be
// able to drive the menu, and in couch play that is as likely to be a pad as the
// keyboard. This is raw device input rather than the bound actions, because the
// bindings are the thing being edited — a player who has just bound Pass to Enter
// still needs Enter to work as confirm.
struct MenuInput {
    bool up = false;
    bool down = false;
    bool confirm = false;
    bool back = false;
    bool left = false;
    bool right = false;
};

MenuInput readMenuInput() {
    MenuInput in;
    in.up = IsKeyPressed(KEY_UP) || IsKeyPressed(KEY_W);
    in.down = IsKeyPressed(KEY_DOWN) || IsKeyPressed(KEY_S);
    in.left = IsKeyPressed(KEY_LEFT) || IsKeyPressed(KEY_A);
    in.right = IsKeyPressed(KEY_RIGHT) || IsKeyPressed(KEY_D);
    in.confirm = IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_SPACE);
    in.back = IsKeyPressed(KEY_ESCAPE) || IsKeyPressed(KEY_BACKSPACE);

    for (int pad = 0; pad < 8; ++pad) {
        if (!IsGamepadAvailable(pad)) continue;
        in.up |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_FACE_UP);
        in.down |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_FACE_DOWN);
        in.left |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_FACE_LEFT);
        in.right |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_FACE_RIGHT);
        in.confirm |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_DOWN);
        in.back |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT) ||
                   IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_MIDDLE_RIGHT);
    }
    return in;
}

// The stick, as discrete steps with a repeat, so holding it scrolls at a readable
// rate instead of flying to the bottom of the list in three frames.
int readStickStep(float& cooldown) {
    float axis = 0.0f;
    for (int pad = 0; pad < 8; ++pad) {
        if (!IsGamepadAvailable(pad)) continue;
        const float value = GetGamepadAxisMovement(pad, GAMEPAD_AXIS_LEFT_Y);
        if (std::abs(value) > std::abs(axis)) axis = value;
    }

    if (std::abs(axis) < 0.55f) {
        cooldown = 0.0f;
        return 0;
    }
    if (cooldown > 0.0f) {
        cooldown -= GetFrameTime();
        return 0;
    }
    cooldown = 0.18f;
    return axis > 0.0f ? 1 : -1;
}

// The first key or pad button pressed this frame, for rebinding.
int capturedKey() {
    const int key = GetKeyPressed();
    return key;
}

int capturedPadButton() {
    for (int pad = 0; pad < 8; ++pad) {
        if (!IsGamepadAvailable(pad)) continue;
        for (int button = GAMEPAD_BUTTON_LEFT_FACE_UP; button <= GAMEPAD_BUTTON_RIGHT_THUMB;
             ++button) {
            if (IsGamepadButtonPressed(pad, button)) return button;
        }
    }
    return -1;
}

}  // namespace

void PauseMenu::open() {
    open_ = true;
    page_ = Page::Root;
    focus_ = 0;
    capturing_ = -1;
}

void PauseMenu::close() {
    open_ = false;
    capturing_ = -1;
}

void PauseMenu::buildRows(const Bindings& bindings, float masterVolume, bool audioEnabled) {
    rows_.clear();

    switch (page_) {
        case Page::Root:
            rows_.push_back({"Resume", "", true});
            rows_.push_back({"Controls", "", true});
            rows_.push_back({"Settings", "", true});
            rows_.push_back({"Debug", "", true});
            rows_.push_back({"Restart match", "", true});
            rows_.push_back({"Quit", "", true});
            break;

        case Page::Controls: {
            static constexpr Bindings::Move kMoves[] = {
                Bindings::Move::Up, Bindings::Move::Down, Bindings::Move::Left,
                Bindings::Move::Right};
            static constexpr const char* kMoveLabels[] = {"Move up", "Move down", "Move left",
                                                          "Move right"};
            for (std::size_t i = 0; i < std::size(kMoves); ++i) {
                rows_.push_back(
                    {kMoveLabels[i],
                     keyName(bindings.moveKeys[static_cast<std::size_t>(kMoves[i])]), true});
            }
            for (const Button action : kBindableActions) {
                const int index = buttonIndex(action);
                rows_.push_back(
                    {friendlyName(action), keyName(bindings.keys[static_cast<std::size_t>(index)]),
                     true});
            }
            // No "Pad:" prefix: the column header says it, and repeating it on
            // eleven rows costs the width the values need.
            //
            // Sprint and the two lobs have no button of their own on the pads —
            // they are the trigger grammar — and a row reading "unbound" for an
            // action that works would send somebody rebinding something that was
            // never broken. The note only stands in while the table entry is
            // empty: a player who does bind a button sees their binding.
            const auto padValue = [&](Button action, const char* grammarNote) {
                const int bound = bindings.pads[static_cast<std::size_t>(buttonIndex(action))];
                if (bound < 0 && grammarNote != nullptr) return std::string(grammarNote);
                return padButtonName(bound);
            };
            const auto gcValue = [&](Button action, const char* grammarNote) {
                const int bound = bindings.gcPads[static_cast<std::size_t>(buttonIndex(action))];
                if (bound == static_cast<int>(GcButton::None) && grammarNote != nullptr) {
                    return std::string(grammarNote);
                }
                return gcButtonName(bound);
            };
            const auto grammarNote = [](Button action, bool gc) -> const char* {
                switch (action) {
                    case Button::Sprint:  return gc ? "R (hold)" : "RT (hold)";
                    case Button::Lob:     return gc ? "L + pass" : "LT + pass";
                    case Button::LobShot: return gc ? "L + shoot" : "LT + shoot";
                    default:              return nullptr;
                }
            };
            for (const Button action : kBindableActions) {
                rows_.push_back(
                    {friendlyName(action), padValue(action, grammarNote(action, false)), true});
            }
            // The GameCube column is always shown, adapter or no: bindings are
            // worth reading before the hardware is plugged in, and an empty
            // column that appears when a device does is a layout that jumps.
            for (const Button action : kBindableActions) {
                rows_.push_back(
                    {friendlyName(action), gcValue(action, grammarNote(action, true)), true});
            }
            rows_.push_back({"Reset to defaults", "", true});
            rows_.push_back({"Back", "", true});
            break;
        }

        case Page::Settings:
            rows_.push_back({"Sound", audioEnabled ? "on" : "off", true});
            rows_.push_back({"Volume", TextFormat("%d%%", static_cast<int>(masterVolume * 100.0f)),
                             true});
            rows_.push_back({"Back", "", true});
            break;

        case Page::Debug:
            // Dev instruments, offline only (the host enforces that; this page
            // just asks). Row order matters to the confirm handler below.
            rows_.push_back({"Give to", grantToOpponents_ ? "opponents" : "you", true});
            for (const DebugItem& item : debugItems_) {
                rows_.push_back({"Grant " + item.name, "", true});
            }
            rows_.push_back({"Clear pockets", "", true});
            rows_.push_back({"Back", "", true});
            break;
    }

    focus_ = std::clamp(focus_, 0, static_cast<int>(rows_.size()) - 1);
}

bool PauseMenu::moveFocus(int delta) {
    if (rows_.empty()) return false;
    const int count = static_cast<int>(rows_.size());
    focus_ = (focus_ + delta % count + count) % count;
    return true;
}

MenuAction PauseMenu::update(InputDevices& devices, float& masterVolume, bool& audioEnabled) {
    Bindings& bindings = devices.bindings();
    if (!open_) return MenuAction::None;

    buildRows(bindings, masterVolume, audioEnabled);

    // Edge detection for the GameCube pads, kept fresh every frame whether or
    // not a capture is running, so starting one never compares against stale
    // state and reads a held button as a press.
    const std::array<GcPadState, kGcPorts>& gcNow = devices.gcAdapter().pads();
    GcButton gcPressed = GcButton::None;
    for (int port = 0; port < kGcPorts; ++port) {
        const GcPadState& now = gcNow[static_cast<std::size_t>(port)];
        const GcPadState& before = prevGc_[static_cast<std::size_t>(port)];
        if (!now.connected) continue;
        for (int b = 0; b < static_cast<int>(GcButton::Count); ++b) {
            const auto button = static_cast<GcButton>(b);
            if (gcButtonDown(now, button) && !gcButtonDown(before, button)) {
                gcPressed = button;
                break;
            }
        }
        if (gcPressed != GcButton::None) break;
    }
    prevGc_ = gcNow;

    // Rebinding swallows everything while it waits — but Escape cancels rather
    // than binds. Escape used to be capturable, on the argument that any key
    // should be bindable; what that bought was a capture nobody could back out
    // of, in a menu where confirm on a row arms one silently. A player who
    // presses confirm meaning "select", then a button meaning "does this
    // button work?", has rebound an action without knowing. Every capture is
    // announced in the log, so if it ever happens by accident the moment is on
    // the record — the same logging that acquitted this menu when a phantom
    // lob shot was being blamed on it.
    if (capturing_ >= 0) {
        const auto announce = [&](const char* device, const std::string& value) {
            logInfo("input: '{}' {} rebound to {} in the menu",
                    actionName(static_cast<Button>(1u << capturing_)), device, value);
        };
        if (IsKeyPressed(KEY_ESCAPE)) {
            capturing_ = -1;
            return MenuAction::None;
        }
        if (capturingGc_) {
            if (gcPressed != GcButton::None) {
                bindings.gcPads[static_cast<std::size_t>(capturing_)] =
                    static_cast<int>(gcPressed);
                announce("GC", gcButtonName(static_cast<int>(gcPressed)));
                capturing_ = -1;
            }
            return MenuAction::None;
        }
        if (capturingPad_) {
            const int button = capturedPadButton();
            if (button >= 0) {
                bindings.pads[static_cast<std::size_t>(capturing_)] = button;
                announce("pad", padButtonName(button));
                capturing_ = -1;
            }
        } else {
            const int key = capturedKey();
            if (key != 0 && key != KEY_ESCAPE) {
                if (capturingMove_) {
                    bindings.moveKeys[static_cast<std::size_t>(capturing_)] = key;
                    logInfo("input: a movement key was rebound in the menu");
                } else {
                    bindings.keys[static_cast<std::size_t>(capturing_)] = key;
                    announce("key", keyName(key));
                }
                capturing_ = -1;
            }
        }
        return MenuAction::None;
    }

    const MenuInput in = readMenuInput();
    const int step = readStickStep(repeatCooldown_);

    if (in.up || step < 0) moveFocus(-1);
    if (in.down || step > 0) moveFocus(1);

    if (in.back) {
        if (page_ == Page::Root) {
            close();
            return MenuAction::Resume;
        }
        page_ = Page::Root;
        focus_ = 0;
        return MenuAction::None;
    }

    const int bindableCount = static_cast<int>(std::size(kBindableActions));
    constexpr int kMoveCount = static_cast<int>(Bindings::Move::Count);

    // Left and right adjust values in place, which is what a slider is without
    // being a slider.
    if (page_ == Page::Settings && (in.left || in.right)) {
        const float direction = in.right ? 1.0f : -1.0f;
        if (focus_ == 0 && (in.left || in.right)) audioEnabled = !audioEnabled;
        if (focus_ == 1) masterVolume = std::clamp(masterVolume + direction * 0.1f, 0.0f, 1.0f);
        return MenuAction::None;
    }

    if (!in.confirm) return MenuAction::None;

    switch (page_) {
        case Page::Root:
            switch (focus_) {
                case 0: close(); return MenuAction::Resume;
                case 1: page_ = Page::Controls; focus_ = 0; return MenuAction::None;
                case 2: page_ = Page::Settings; focus_ = 0; return MenuAction::None;
                case 3: page_ = Page::Debug; focus_ = 0; return MenuAction::None;
                case 4: close(); return MenuAction::RestartMatch;
                case 5: return MenuAction::Quit;
                default: break;
            }
            break;

        case Page::Controls:
            if (focus_ < kMoveCount) {
                capturing_ = focus_;
                capturingMove_ = true;
                capturingPad_ = false;
                capturingGc_ = false;
            } else if (focus_ < kMoveCount + bindableCount) {
                capturing_ = buttonIndex(kBindableActions[focus_ - kMoveCount]);
                capturingMove_ = false;
                capturingPad_ = false;
                capturingGc_ = false;
            } else if (focus_ < kMoveCount + bindableCount * 2) {
                capturing_ = buttonIndex(kBindableActions[focus_ - kMoveCount - bindableCount]);
                capturingMove_ = false;
                capturingPad_ = true;
                capturingGc_ = false;
            } else if (focus_ < kMoveCount + bindableCount * 3) {
                capturing_ =
                    buttonIndex(kBindableActions[focus_ - kMoveCount - bindableCount * 2]);
                capturingMove_ = false;
                capturingPad_ = false;
                capturingGc_ = true;
            } else if (focus_ == kMoveCount + bindableCount * 3) {
                bindings.resetToDefaults();
            } else {
                page_ = Page::Root;
                focus_ = 0;
            }
            break;

        case Page::Settings:
            if (focus_ == 0) audioEnabled = !audioEnabled;
            if (focus_ == 2) {
                page_ = Page::Root;
                focus_ = 0;
            }
            break;

        case Page::Debug: {
            const int itemCount = static_cast<int>(debugItems_.size());
            if (focus_ == 0) {
                grantToOpponents_ = !grantToOpponents_;
            } else if (focus_ >= 1 && focus_ <= itemCount) {
                grantId_ = debugItems_[static_cast<std::size_t>(focus_ - 1)].id;
                return MenuAction::GrantItem;
            } else if (focus_ == itemCount + 1) {
                return MenuAction::ClearPockets;
            } else if (focus_ == itemCount + 2) {
                page_ = Page::Root;
                focus_ = 0;
            }
            break;
        }
    }
    return MenuAction::None;
}

void PauseMenu::draw(const Typography& type) const {
    if (!open_) return;

    const float width = static_cast<float>(GetScreenWidth());
    const float height = static_cast<float>(GetScreenHeight());
    const float scale = height >= 1300 ? 1.4f : (height >= 760 ? 1.0f : 0.75f);

    // The match stays visible behind a scrim rather than being replaced: pausing
    // to rebind a key in the middle of a game should not make you lose your place.
    DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), Color{6, 8, 12, 205});

    const float titleSize = 62.0f * scale;
    const char* title = page_ == Page::Controls  ? "CONTROLS"
                        : page_ == Page::Settings ? "SETTINGS"
                        : page_ == Page::Debug    ? "DEBUG"
                                                  : "PAUSED";
    type.drawCentred(TypeFace::Display, title, height * 0.135f, titleSize,
                     Color{255, 225, 140, 255});

    float rowSize = 21.0f * scale;

    // Columns are sized from their widest label and widest value rather than from
    // a fraction of the screen. The first version split the width in half and
    // right-aligned each value to its half, which put the keyboard values in the
    // middle of the screen and the pad values against the right edge — two ragged
    // edges and nothing lining up with anything.
    const auto measureColumns = [&](float atSize) {
        float widestLabel = 0.0f;
        float widestValue = 0.0f;
        for (const Row& row : rows_) {
            widestLabel = std::max(widestLabel,
                                   type.measure(TypeFace::UiBold, row.label.c_str(), atSize).x);
            widestValue = std::max(widestValue,
                                   type.measure(TypeFace::UiBold, row.value.c_str(), atSize).x);
        }
        // Room for the longest thing a value can become while being rebound, so
        // the column does not jump when it says so.
        widestValue = std::max(widestValue,
                               type.measure(TypeFace::UiBold, "press any key…", atSize).x);
        return widestLabel + atSize * 2.0f + widestValue;   // label, gutter, value
    };

    float columnWidth = measureColumns(rowSize);

    // The splits are the group boundaries, not equal shares: keyboard, then the
    // pad, then the GameCube pad with the two page-level rows under it. Splitting
    // evenly put one pad binding at the bottom of the keyboard column, which is
    // the sort of thing that makes a list feel wrong without being obviously
    // broken.
    const bool grouped = page_ == Page::Controls;
    const int bindableCount = static_cast<int>(std::size(kBindableActions));
    const int keyboardRows = bindableCount + static_cast<int>(Bindings::Move::Count);
    const int columns = grouped ? 3 : 1;
    const auto columnOf = [&](int index) {
        if (!grouped) return 0;
        if (index < keyboardRows) return 0;
        if (index < keyboardRows + bindableCount) return 1;
        return 2;
    };
    const auto rowOf = [&](int index) {
        switch (columnOf(index)) {
            case 1:  return index - keyboardRows;
            case 2:  return index - keyboardRows - bindableCount;
            default: return index;
        }
    };
    const int longestColumn =
        grouped ? std::max(keyboardRows,
                           static_cast<int>(rows_.size()) - keyboardRows - bindableCount)
                : static_cast<int>(rows_.size());

    // The controls page grew from two columns to three when the GameCube column
    // arrived, and screenshots at 1024 wide showed exactly what that means
    // unchecked: the keyboard clipped off the left edge, the GameCube values off
    // the right, and the keyboard column running over the footer. So the block
    // is fitted: if it overflows the width or the height it can have, the row
    // size shrinks until it does not, and everything below is sized from the
    // result. Text measurement is not perfectly linear in point size, so the
    // fitted width is re-measured rather than scaled.
    {
        const float columnGapAt = rowSize * 3.0f;
        const float widthBudget = width * 0.94f;
        const float heightBudget = height * 0.9f - height * 0.26f - rowSize * 2.4f;
        const float blockWidthNow = columnWidth * static_cast<float>(grouped ? 3 : 1) +
                                    columnGapAt * static_cast<float>(grouped ? 2 : 0);
        const float blockHeightNow = rowSize * 1.7f * static_cast<float>(longestColumn);
        const float fit = std::min(
            {1.0f, widthBudget / std::max(1.0f, blockWidthNow),
             heightBudget / std::max(1.0f, blockHeightNow)});
        if (fit < 1.0f) {
            rowSize *= fit;
            columnWidth = measureColumns(rowSize);
        }
    }
    const float rowHeight = rowSize * 1.7f;
    const float columnGap = rowSize * 3.0f;

    const float blockWidth = columnWidth * static_cast<float>(columns) +
                             columnGap * static_cast<float>(columns - 1);
    const float blockHeight = rowHeight * static_cast<float>(longestColumn);
    const float left = (width - blockWidth) * 0.5f;
    const float top = height * 0.26f;

    // A panel behind the rows, so the list is a thing on the screen rather than
    // text floating over a football match.
    const float pad = rowSize * 1.2f;
    DrawRectangleRounded(Rectangle{left - pad, top - pad, blockWidth + pad * 2.0f,
                                   blockHeight + pad * 2.0f},
                         0.04f, 8, Color{12, 15, 22, 225});
    DrawRectangleRoundedLines(Rectangle{left - pad, top - pad, blockWidth + pad * 2.0f,
                                        blockHeight + pad * 2.0f},
                              0.04f, 8, Color{70, 85, 110, 200});

    if (grouped) {
        const float headerSize = rowSize * 0.85f;
        const float headerY = top - pad - headerSize * 1.15f;
        static constexpr const char* kHeaders[] = {"KEYBOARD", "GAMEPAD", "GAMECUBE"};
        for (int column = 0; column < 3; ++column) {
            type.draw(TypeFace::UiBold, kHeaders[column],
                      Vector2{left + static_cast<float>(column) * (columnWidth + columnGap),
                              headerY},
                      headerSize, Color{120, 145, 180, 255});
        }
    }

    for (std::size_t i = 0; i < rows_.size(); ++i) {
        const int index = static_cast<int>(i);
        const int column = columnOf(index);
        const int row = rowOf(index);

        const float x = left + static_cast<float>(column) * (columnWidth + columnGap);
        const float y = top + static_cast<float>(row) * rowHeight;
        const bool focused = index == focus_;

        if (focused) {
            DrawRectangleRounded(Rectangle{x - rowSize * 0.5f, y - rowSize * 0.2f,
                                           columnWidth + rowSize, rowHeight * 0.95f},
                                 0.3f, 6, Color{255, 210, 90, 38});
            DrawRectangleRoundedLines(Rectangle{x - rowSize * 0.5f, y - rowSize * 0.2f,
                                                columnWidth + rowSize, rowHeight * 0.95f},
                                      0.3f, 6, Color{255, 210, 90, 190});
        }

        const Color labelColour = focused ? Color{255, 235, 175, 255} : Color{208, 216, 230, 255};
        type.draw(focused ? TypeFace::UiBold : TypeFace::Ui, rows_[i].label.c_str(),
                  Vector2{x, y}, rowSize, labelColour);

        // Values share one right edge per column, which is the whole point of
        // measuring them: a binding list is read down the value column.
        const bool waiting = capturing_ >= 0 && focused;
        const char* value = waiting ? "press any key…" : rows_[i].value.c_str();
        if (value[0] == '\0') continue;

        const Vector2 measured = type.measure(waiting ? TypeFace::UiBold : TypeFace::Ui, value,
                                              rowSize);
        type.draw(waiting ? TypeFace::UiBold : TypeFace::Ui, value,
                  Vector2{x + columnWidth - measured.x, y}, rowSize,
                  waiting ? Color{255, 210, 90, 255} : Color{150, 190, 235, 255});
    }

    const char* hint = capturing_ >= 0
                           ? "waiting for a key or button"
                           : "arrows or stick to move    enter or A to choose    esc or B to go back";
    type.drawCentred(TypeFace::Ui, hint, height * 0.9f, 17.0f * scale,
                     Color{150, 165, 190, 255});
}

}  // namespace fb
