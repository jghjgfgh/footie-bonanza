#include <doctest/doctest.h>

#include <set>
#include <vector>

#include "footie/core/rng.h"

using namespace fb;

TEST_CASE("Pcg32 is reproducible from a seed") {
    Pcg32 a(12345);
    Pcg32 b(12345);
    for (int i = 0; i < 1000; ++i) {
        REQUIRE(a.next() == b.next());
    }
}

TEST_CASE("Pcg32 differs across seeds") {
    Pcg32 a(1);
    Pcg32 b(2);
    int differences = 0;
    for (int i = 0; i < 100; ++i) {
        if (a.next() != b.next()) ++differences;
    }
    CHECK(differences > 90);
}

TEST_CASE("nextBelow stays in range and covers it") {
    Pcg32 rng(99);
    std::set<std::uint32_t> seen;
    for (int i = 0; i < 10000; ++i) {
        const std::uint32_t v = rng.nextBelow(6);
        REQUIRE(v < 6u);
        seen.insert(v);
    }
    CHECK(seen.size() == 6);
}

TEST_CASE("nextBelow(0) is defined rather than a division by zero") {
    Pcg32 rng(1);
    CHECK(rng.nextBelow(0) == 0u);
}

TEST_CASE("range is inclusive on both ends") {
    Pcg32 rng(7);
    bool sawLow = false;
    bool sawHigh = false;
    for (int i = 0; i < 5000; ++i) {
        const std::int32_t v = rng.range(-2, 3);
        REQUIRE(v >= -2);
        REQUIRE(v <= 3);
        if (v == -2) sawLow = true;
        if (v == 3) sawHigh = true;
    }
    CHECK(sawLow);
    CHECK(sawHigh);
    CHECK(rng.range(5, 5) == 5);
    CHECK(rng.range(9, 2) == 9);  // degenerate range collapses to lo
}

TEST_CASE("unitFloat stays in [0,1)") {
    Pcg32 rng(4242);
    for (int i = 0; i < 20000; ++i) {
        const float v = rng.unitFloat();
        REQUIRE(v >= 0.0f);
        REQUIRE(v < 1.0f);
    }
}

TEST_CASE("streams are independent: draining one does not shift another") {
    // This is the property that lets a mod draw randomness without changing the
    // numbers the AI or keeper see (DESIGN.md decision #16).
    RngSet a(555);
    RngSet b(555);

    for (int i = 0; i < 100; ++i) (void)a.stream(RngStream::Items).next();

    for (int i = 0; i < 50; ++i) {
        REQUIRE(a.stream(RngStream::Ai).next() == b.stream(RngStream::Ai).next());
        REQUIRE(a.stream(RngStream::Keeper).next() == b.stream(RngStream::Keeper).next());
    }
}

TEST_CASE("streams within one seed produce different sequences") {
    RngSet set(31337);
    const std::uint32_t ai = set.stream(RngStream::Ai).next();
    const std::uint32_t keeper = set.stream(RngStream::Keeper).next();
    const std::uint32_t items = set.stream(RngStream::Items).next();
    CHECK(ai != keeper);
    CHECK(keeper != items);
}

TEST_CASE("mod substreams are stable per mod and distinct across mods") {
    RngSet set(2024);
    Pcg32 modA1 = set.modStream(0xAAAA);
    Pcg32 modA2 = set.modStream(0xAAAA);
    Pcg32 modB = set.modStream(0xBBBB);

    CHECK(modA1.next() == modA2.next());
    CHECK(set.modStream(0xAAAA).next() != modB.next());
}

TEST_CASE("RngSet round-trips through a byte copy") {
    // Rollback snapshots the RNG by memcpy every tick (DESIGN.md 3.7).
    RngSet original(777);
    for (int i = 0; i < 25; ++i) (void)original.stream(RngStream::Ai).next();

    RngSet copy = original;
    for (int i = 0; i < 25; ++i) {
        REQUIRE(copy.stream(RngStream::Ai).next() == original.stream(RngStream::Ai).next());
    }
}
