// The GameCube layout, as the Strikers manual writes it (controls.png, manual
// page 8).
//
// The mapping is not a table, it is a grammar: most buttons mean two things
// depending on possession (the sim sorts that out), L is a modifier that turns
// the pass into a lob and the shot into a lob shot, R is turbo, and a C-stick
// flick is the deke. heldFromGcPad is that grammar as a pure function, tested
// here against pads built by hand — the same treatment the adapter's wire
// decode gets, and for the same reason: this is the part that would be wrong
// quietly.

#include <bit>

#include <doctest/doctest.h>

#include "footie/render/input_devices.h"

using namespace fb;

namespace {

GcPadState pad() { return GcPadState{}; }

bool has(std::uint32_t held, Button button) { return (held & bit(button)) != 0u; }

}  // namespace

TEST_CASE("the face buttons carry both of their meanings") {
    const Bindings bindings;

    // A is the pass — and, off the ball, the character switch. Which applies is
    // the sim's decision; the pad reports both.
    GcPadState a = pad();
    a.a = true;
    const std::uint32_t heldA = heldFromGcPad(a, bindings);
    CHECK(has(heldA, Button::Pass));
    CHECK(has(heldA, Button::Switch));
    CHECK_FALSE(has(heldA, Button::Shoot));

    // B is the shot and the slide tackle.
    GcPadState b = pad();
    b.b = true;
    const std::uint32_t heldB = heldFromGcPad(b, bindings);
    CHECK(has(heldB, Button::Shoot));
    CHECK(has(heldB, Button::Slide));
    CHECK_FALSE(has(heldB, Button::Pass));

    // Y is the deke and the big hit.
    GcPadState y = pad();
    y.y = true;
    const std::uint32_t heldY = heldFromGcPad(y, bindings);
    CHECK(has(heldY, Button::Dodge));
    CHECK(has(heldY, Button::Tackle));

    // X uses the power-up, Z switches to the next one.
    GcPadState x = pad();
    x.x = true;
    CHECK(has(heldFromGcPad(x, bindings), Button::UseItem));
    GcPadState z = pad();
    z.z = true;
    CHECK(has(heldFromGcPad(z, bindings), Button::SwitchItem));
}

TEST_CASE("L is the lob modifier: L+A lob pass, L+B lob shot") {
    const Bindings bindings;

    GcPadState la = pad();
    la.a = true;
    la.triggerL = 0.6f;
    const std::uint32_t heldLA = heldFromGcPad(la, bindings);
    CHECK(has(heldLA, Button::Lob));
    CHECK_FALSE(has(heldLA, Button::Pass));

    GcPadState lb = pad();
    lb.b = true;
    lb.triggerL = 0.6f;
    const std::uint32_t heldLB = heldFromGcPad(lb, bindings);
    CHECK(has(heldLB, Button::LobShot));
    CHECK_FALSE(has(heldLB, Button::Shoot));
    // The slide is B's off-ball meaning and off the ball a lob is nothing, so
    // the modifier leaves it alone: a defender resting a finger on L still
    // slides.
    CHECK(has(heldLB, Button::Slide));

    // The click at the bottom of the trigger is the same modifier as the
    // squeeze — a chord should not depend on how hard it was held.
    GcPadState click = pad();
    click.a = true;
    click.l = true;
    CHECK(has(heldFromGcPad(click, bindings), Button::Lob));

    // And without L, no lob from anywhere.
    GcPadState plain = pad();
    plain.a = true;
    plain.b = true;
    const std::uint32_t heldPlain = heldFromGcPad(plain, bindings);
    CHECK_FALSE(has(heldPlain, Button::Lob));
    CHECK_FALSE(has(heldPlain, Button::LobShot));
}

TEST_CASE("R is turbo and the C stick is the deke") {
    const Bindings bindings;

    GcPadState r = pad();
    r.triggerR = 0.6f;
    CHECK(has(heldFromGcPad(r, bindings), Button::Sprint));
    GcPadState rClick = pad();
    rClick.r = true;
    CHECK(has(heldFromGcPad(rClick, bindings), Button::Sprint));

    GcPadState flick = pad();
    flick.cStickX = 0.8f;
    CHECK(has(heldFromGcPad(flick, bindings), Button::Dodge));

    // Inside the flick threshold the C stick is nothing at all: a resting stick
    // that dodged would be a pad defect promoted to a game mechanic.
    GcPadState resting = pad();
    resting.cStickX = 0.3f;
    resting.cStickY = 0.3f;
    CHECK_FALSE(has(heldFromGcPad(resting, bindings), Button::Dodge));

    // A quiet pad reports nothing whatsoever.
    CHECK(heldFromGcPad(pad(), bindings) == 0u);
}

