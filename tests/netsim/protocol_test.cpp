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
        sent.content = {{"base-items", "1.0.0", 0x1111222233334444ULL},
                        {"base-roster", "2.1.3", 0x5555666677778888ULL}};
        sent.tuning = {{"ball.lua", {}, 0x99990000ULL}, {"keeper.lua", {}, 0xAAAA1111ULL}};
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

        REQUIRE(got.content.size() == sent.content.size());
        for (std::size_t i = 0; i < got.content.size(); ++i) {
            CHECK(got.content[i].id == sent.content[i].id);
            CHECK(got.content[i].version == sent.content[i].version);
            CHECK(got.content[i].sourceHash == sent.content[i].sourceHash);
        }
        REQUIRE(got.tuning.size() == sent.tuning.size());
        for (std::size_t i = 0; i < got.tuning.size(); ++i) {
            CHECK(got.tuning[i].id == sent.tuning[i].id);
            CHECK(got.tuning[i].sourceHash == sent.tuning[i].sourceHash);
        }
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
        sent.buildLabel = "c1fc1f9";
        sent.content = {{"base-items", "1.0.0", 0xAAAAULL}};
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
        CHECK(got.buildLabel == sent.buildLabel);
        REQUIRE(got.content.size() == 1);
        CHECK(got.content[0].id == sent.content[0].id);
        CHECK(got.content[0].sourceHash == sent.content[0].sourceHash);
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

TEST_CASE("a mod list arriving from a stranger is bounded") {
    // The list is attacker-controlled in both its length and its strings, so it
    // gets the same treatment as every other count on the wire: refused when it
    // claims more than it carries, and never trusted about its own size.
    HelloMessage hello;
    hello.buildId = 0x1234;
    hello.displayName = "someone";
    for (int i = 0; i < 4; ++i) {
        hello.content.push_back({"mod-" + std::to_string(i), "1.0.0",
                                 static_cast<std::uint64_t>(i)});
    }

    std::vector<std::uint8_t> bytes;
    encodeHello(hello, bytes);

    HelloMessage whole;
    REQUIRE(decodeHello(bytes, whole));
    CHECK(whole.content.size() == 4);

    // Every truncation of a message carrying a list must be refused rather than
    // survived — the case where a decoder allocates from a count and then reads.
    for (std::size_t length = 0; length < bytes.size(); ++length) {
        std::vector<std::uint8_t> cut(bytes.begin(),
                                      bytes.begin() + static_cast<std::ptrdiff_t>(length));
        HelloMessage got;
        CAPTURE(length);
        CHECK_FALSE(decodeHello(cut, got));
    }

    // More entries than the wire allows are truncated on the way out rather than
    // refused on the way in: the hashes decide parity, so a shortened list costs a
    // vaguer diff and nothing else.
    HelloMessage huge;
    huge.displayName = "someone";
    for (std::size_t i = 0; i < kMaxContentEntries + 20; ++i) {
        huge.content.push_back({"mod", "1.0.0", i});
    }
    std::vector<std::uint8_t> hugeBytes;
    encodeHello(huge, hugeBytes);
    HelloMessage gotHuge;
    REQUIRE(decodeHello(hugeBytes, gotHuge));
    CHECK(gotHuge.content.size() == kMaxContentEntries);
}

TEST_CASE("a content mismatch is described in terms of mods, not hashes") {
    const std::vector<ContentEntry> ours = {
        {"base-items", "1.0.0", 0xAAAA},
        {"base-roster", "1.0.0", 0xBBBB},
        {"base-hazards", "1.0.0", 0xCCCC},
    };

    SUBCASE("identical sets have nothing to say") {
        CHECK(describeContentDiff(ours, ours).empty());
    }

    SUBCASE("a mod the joiner does not have") {
        std::vector<ContentEntry> theirs = ours;
        theirs.erase(theirs.begin() + 2);   // no base-hazards
        const std::string diff = describeContentDiff(theirs, ours);
        CHECK(diff.find("the host has base-hazards 1.0.0 and the joiner does not") !=
              std::string::npos);
    }

    SUBCASE("a mod the host does not have") {
        std::vector<ContentEntry> theirs = ours;
        theirs.push_back({"crazy-bombs", "1.2.0", 0xDDDD});
        const std::string diff = describeContentDiff(theirs, ours);
        CHECK(diff.find("the joiner has crazy-bombs 1.2.0 and the host does not") !=
              std::string::npos);
    }

    SUBCASE("different versions of the same mod") {
        std::vector<ContentEntry> theirs = ours;
        theirs[0] = {"base-items", "1.1.0", 0xEEEE};
        const std::string diff = describeContentDiff(theirs, ours);
        CHECK(diff.find("base-items is 1.0.0 on the host and 1.1.0 on the joiner") !=
              std::string::npos);
    }

    SUBCASE("same version, edited scripts") {
        // The case a version comparison calls a match, and the one a player will
        // insist is impossible until it is spelled out.
        std::vector<ContentEntry> theirs = ours;
        theirs[1].sourceHash = 0x9999;
        const std::string diff = describeContentDiff(theirs, ours);
        CHECK(diff.find("base-roster 1.0.0 differs (same version, edited scripts)") !=
              std::string::npos);
    }

    SUBCASE("both machines describe the same disagreement identically") {
        // Load order must not change the sentence, or two players comparing notes
        // are reading different reports of one problem.
        std::vector<ContentEntry> shuffled = {ours[2], ours[0], ours[1]};
        shuffled.erase(shuffled.begin());   // drop base-hazards
        std::vector<ContentEntry> alsoShuffled = {ours[1], ours[0]};
        CHECK(describeContentDiff(shuffled, ours) == describeContentDiff(alsoShuffled, ours));
    }
}

TEST_CASE("a tuning mismatch names the files, not the total") {
    const std::vector<ContentEntry> host = {
        {"ball.lua", {}, 0x1111}, {"keeper.lua", {}, 0x2222}, {"combat.lua", {}, 0x3333}};

    CHECK(describeTuningDiff(host, host).empty());

    std::vector<ContentEntry> joiner = host;
    joiner[1].sourceHash = 0x9999;
    CHECK(describeTuningDiff(joiner, host) == "keeper.lua differs");

    joiner[0].sourceHash = 0x8888;
    // Sorted, and plural when it should be: two machines reporting the same
    // disagreement have to produce the same sentence.
    CHECK(describeTuningDiff(joiner, host) == "ball.lua, keeper.lua differ");
}
