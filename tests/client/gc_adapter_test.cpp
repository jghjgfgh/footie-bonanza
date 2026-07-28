// The GameCube adapter's wire format (DESIGN.md 3.6).
//
// The USB half of this cannot be tested without the hardware plugged in, so it is
// kept as small and as obvious as possible and everything interesting lives in one
// pure function: bytes in, controller state out. That part is tested here against
// packets built by hand from the layout the adapter actually sends — four ports of
// nine bytes behind a leading 0x21.
//
// The calibration is the part most likely to be wrong in a way nobody notices: a
// GameCube stick does not rest at 128, so a decoder that assumes it does gives
// every player a permanent slight lean.

#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <vector>

#include "footie/render/gc_adapter.h"

using namespace fb;

namespace {

// Builds a payload the way the adapter does.
struct PacketBuilder {
    std::array<std::uint8_t, 37> bytes{};

    PacketBuilder() { bytes[0] = 0x21; }

    std::uint8_t* port(int index) {
        return bytes.data() + 1 + static_cast<std::size_t>(index) * 9;
    }

    void wired(int index) { port(index)[0] = 0x10; }
    void wireless(int index) { port(index)[0] = 0x20; }
    void empty(int index) { port(index)[0] = 0x00; }

    void sticks(int index, std::uint8_t x, std::uint8_t y, std::uint8_t cx = 128,
                std::uint8_t cy = 128) {
        port(index)[3] = x;
        port(index)[4] = y;
        port(index)[5] = cx;
        port(index)[6] = cy;
    }

    void triggers(int index, std::uint8_t l, std::uint8_t r) {
        port(index)[7] = l;
        port(index)[8] = r;
    }

    void buttonsLow(int index, std::uint8_t mask) { port(index)[1] = mask; }
    void buttonsHigh(int index, std::uint8_t mask) { port(index)[2] = mask; }
};

}  // namespace

TEST_CASE("a payload decodes into four ports") {
    PacketBuilder packet;
    packet.wired(0);
    packet.sticks(0, 128, 128);
    packet.empty(1);
    packet.wireless(2);
    packet.sticks(2, 128, 128);
    packet.empty(3);

    std::array<GcPadState, kGcPorts> pads{};
    GcOrigins origins;
    REQUIRE(decodeGcPayload(packet.bytes.data(), packet.bytes.size(), pads, &origins));

    CHECK(pads[0].connected);
    CHECK_FALSE(pads[0].wireless);
    CHECK_FALSE(pads[1].connected);
    CHECK(pads[2].connected);
    CHECK(pads[2].wireless);      // a WaveBird, which has no rumble motor
    CHECK_FALSE(pads[3].connected);
}

TEST_CASE("every button lands where it belongs") {
    PacketBuilder packet;
    packet.wired(0);
    packet.sticks(0, 128, 128);

    // The four face buttons and the d-pad share a byte; Start, Z and the trigger
    // clicks share the next one.
    packet.buttonsLow(0, 0x01 | 0x08 | 0x80);   // A, Y, d-pad up
    packet.buttonsHigh(0, 0x02 | 0x04);         // Z and the R click

    std::array<GcPadState, kGcPorts> pads{};
    GcOrigins origins;
    REQUIRE(decodeGcPayload(packet.bytes.data(), packet.bytes.size(), pads, &origins));

    CHECK(pads[0].a);
    CHECK(pads[0].y);
    CHECK(pads[0].dpadUp);
    CHECK(pads[0].z);
    CHECK(pads[0].r);

    CHECK_FALSE(pads[0].b);
    CHECK_FALSE(pads[0].x);
    CHECK_FALSE(pads[0].l);
    CHECK_FALSE(pads[0].start);
    CHECK_FALSE(pads[0].dpadDown);
    CHECK_FALSE(pads[0].dpadLeft);
    CHECK_FALSE(pads[0].dpadRight);
}

TEST_CASE("the stick is measured from where that particular pad rests") {
    // The case a decoder that trusts 128 gets wrong: this pad sits at 132, 121 when
    // untouched, which is entirely normal for the hardware and would otherwise read
    // as a permanent lean down and to the right.
    PacketBuilder resting;
    resting.wired(0);
    resting.sticks(0, 132, 121);

    std::array<GcPadState, kGcPorts> pads{};
    GcOrigins origins;
    REQUIRE(decodeGcPayload(resting.bytes.data(), resting.bytes.size(), pads, &origins));

    CHECK(pads[0].stickX == doctest::Approx(0.0f));
    CHECK(pads[0].stickY == doctest::Approx(0.0f));

    // Pushed fully right from that same centre.
    PacketBuilder pushed;
    pushed.wired(0);
    pushed.sticks(0, 232, 121);
    REQUIRE(decodeGcPayload(pushed.bytes.data(), pushed.bytes.size(), pads, &origins));
    CHECK(pads[0].stickX == doctest::Approx(1.0f));
    CHECK(pads[0].stickY == doctest::Approx(0.0f));

    // And fully up. Up is positive here, as it is for every other pad in the engine.
    PacketBuilder up;
    up.wired(0);
    up.sticks(0, 132, 221);
    REQUIRE(decodeGcPayload(up.bytes.data(), up.bytes.size(), pads, &origins));
    CHECK(pads[0].stickY == doctest::Approx(1.0f));
}