TEST_CASE("the grammar stands alone, for pads that are not GameCubes") {
    // The modern-pad path is its own button table plus exactly this function,
    // with LT and RT standing in for L and R and the right stick for the C
    // stick. What is worth pinning is that the transformation is the same one
    // regardless of which pad's trigger asked for it.
    const std::uint32_t passing = bit(Button::Pass) | bit(Button::Switch);
    const std::uint32_t lobbed = applyPadGrammar(passing, true, false, Vec2{});
    CHECK((lobbed & bit(Button::Lob)) != 0u);
    CHECK((lobbed & bit(Button::Pass)) == 0u);
    // The off-ball meaning sharing the button rides through untouched.
    CHECK((lobbed & bit(Button::Switch)) != 0u);

    const std::uint32_t shooting = bit(Button::Shoot) | bit(Button::Slide);
    const std::uint32_t chipped = applyPadGrammar(shooting, true, false, Vec2{});
    CHECK((chipped & bit(Button::LobShot)) != 0u);
    CHECK((chipped & bit(Button::Shoot)) == 0u);
    CHECK((chipped & bit(Button::Slide)) != 0u);

    CHECK((applyPadGrammar(0, false, true, Vec2{}) & bit(Button::Sprint)) != 0u);
    CHECK((applyPadGrammar(0, false, false, Vec2{0.0f, 0.9f}) & bit(Button::Dodge)) != 0u);
    CHECK(applyPadGrammar(0, false, false, Vec2{0.3f, 0.3f}) == 0u);
}

TEST_CASE("trigger travel is measured from where the trigger rests") {
    // An Xbox trigger rests at -1 and travels to +1.
    CHECK(triggerTravelFrom(-1.0f, -1.0f) == doctest::Approx(0.0f));
    CHECK(triggerTravelFrom(0.0f, -1.0f) == doctest::Approx(0.5f));
    CHECK(triggerTravelFrom(1.0f, -1.0f) == doctest::Approx(1.0f));

    // A device with no trigger axis reports a constant 0. Read naively as
    // (axis+1)/2 that is a permanent half-pull — the Framework laptop's
    // keyboard modules present as exactly this kind of ghost gamepad, and
    // every one of them held the lob modifier and turbo forever.
    CHECK(triggerTravelFrom(0.0f, 0.0f) == doctest::Approx(0.0f));

    // A "trigger" whose whole range is a sliver is no trigger at all.
    CHECK(triggerTravelFrom(0.99f, 0.98f) == doctest::Approx(0.0f));
}

// The full pad path in one pure function: binding table, then grammar. These
// assert with == rather than a bit check on purpose — the regression they
// guard against was an extra action injected alongside the right one. RT held
// read as [sprint, lob-shot] for a week because a leftover from the old
// RT-shoots layout added the lob shot after the grammar, where no test looked.
TEST_CASE("RT alone sprints, and does nothing else") {
    const fb::Bindings defaults;
    // 12 is the windowing layer's synthesized right-trigger button, down
    // whenever the axis is pulled deep — the exact state from the player log.
    const std::uint32_t held =
        fb::heldFromPadButtons(1u << 12, defaults, false, true, fb::Vec2{});
    CHECK(held == fb::bit(fb::Button::Sprint));
}

TEST_CASE("the pad table routes the shared letters, exactly") {
    const fb::Bindings defaults;

    // A (button 7): the pass and the switch, context decided by the sim.
    CHECK(fb::heldFromPadButtons(1u << 7, defaults, false, false, fb::Vec2{}) ==
          (fb::bit(fb::Button::Pass) | fb::bit(fb::Button::Switch)));

    // LT + B (button 6): the shot becomes the lob shot; the slide, an off-ball
    // meaning on the same letter, is left for the sim to keep or drop.
    CHECK(fb::heldFromPadButtons(1u << 6, defaults, true, false, fb::Vec2{}) ==
          (fb::bit(fb::Button::LobShot) | fb::bit(fb::Button::Slide)));

    // Nothing down, no modifiers: nothing held.
    CHECK(fb::heldFromPadButtons(0, defaults, false, false, fb::Vec2{}) == 0u);
}

TEST_CASE("a rebound action follows its new button through the pad path") {
    fb::Bindings bindings;
    const auto useItem = static_cast<std::size_t>(std::countr_zero(
        static_cast<std::uint32_t>(fb::bit(fb::Button::UseItem))));
    bindings.pads[useItem] = 3;   // wherever the player put it
    CHECK(fb::heldFromPadButtons(1u << 3, bindings, false, false, fb::Vec2{}) ==
          fb::bit(fb::Button::UseItem));
}
