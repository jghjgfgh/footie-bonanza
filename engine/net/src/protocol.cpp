#include "footie/net/protocol.h"

#include <cstring>

namespace fb {
namespace {

// Little-endian by construction rather than by memcpy of the host layout. The
// cross-play claim (DESIGN.md, assumption 7) is about two machines agreeing on a
// simulation; it would be an odd thing to undermine in the parser.
struct Writer {
    std::vector<std::uint8_t>& out;

    void u8(std::uint8_t v) { out.push_back(v); }
    void u16(std::uint16_t v) {
        out.push_back(static_cast<std::uint8_t>(v & 0xFF));
        out.push_back(static_cast<std::uint8_t>(v >> 8));
    }
    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
    }
    void u64(std::uint64_t v) {
        for (int i = 0; i < 8; ++i) out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
    }
    // Bit pattern, not a decimal rendering: the receiver has to simulate with the
    // identical float, and "close enough" is a desync.
    void f32(float v) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        u32(bits);
    }
    void write(const std::vector<std::uint8_t>& bytes) {
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
    void text(const std::string& s, std::size_t limit) {
        const std::size_t n = s.size() < limit ? s.size() : limit;
        u8(static_cast<std::uint8_t>(n));
        out.insert(out.end(), s.begin(), s.begin() + static_cast<std::ptrdiff_t>(n));
    }
};

// Reads only what is there. Once `failed` is set every subsequent read is a no-op,
// so a decoder can read its whole message and check once at the end instead of
// after every field — which is the version people actually get right.
struct Reader {
    std::span<const std::uint8_t> in;
    std::size_t offset = 0;
    bool failed = false;

    bool take(std::size_t n) {
        if (failed || offset + n > in.size()) {
            failed = true;
            return false;
        }
        return true;
    }
    std::uint8_t u8() {
        if (!take(1)) return 0;
        return in[offset++];
    }
    std::uint16_t u16() {
        if (!take(2)) return 0;
        const auto v = static_cast<std::uint16_t>(in[offset] | (in[offset + 1] << 8));
        offset += 2;
        return v;
    }
    std::uint32_t u32() {
        if (!take(4)) return 0;
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(in[offset + i]) << (8 * i);
        offset += 4;
        return v;
    }
    std::uint64_t u64() {
        if (!take(8)) return 0;
        std::uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(in[offset + i]) << (8 * i);
        offset += 8;
        return v;
    }
    float f32() {
        const std::uint32_t bits = u32();
        float v = 0.0f;
        std::memcpy(&v, &bits, sizeof(v));
        return v;
    }
    bool read(std::uint8_t* into, std::size_t n) {
        if (!take(n)) return false;
        std::memcpy(into, in.data() + offset, n);
        offset += n;
        return true;
    }
    std::string text(std::size_t limit) {
        const std::size_t n = u8();
        if (n > limit || !take(n)) {
            failed = true;
            return {};
        }
        std::string s(reinterpret_cast<const char*>(in.data() + offset), n);
        offset += n;
        return s;
    }
};

void begin(std::vector<std::uint8_t>& out, MessageType type) {
    out.clear();
    out.push_back(static_cast<std::uint8_t>(type));
}

// Checks the leading byte and skips it, so each decoder starts on its own fields.
bool expect(Reader& reader, MessageType type) {
    return reader.u8() == static_cast<std::uint8_t>(type) && !reader.failed;
}

}  // namespace

void encodeHello(const HelloMessage& message, std::vector<std::uint8_t>& out) {
    begin(out, MessageType::Hello);
    Writer w{out};
    w.u16(message.protocolVersion);
    w.u64(message.buildId);
    w.text(message.buildLabel, kMaxBuildLabel);
    w.u8(static_cast<std::uint8_t>(message.platform));
    w.u64(message.contentHash);
    w.u64(message.tuningHash);
    w.u8(message.localPlayers);
    w.text(message.displayName, kMaxDisplayName);
}

