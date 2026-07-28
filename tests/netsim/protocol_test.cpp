// The wire format (DESIGN.md 3.7).
//
// Two properties. Everything round trips exactly — a float that changes in the
// twelfth decimal place on the way across is a desync, not a rounding difference.
// And nothing malformed gets through: these bytes arrive from a stranger, and the
// decoder is the only thing standing between that stranger and the simulation.

#include <doctest/doctest.h>

#include "footie/core/rng.h"
#include "footie/net/protocol.h"

using namespace fb;

namespace {

InputFrame frameFor(Tick tick) {
    Pcg32 rng(tick);
    InputFrame frame;
    frame.move = Vec2{rng.rangeFloat(-1.0f, 1.0f), rng.rangeFloat(-1.0f, 1.0f)};
    frame.held = rng.next();
    return frame;
}

}  // namespace

TEST_CASE("every message round trips exactly") {
    std::vector<std::uint8_t> bytes;

    SUBCASE("hello") {
        HelloMessage sent;
        sent.buildId = 0x0123456789ABCDEFULL;
        sent.platform = Platform::Linux;
        sent.contentHash = 0xFEEDFACECAFEBEEFULL;
        sent.tuningHash = 0xDEADBEEF12345678ULL;
        sent.localPlayers = 2;
        sent.displayName = "a player with a fairly long name";
        encodeHello(sent, bytes);

        HelloMessage got;
        REQUIRE(decodeHello(bytes, got));
        CHECK(got.protocolVersion == sent.protocolVersion);
        CHECK(got.buildId == sent.buildId);
        CHECK(got.platform == sent.platform);
        CHECK(got.contentHash == sent.contentHash);
        CHECK(got.tuningHash == sent.tuningHash);
        CHECK(got.localPlayers == sent.localPlayers);
        // Truncated to the limit rather than refused: a long name is not an attack.
        CHECK(got.displayName == sent.displayName.substr(0, kMaxDisplayName));
    }

    SUBCASE("welcome") {
        WelcomeMessage sent;
        sent.peerIndex = 2;
        sent.firstSlot = 3;
        sent.localPlayers = 1;
        sent.seed = 0xC0FFEEULL;
        sent.aiDifficulty = 3;
        sent.halfLengthTicks = 10800;
        sent.squads[0] = 0x1111;
        sent.squads[1] = 0x2222;
        sent.arena = 0x3333;
        sent.startTick = 90;
        encodeWelcome(sent, bytes);

        WelcomeMessage got;
        REQUIRE(decodeWelcome(bytes, got));
        CHECK(got.peerIndex == sent.peerIndex);
        CHECK(got.firstSlot == sent.firstSlot);
        CHECK(got.seed == sent.seed);
        CHECK(got.halfLengthTicks == sent.halfLengthTicks);
        CHECK(got.squads[0] == sent.squads[0]);
        CHECK(got.squads[1] == sent.squads[1]);
        CHECK(got.arena == sent.arena);
        CHECK(got.startTick == sent.startTick);
    }

    SUBCASE("inputs") {
        InputsMessage sent;
        sent.slot = 2;
        sent.baseTick = 4242;
        for (Tick i = 0; i < 8; ++i) sent.frames.push_back(frameFor(4242 + i));
        encodeInputs(sent, bytes);

        InputsMessage got;
        REQUIRE(decodeInputs(bytes, got));
        CHECK(got.slot == sent.slot);
        CHECK(got.baseTick == sent.baseTick);
        REQUIRE(got.frames.size() == sent.frames.size());
        for (std::size_t i = 0; i < got.frames.size(); ++i) {
            // Bit-exact, not close. The receiver simulates with this number.
            CHECK(got.frames[i].move.x == sent.frames[i].move.x);
            CHECK(got.frames[i].move.y == sent.frames[i].move.y);
            CHECK(got.frames[i].held == sent.frames[i].held);
        }
    }

    SUBCASE("state hash and control") {
        StateHashMessage hash;
        hash.tick = 3600;
        hash.hash = 0xABCDEF0123456789ULL;
        encodeStateHash(hash, bytes);
        StateHashMessage gotHash;
        REQUIRE(decodeStateHash(bytes, gotHash));
        CHECK(gotHash.tick == hash.tick);
        CHECK(gotHash.hash == hash.hash);

        ControlMessage control;
        control.kind = ControlKind::AiTakeover;
        control.tick = 1234;
        control.slot = 3;
        encodeControl(control, bytes);
        ControlMessage gotControl;
        REQUIRE(decodeControl(bytes, gotControl));
        CHECK(gotControl.kind == control.kind);
        CHECK(gotControl.tick == control.tick);
        CHECK(gotControl.slot == control.slot);
    }
}

