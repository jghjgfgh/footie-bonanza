#include <doctest/doctest.h>

#include <initializer_list>

#include "footie/sim/input.h"

using namespace fb;

TEST_CASE("edges are derived from the previous tick's held mask") {
    InputFrame frame;
    frame.held = bit(Button::Shoot);
    frame.deriveEdges(0);

    CHECK(frame.wasPressed(Button::Shoot));
    CHECK_FALSE(frame.wasReleased(Button::Shoot));

    InputFrame next;
    next.held = bit(Button::Shoot);
    next.deriveEdges(frame.held);
    CHECK_FALSE(next.wasPressed(Button::Shoot));  // held, not newly pressed
    CHECK(next.isHeld(Button::Shoot));

    InputFrame release;
    release.held = 0;
    release.deriveEdges(next.held);
    CHECK(release.wasReleased(Button::Shoot));
    CHECK_FALSE(release.isHeld(Button::Shoot));
}

TEST_CASE("independent buttons do not interfere") {
    InputFrame frame;
    frame.held = bit(Button::Sprint) | bit(Button::Pass);
    frame.deriveEdges(bit(Button::Sprint));

    CHECK(frame.isHeld(Button::Sprint));
    CHECK(frame.isHeld(Button::Pass));
    CHECK(frame.wasPressed(Button::Pass));
    CHECK_FALSE(frame.wasPressed(Button::Sprint));
    CHECK_FALSE(frame.wasPressed(Button::Tackle));
}

TEST_CASE("a press is buffered so it survives a locked state") {
    // The player mashes pass during recovery; it must fire on the first legal
    // tick rather than being swallowed (DESIGN.md 4.2).
    InputBuffer buffer;

    InputFrame press;
    press.held = bit(Button::Pass);
    press.deriveEdges(0);
    buffer.update(press);

    CHECK(buffer.hasBufferedPress(Button::Pass));

    // Several ticks of nothing, still inside the window.
    InputFrame idle;
    idle.deriveEdges(press.held);
    buffer.update(idle);
    buffer.update(InputFrame{});

    CHECK(buffer.hasBufferedPress(Button::Pass));
}

TEST_CASE("consuming a buffered press prevents it firing twice") {
    InputBuffer buffer;

    InputFrame press;
    press.held = bit(Button::Tackle);
    press.deriveEdges(0);
    buffer.update(press);

    REQUIRE(buffer.hasBufferedPress(Button::Tackle));
    buffer.consume(Button::Tackle);
    CHECK_FALSE(buffer.hasBufferedPress(Button::Tackle));
}

TEST_CASE("a buffered press expires exactly at the window edge") {
    // The precise boundary matters: this window is a large part of how
    // responsive the game feels, and a press that lingers longer than
    // advertised produces actions the player did not ask for.
    InputBuffer buffer;

    InputFrame press;
    press.held = bit(Button::Dodge);
    press.deriveEdges(0);
    buffer.update(press);
    REQUIRE(buffer.hasBufferedPress(Button::Dodge));  // age 0, the press tick

    // Ages 1..kBufferTicks-1 are still inside the window, so the press remains
    // actionable for kBufferTicks ticks in total.
    for (int age = 1; age < static_cast<int>(InputBuffer::kBufferTicks); ++age) {
        buffer.update(InputFrame{});
        CAPTURE(age);
        REQUIRE(buffer.hasBufferedPress(Button::Dodge));
    }

    buffer.update(InputFrame{});  // age reaches kBufferTicks
    CHECK_FALSE(buffer.hasBufferedPress(Button::Dodge));
}

TEST_CASE("a fresh buffer holds no phantom presses") {
    InputBuffer buffer;
    for (const Button b : {Button::Pass, Button::Shoot, Button::Tackle, Button::Dodge,
                           Button::Sprint, Button::Lob, Button::UseItem, Button::Switch,
                           Button::CallKeeper, Button::LobShot}) {
        CHECK_FALSE(buffer.hasBufferedPress(b));
    }
}

TEST_CASE("stick maps onto the fixed camera's screen axes") {
    // Regression: the camera sat on -Z looking toward +Z, which put world +X on
    // screen-LEFT, so pressing D moved the character left. The camera now looks
    // along -Z and this mapping encodes that. If either side flips without the
    // other, left/right inverts for the player.
    const Vec3 right = stickToWorld(Vec2{1.0f, 0.0f});
    CHECK(right.x > 0.0f);                       // +x is screen-right
    CHECK(right.z == doctest::Approx(0.0f));

    const Vec3 left = stickToWorld(Vec2{-1.0f, 0.0f});
    CHECK(left.x < 0.0f);

    const Vec3 away = stickToWorld(Vec2{0.0f, 1.0f});
    CHECK(away.z < 0.0f);                        // pushing up goes away from camera
    CHECK(away.x == doctest::Approx(0.0f));

    const Vec3 toward = stickToWorld(Vec2{0.0f, -1.0f});
    CHECK(toward.z > 0.0f);
}

TEST_CASE("stick mapping preserves magnitude") {
    // A diagonal must not be faster than a cardinal.
    CHECK(length(stickToWorld(Vec2{1.0f, 0.0f})) == doctest::Approx(1.0f));
    CHECK(length(stickToWorld(Vec2{0.0f, 1.0f})) == doctest::Approx(1.0f));
    const Vec2 diagonal = normalized(Vec2{1.0f, 1.0f});
    CHECK(length(stickToWorld(diagonal)) == doctest::Approx(1.0f));
}

TEST_CASE("buttons are indexed distinctly") {
    // buttonIndex drives per-button storage; a collision would make two actions
    // share a buffer slot.
    constexpr Button all[] = {Button::Sprint, Button::Pass, Button::Lob,
                              Button::Shoot, Button::Tackle, Button::Dodge,
                              Button::UseItem, Button::Switch, Button::CallKeeper,
                              Button::LobShot, Button::Slide, Button::SwitchItem};
    static_assert(std::size(all) == static_cast<std::size_t>(kButtonCount),
                  "every button needs an index, or its buffer slot defaults to "
                  "'pressed this tick'");
    for (int i = 0; i < kButtonCount; ++i) {
        CHECK(buttonIndex(all[i]) == i);
    }
}

TEST_CASE("re-pressing refreshes the window") {
    InputBuffer buffer;

    InputFrame press;
    press.held = bit(Button::Pass);
    press.deriveEdges(0);
    buffer.update(press);

    for (int i = 0; i < 4; ++i) buffer.update(InputFrame{});
    REQUIRE(buffer.hasBufferedPress(Button::Pass));

    buffer.update(press);  // pressed again
    for (int i = 0; i < 4; ++i) buffer.update(InputFrame{});
    CHECK(buffer.hasBufferedPress(Button::Pass));
}

TEST_CASE("clear wipes buffered intent") {
    InputBuffer buffer;

    InputFrame press;
    press.held = bit(Button::Shoot);
    press.deriveEdges(0);
    buffer.update(press);
    REQUIRE(buffer.hasBufferedPress(Button::Shoot));

    buffer.clear();
    CHECK_FALSE(buffer.hasBufferedPress(Button::Shoot));
}