bool decodeHello(std::span<const std::uint8_t> bytes, HelloMessage& out) {
    Reader r{bytes};
    if (!expect(r, MessageType::Hello)) return false;
    HelloMessage m;
    m.protocolVersion = r.u16();
    m.buildId = r.u64();
    m.buildLabel = r.text(kMaxBuildLabel);
    m.platform = static_cast<Platform>(r.u8());
    m.contentHash = r.u64();
    m.tuningHash = r.u64();
    m.localPlayers = r.u8();
    m.displayName = r.text(kMaxDisplayName);
    if (r.failed) return false;
    out = std::move(m);
    return true;
}

void encodeWelcome(const WelcomeMessage& message, std::vector<std::uint8_t>& out) {
    begin(out, MessageType::Welcome);
    Writer w{out};
    w.u8(message.peerIndex);
    w.u8(message.firstSlot);
    w.u8(message.localPlayers);
    w.u64(message.seed);
    w.u8(message.aiDifficulty);
    w.u32(message.halfLengthTicks);
    w.u64(message.squads[0]);
    w.u64(message.squads[1]);
    w.u64(message.arena);
    w.u32(message.startTick);
}

bool decodeWelcome(std::span<const std::uint8_t> bytes, WelcomeMessage& out) {
    Reader r{bytes};
    if (!expect(r, MessageType::Welcome)) return false;
    WelcomeMessage m;
    m.peerIndex = r.u8();
    m.firstSlot = r.u8();
    m.localPlayers = r.u8();
    m.seed = r.u64();
    m.aiDifficulty = r.u8();
    m.halfLengthTicks = r.u32();
    m.squads[0] = r.u64();
    m.squads[1] = r.u64();
    m.arena = r.u64();
    m.startTick = r.u32();
    if (r.failed) return false;
    out = m;
    return true;
}

void encodeReject(const RejectMessage& message, std::vector<std::uint8_t>& out) {
    begin(out, MessageType::Reject);
    Writer w{out};
    w.u8(static_cast<std::uint8_t>(message.reason));
    w.text(message.detail, kMaxDetailText);
}

bool decodeReject(std::span<const std::uint8_t> bytes, RejectMessage& out) {
    Reader r{bytes};
    if (!expect(r, MessageType::Reject)) return false;
    RejectMessage m;
    m.reason = static_cast<RejectReason>(r.u8());
    m.detail = r.text(kMaxDetailText);
    if (r.failed) return false;
    out = std::move(m);
    return true;
}

void encodeInputs(const InputsMessage& message, std::vector<std::uint8_t>& out) {
    begin(out, MessageType::Inputs);
    Writer w{out};
    w.u8(message.slot);
    w.u32(static_cast<std::uint32_t>(message.baseTick));
    w.u32(static_cast<std::uint32_t>(message.senderTick));
    w.u16(static_cast<std::uint16_t>(message.senderAdvantage));

    const std::size_t count = message.frames.size() < kMaxInputFramesPerPacket
                                  ? message.frames.size()
                                  : static_cast<std::size_t>(kMaxInputFramesPerPacket);
    w.u8(static_cast<std::uint8_t>(count));
    for (std::size_t i = 0; i < count; ++i) {
        const InputFrame& frame = message.frames[i];
        w.f32(frame.move.x);
        w.f32(frame.move.y);
        w.u32(frame.held);
    }
}

bool decodeInputs(std::span<const std::uint8_t> bytes, InputsMessage& out) {
    Reader r{bytes};
    if (!expect(r, MessageType::Inputs)) return false;
    InputsMessage m;
    m.slot = r.u8();
    m.baseTick = static_cast<Tick>(r.u32());
    m.senderTick = static_cast<Tick>(r.u32());
    m.senderAdvantage = static_cast<std::int16_t>(r.u16());

    const std::size_t count = r.u8();
    // Checked before reserving, not after. The count is a number a stranger sent.
    if (r.failed || count > static_cast<std::size_t>(kMaxInputFramesPerPacket)) return false;

    m.frames.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        m.frames[i].move.x = r.f32();
        m.frames[i].move.y = r.f32();
        m.frames[i].held = r.u32();
        // Edges stay zero: the simulation derives them from the previous tick, and
        // both peers must hold byte-identical frames or the driver will read its
        // own correct prediction as a contradiction and roll back for nothing.
    }
    if (r.failed) return false;
    out = std::move(m);
    return true;
}

