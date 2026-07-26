#pragma once

// State hashing for determinism tests, replays and (Phase 8) desync detection.
//
// The rolling hash is the single mechanism that proves DESIGN.md 3.5 holds. It
// must depend only on simulation state — never on pointers, addresses, iteration
// order of unordered containers, or anything presentation touches.

#define XXH_INLINE_ALL
#include <xxhash.h>

#include <cstdint>
#include <cstring>
#include <string_view>
#include <type_traits>

namespace fb {

// Incremental hasher. Feed simulation state in a fixed order every tick.
class StateHasher {
public:
    StateHasher() { reset(); }

    void reset(std::uint64_t seed = 0) {
        XXH64_reset(&state_, seed);
    }

    void bytes(const void* data, std::size_t size) {
        XXH64_update(&state_, data, size);
    }

    // Only trivially-copyable values may be hashed: anything else would be
    // hashing a pointer, which is exactly the nondeterminism we are hunting.
    template <typename T>
    void value(const T& v) {
        static_assert(std::is_trivially_copyable_v<T>,
                      "only trivially-copyable state may enter the determinism hash");
        bytes(&v, sizeof(T));
    }

    void text(std::string_view s) { bytes(s.data(), s.size()); }

    // Floats are hashed by bit pattern, with -0.0 normalised to +0.0 so two runs
    // that differ only in the sign of zero are not reported as a desync.
    void real(float f) {
        if (f == 0.0f) f = 0.0f;
        std::uint32_t bits = 0;
        std::memcpy(&bits, &f, sizeof(bits));
        value(bits);
    }

    std::uint64_t digest() const { return XXH64_digest(&state_); }

private:
    XXH64_state_t state_{};
};

inline std::uint64_t hashBytes(const void* data, std::size_t size, std::uint64_t seed = 0) {
    return XXH64(data, size, seed);
}

inline std::uint64_t hashString(std::string_view s, std::uint64_t seed = 0) {
    return XXH64(s.data(), s.size(), seed);
}

// Compile-time-friendly id for content/event names. Used for mod ids and virtual
// asset paths, where a stable 64-bit id beats string comparison in the tick.
constexpr std::uint64_t fnv1a(std::string_view s) {
    std::uint64_t h = 1469598103934665603ULL;
    for (const char c : s) {
        h ^= static_cast<std::uint64_t>(static_cast<unsigned char>(c));
        h *= 1099511628211ULL;
    }
    return h;
}

}  // namespace fb
