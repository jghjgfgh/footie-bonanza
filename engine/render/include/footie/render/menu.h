#pragma once

// The pause menu (DESIGN.md 5.4).
//
// Hand-rolled rather than raygui, Nuklear or Clay, for one reason that outweighs
// the rest: this is a couch game, and none of those model a focus cursor, so a
// gamepad-drivable menu means writing navigation by hand under any of them. raygui
// in particular reads the mouse directly and has no focus concept at all — driving
// it from a pad would mean synthesising mouse state to poke widgets with, which is
// worse than not using it.
//
// So the library would have saved widget rendering, which the HUD already does, and
// cost the input model, which is the hard part. Clay stays worth revisiting if
// layout ever gets past a vertical list of rows.

#include <array>
#include <functional>
#include <string>
#include <vector>

#include "footie/core/event_catalog.h"
#include "footie/render/input_devices.h"
#include "footie/render/typography.h"

namespace fb {

class World;

// What the menu wants the host to do. Returned rather than done, because the menu
// has no business knowing how to quit a game or restart a match.
enum class MenuAction {
    None,
    Resume,
    RestartMatch,
    Quit,
    // Debug page requests. The menu never touches the world itself: the host
    // applies them, and only offline — a granted bomb one peer never heard
    // about is a desync with extra steps.
    GrantItem,
    ClearPockets,
};

class PauseMenu {
public:
    // Driven every frame while paused. Returns what the player asked for.
    MenuAction update(InputDevices& devices, float& masterVolume, bool& audioEnabled);
    void draw(const Typography& type) const;

    bool isOpen() const { return open_; }
    void open();
    void close();

    // Jumps straight to the controls page. For the layout tool, which
    // screenshots the menu at many resolutions without a hand on a keyboard —
    // and harmless for anyone else who wants to land there.
    void openControls() {
        open_ = true;
        page_ = Page::Controls;
        focus_ = 0;
    }
    void openDebug() {
        open_ = true;
        page_ = Page::Debug;
        focus_ = 0;
    }

    // True while waiting for a key or button to bind, so the host knows not to
    // treat that press as anything else.
    bool isCapturing() const { return capturing_ >= 0; }

    // The debug page's catalogue: what the host's item table has registered,
    // refreshed by the host while the menu is open. Names only — the menu has
    // no reason to know what a bomb does.
    struct DebugItem {
        ContentId id = kNoContent;
        std::string name;
    };
    void setDebugItems(std::vector<DebugItem> items) { debugItems_ = std::move(items); }

    // Valid after update() returned GrantItem.
    ContentId grantItem() const { return grantId_; }
    bool grantToOpponents() const { return grantToOpponents_; }

private:
    enum class Page { Root, Controls, Settings, Debug };

    struct Row {
        std::string label;
        std::string value;   // right-aligned, empty for plain items
        bool selectable = true;
    };

    void buildRows(const Bindings& bindings, float masterVolume, bool audioEnabled);
    bool moveFocus(int delta);

    Page page_ = Page::Root;
    bool open_ = false;
    int focus_ = 0;
    std::vector<DebugItem> debugItems_;
    ContentId grantId_ = kNoContent;
    bool grantToOpponents_ = false;

    // Which action is being rebound, and for which device kind. -1 when not
    // capturing; the whole rebinding flow is these two fields.
    int capturing_ = -1;
    bool capturingPad_ = false;
    bool capturingGc_ = false;
    // Last frame's GameCube pads, for edge detection: the adapter is not a
    // raylib device, so "pressed this frame" is ours to compute.
    std::array<GcPadState, kGcPorts> prevGc_{};
    bool capturingMove_ = false;

    std::vector<Row> rows_;

    // Repeat handling for held stick or d-pad. Without it, one nudge of an
    // analogue stick scrolls the whole list.
    float repeatCooldown_ = 0.0f;
};

}  // namespace fb