void encodeStateHash(const StateHashMessage& message, std::vector<std::uint8_t>& out) {
    begin(out, MessageType::StateHash);
    Writer w{out};
    w.u32(static_cast<std::uint32_t>(message.tick));
    w.u64(message.hash);
}

bool decodeStateHash(std::span<const std::uint8_t> bytes, StateHashMessage& out) {
    Reader r{bytes};
    if (!expect(r, MessageType::StateHash)) return false;
    StateHashMessage m;
    m.tick = static_cast<Tick>(r.u32());
    m.hash = r.u64();
    if (r.failed) return false;
    out = m;
    return true;
}

void encodeControl(const ControlMessage& message, std::vector<std::uint8_t>& out) {
    begin(out, MessageType::Control);
    Writer w{out};
    w.u8(static_cast<std::uint8_t>(message.kind));
    w.u32(static_cast<std::uint32_t>(message.tick));
    w.u8(message.slot);
    w.u8(message.flag);
}

bool decodeControl(std::span<const std::uint8_t> bytes, ControlMessage& out) {
    Reader r{bytes};
    if (!expect(r, MessageType::Control)) return false;
    ControlMessage m;
    m.kind = static_cast<ControlKind>(r.u8());
    m.tick = static_cast<Tick>(r.u32());
    m.slot = r.u8();
    m.flag = r.u8();
    if (r.failed) return false;
    if (m.kind < ControlKind::AiTakeover || m.kind > ControlKind::Bye) return false;
    out = m;
    return true;
}

void encodeSnapshot(const SnapshotMessage& message, std::vector<std::uint8_t>& out) {
    begin(out, MessageType::Snapshot);
    Writer w{out};
    w.u32(message.transferId);
    w.u32(static_cast<std::uint32_t>(message.tick));
    w.u16(message.chunkIndex);
    w.u16(message.chunkCount);
    w.u32(message.totalBytes);
    w.u32(static_cast<std::uint32_t>(message.chunk.size()));
    w.write(message.chunk);
}

bool decodeSnapshot(std::span<const std::uint8_t> bytes, SnapshotMessage& out) {
    Reader r{bytes};
    if (!expect(r, MessageType::Snapshot)) return false;
    SnapshotMessage m;
    m.transferId = r.u32();
    m.tick = static_cast<Tick>(r.u32());
    m.chunkIndex = r.u16();
    m.chunkCount = r.u16();
    m.totalBytes = r.u32();

    const std::uint32_t size = r.u32();
    // Every one of these is a number a stranger sent, so they are checked against
    // each other and against the buffer before a byte is reserved.
    if (r.failed || size > kSnapshotChunkBytes || m.totalBytes > kMaxSnapshotBytes ||
        m.chunkCount == 0 || m.chunkIndex >= m.chunkCount) {
        return false;
    }
    m.chunk.resize(size);
    if (size > 0 && !r.read(m.chunk.data(), size)) return false;
    if (r.failed) return false;
    out = std::move(m);
    return true;
}

bool peekMessageType(std::span<const std::uint8_t> bytes, MessageType& out) {
    if (bytes.empty()) return false;
    const auto type = static_cast<MessageType>(bytes[0]);
    if (type < MessageType::Hello || type > MessageType::Snapshot) return false;
    out = type;
    return true;
}

Platform currentPlatform() {
#if defined(_WIN32)
    return Platform::Windows;
#elif defined(__APPLE__)
    return Platform::MacOS;
#elif defined(__linux__)
    return Platform::Linux;
#else
    return Platform::Unknown;
#endif
}

std::string describeReject(const RejectMessage& message) {
    const char* head = "refused the session";
    switch (message.reason) {
        case RejectReason::ProtocolMismatch: head = "a different version of the game"; break;
        case RejectReason::BuildMismatch:    head = "a different build"; break;
        case RejectReason::ContentMismatch:  head = "different mods or tuning"; break;
        case RejectReason::SessionFull:      head = "the session is full"; break;
        case RejectReason::AlreadyStarted:   head = "the match has already started"; break;
    }
    if (message.detail.empty()) return head;
    return std::string(head) + ": " + message.detail;
}

}  // namespace fb
