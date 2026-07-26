#include <doctest/doctest.h>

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

TEST_CASE("a buffered press expires rather than firing arbitrarily late") {
    InputBuffer buffer;

    InputFrame press;
    press.held = bit(Button::Dodge);
    press.deriveEdges(0);
    buffer.update(press);

    for (int i = 0; i < static_cast<int>(InputBuffer::kBufferTicks) * 3; ++i) {
        buffer.update(InputFrame{});
    }

    CHECK_FALSE(buffer.hasBufferedPress(Button::Dodge));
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