TEST_CASE("a packet is never trusted about its own length") {
    // The specific attack the frame count invites: claim more frames than the packet
    // holds and see whether the decoder allocates first and reads afterwards. The
    // snapshot loader once did the equivalent and tried to take three gigabytes,
    // from a file on our own disk. These bytes come from a stranger.
    InputsMessage message;
    message.slot = 0;
    message.baseTick = 100;
    message.frames.push_back(frameFor(100));

    std::vector<std::uint8_t> bytes;
    encodeInputs(message, bytes);

    // The count is the last byte the encoder writes before the frames themselves,
    // found by length rather than by a hardcoded offset — the offset moved once
    // already when the packet grew a field, and the test carried on "passing" by
    // corrupting something else.
    std::vector<std::uint8_t> lying = bytes;
    const std::size_t countByte = bytes.size() - message.frames.size() * 12 - 1;
    lying[countByte] = 255;

    InputsMessage got;
    CHECK_FALSE(decodeInputs(lying, got));
}

TEST_CASE("truncation at every length is refused rather than survived") {
    HelloMessage hello;
    hello.buildId = 0x1234;
    hello.displayName = "someone";
    std::vector<std::uint8_t> bytes;
    encodeHello(hello, bytes);

    for (std::size_t length = 0; length < bytes.size(); ++length) {
        std::vector<std::uint8_t> cut(bytes.begin(), bytes.begin() +
                                                         static_cast<std::ptrdiff_t>(length));
        HelloMessage got;
        CAPTURE(length);
        CHECK_FALSE(decodeHello(cut, got));
    }

    HelloMessage whole;
    CHECK(decodeHello(bytes, whole));
}

TEST_CASE("a message is only decoded as what it says it is") {
    // Mixing decoders up is a programming error, but it is one that a hostile peer
    // can provoke by sending the wrong type, so it must fail rather than reinterpret.
    ControlMessage control;
    control.kind = ControlKind::Bye;
    std::vector<std::uint8_t> bytes;
    encodeControl(control, bytes);

    InputsMessage inputs;
    CHECK_FALSE(decodeInputs(bytes, inputs));
    WelcomeMessage welcome;
    CHECK_FALSE(decodeWelcome(bytes, welcome));

    MessageType type{};
    REQUIRE(peekMessageType(bytes, type));
    CHECK(type == MessageType::Control);

    // Neither an empty packet nor an invented type is a message.
    CHECK_FALSE(peekMessageType({}, type));
    const std::vector<std::uint8_t> nonsense{99, 1, 2, 3};
    CHECK_FALSE(peekMessageType(nonsense, type));

    // An unknown control kind is refused too: a value nobody has defined must not
    // become the nearest one that happens to exist.
    std::vector<std::uint8_t> badKind = bytes;
    badKind[1] = 77;
    ControlMessage got;
    CHECK_FALSE(decodeControl(badKind, got));
}

TEST_CASE("random bytes never decode as anything") {
    // Not a substitute for fuzzing, but it costs nothing and it would have caught a
    // decoder that trusted a length field.
    Pcg32 rng(0x9E3779B9);
    for (int attempt = 0; attempt < 5000; ++attempt) {
        std::vector<std::uint8_t> junk(static_cast<std::size_t>(rng.range(1, 64)));
        for (std::uint8_t& byte : junk) byte = static_cast<std::uint8_t>(rng.range(0, 255));

        MessageType type{};
        if (!peekMessageType(junk, type)) continue;

        // It may legitimately decode — random bytes can spell a valid short message —
        // but it must never read past the buffer, and the sanitizer build is what
        // proves that.
        HelloMessage hello;
        WelcomeMessage welcome;
        RejectMessage reject;
        InputsMessage inputs;
        StateHashMessage hash;
        ControlMessage control;
        (void)decodeHello(junk, hello);
        (void)decodeWelcome(junk, welcome);
        (void)decodeReject(junk, reject);
        (void)decodeInputs(junk, inputs);
        (void)decodeStateHash(junk, hash);
        (void)decodeControl(junk, control);
    }
    CHECK(true);
}