TEST_CASE("unplugging a controller forgets its calibration") {
    // Otherwise the next pad in that port inherits the last one's centre, and two
    // players swapping controllers mid-session both end up drifting.
    PacketBuilder first;
    first.wired(0);
    first.sticks(0, 140, 140);

    std::array<GcPadState, kGcPorts> pads{};
    GcOrigins origins;
    REQUIRE(decodeGcPayload(first.bytes.data(), first.bytes.size(), pads, &origins));
    CHECK(pads[0].stickX == doctest::Approx(0.0f));

    PacketBuilder gone;
    gone.empty(0);
    REQUIRE(decodeGcPayload(gone.bytes.data(), gone.bytes.size(), pads, &origins));
    CHECK_FALSE(pads[0].connected);

    PacketBuilder replacement;
    replacement.wired(0);
    replacement.sticks(0, 120, 126);
    REQUIRE(decodeGcPayload(replacement.bytes.data(), replacement.bytes.size(), pads, &origins));
    CHECK(pads[0].stickX == doctest::Approx(0.0f));
    CHECK(pads[0].stickY == doctest::Approx(0.0f));
}

TEST_CASE("the triggers are analog, and start from their own resting value") {
    PacketBuilder resting;
    resting.wired(0);
    resting.sticks(0, 128, 128);
    resting.triggers(0, 20, 8);   // neither trigger is touched, and neither reads zero

    std::array<GcPadState, kGcPorts> pads{};
    GcOrigins origins;
    REQUIRE(decodeGcPayload(resting.bytes.data(), resting.bytes.size(), pads, &origins));
    CHECK(pads[0].triggerL == doctest::Approx(0.0f));
    CHECK(pads[0].triggerR == doctest::Approx(0.0f));

    PacketBuilder half;
    half.wired(0);
    half.sticks(0, 128, 128);
    half.triggers(0, 95, 8);
    REQUIRE(decodeGcPayload(half.bytes.data(), half.bytes.size(), pads, &origins));
    CHECK(pads[0].triggerL == doctest::Approx(0.5f));
    CHECK(pads[0].triggerR == doctest::Approx(0.0f));

    PacketBuilder full;
    full.wired(0);
    full.sticks(0, 128, 128);
    full.triggers(0, 255, 255);
    REQUIRE(decodeGcPayload(full.bytes.data(), full.bytes.size(), pads, &origins));
    CHECK(pads[0].triggerL == doctest::Approx(1.0f));
    CHECK(pads[0].triggerR == doctest::Approx(1.0f));
}

TEST_CASE("anything that is not an adapter packet is refused") {
    std::array<GcPadState, kGcPorts> pads{};
    GcOrigins origins;

    // Short, which is what a partially-read transfer looks like.
    PacketBuilder packet;
    packet.wired(0);
    CHECK_FALSE(decodeGcPayload(packet.bytes.data(), 20, pads, &origins));

    // Right length, wrong leading byte — what arrives when something else has the
    // interface and we are reading somebody's else's protocol.
    PacketBuilder wrong;
    wrong.bytes[0] = 0x11;
    CHECK_FALSE(decodeGcPayload(wrong.bytes.data(), wrong.bytes.size(), pads, &origins));

    CHECK_FALSE(decodeGcPayload(nullptr, 37, pads, &origins));
}

TEST_CASE("decoding without calibration reads the hardware raw") {
    // The path a calibration screen would use: no origin subtraction, so the value
    // shown is the one the pad is actually sending.
    PacketBuilder packet;
    packet.wired(0);
    packet.sticks(0, 228, 128);

    std::array<GcPadState, kGcPorts> pads{};
    REQUIRE(decodeGcPayload(packet.bytes.data(), packet.bytes.size(), pads, nullptr));
    CHECK(pads[0].stickX == doctest::Approx(1.0f));
    CHECK(pads[0].stickY == doctest::Approx(0.0f));
}
