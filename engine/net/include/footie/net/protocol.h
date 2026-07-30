#pragma once

// The wire format (DESIGN.md 3.7).
//
// Six message types, each a plain struct with an encoder and a decoder. Two rules
// shape all of it.
//
// The first: everything arriving from the network is hostile until proven
// otherwise. Every decode is bounds-checked against the buffer actually held and
// every length is checked against a fixed maximum before anything is reserved.
// This is the same lesson the snapshot framing learned the hard way — a truncated
// snapshot once asked EnTT to allocate three gigabytes — except that a snapshot
// came from our own disk and these bytes come from a stranger.
//
// The second: nothing on the wire refers to a peer by transport handle. Handles
// are local numbering; the same machine is a different handle on every peer. Slots
// and session-assigned indices are what both ends can agree about.
//
// Input frames carry `move` and `held` only. The edge masks are derived inside the
// simulation from the previous tick's held mask, so sending them would be sending
// something the receiver recomputes anyway — and if the two ever disagreed, the
// disagreement would be invisible until it changed a match.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "footie/core/time.h"
#include "footie/sim/input.h"

namespace fb {

// Bumped whenever the meaning of any message changes. Peers that disagree here
// cannot even parse each other's rejection, so it is the first field of the first
// message and never moves.
inline constexpr std::uint16_t kProtocolVersion = 5;

inline constexpr int kMaxInputFramesPerPacket = 8;
inline constexpr std::size_t kMaxDisplayName = 31;
inline constexpr std::size_t kMaxDetailText = 255;
inline constexpr std::size_t kMaxMessageBytes = 1200;   // below the usual MTU

enum class MessageType : std::uint8_t {
    Hello = 1,
    Welcome,
    Reject,
    Inputs,
    StateHash,
    Control,
    Snapshot,
};

// A snapshot is a few kilobytes and a datagram is not, so it travels in pieces on
// the reliable channel, which delivers them in order and without loss. Sized to sit
// under the message limit with room for the header.
inline constexpr std::size_t kSnapshotChunkBytes = 1024;
inline constexpr std::uint32_t kMaxSnapshotBytes = 512 * 1024;

enum class Platform : std::uint8_t { Unknown = 0, Windows, Linux, MacOS };

// Why a session was refused. The detail string carries the readable diff; this is
// what the UI switches on.
enum class RejectReason : std::uint8_t {
    ProtocolMismatch = 1,
    BuildMismatch,
    ContentMismatch,
    SessionFull,
    AlreadyStarted,
};

enum class ControlKind : std::uint8_t {
    // A slot's peer has gone quiet and everyone agrees the AI takes it from this
    // tick. Sent by the arbiter, applied by everyone at the same tick, so replays
    // stay exact.
    AiTakeover = 1,

    // The slot's peer is back and wants a world to catch up from. Sent by the
    // returning peer; answered with a snapshot.
    RejoinRequest,

    // The returning peer has the world and has caught up. The arbiter answers with
    // HumanResume, naming the tick everyone hands the slot back on.
    RejoinReady,
    HumanResume,

    // Our state hash disagreed with somebody's and we would like theirs, once.
    ResyncRequest,

    // Pause is a vote that takes effect at an agreed tick, not a local freeze:
    // there is no such thing as pausing someone else's simulation. A player asks
    // with PauseVote; the arbiter answers everybody with PauseAt, naming the tick.
    PauseVote,
    PauseAt,

    // A clean goodbye, so the other end can distinguish quitting from crashing.
    Bye,
};

// --- messages ---------------------------------------------------------------------

// One loaded mod, as the other end needs to see it.
//
// The hash is of the script source as it was actually run, not the version string:
// two players can both have "crazy-bombs 1.2.0" and one of them can have edited it,
// and a diff that only compared versions would call that a match and let it become
// a desync in the second half.
struct ContentEntry {
    std::string id;
    std::string version;
    std::uint64_t sourceHash = 0;
};

// Sent by a joiner the moment the socket comes up. Everything needed to decide
// whether these two machines can play the same match.
struct HelloMessage {
    std::uint16_t protocolVersion = kProtocolVersion;

    // The build, as a hash for comparing and as a label for saying out loud. Both,
    // because "they have a different build" is useless and "they have 878f8e4, you
    // have 1d2f077-dirty" is something a player can act on.
    std::uint64_t buildId = 0;
    std::string buildLabel;
    Platform platform = Platform::Unknown;
    std::uint64_t contentHash = 0;    // enabled mods: ids, versions, script sources
    std::uint64_t tuningHash = 0;     // every tuning table
    std::uint8_t localPlayers = 1;    // couch co-op joining as one peer
    std::string displayName;

    // The mods themselves, not just their hash. contentHash alone can say "these
    // differ" and nothing more, which leaves a player holding two 64-bit numbers
    // and no idea which mod to go and fix — the same reason buildLabel travels
    // beside buildId above. This is also exactly what the lobby needs in order to
    // show both sides' mod lists.
    std::vector<ContentEntry> content;

    // The tuning tables, one entry per file, version unused — both machines always
    // have all of them, so the only question is which ones disagree. Same reason as
    // above: "different tuning values" is not something a player can act on, and
    // "keeper.lua differs" is.
    std::vector<ContentEntry> tuning;
};

inline constexpr std::size_t kMaxBuildLabel = 63;
inline constexpr std::size_t kMaxContentEntries = 64;
inline constexpr std::size_t kMaxContentId = 63;
inline constexpr std::size_t kMaxContentVersion = 31;

// The host's answer: who you are in this session, and what match you are joining.
struct WelcomeMessage {
    std::uint8_t peerIndex = 0;       // session-wide, stable, arbiter is 0
    std::uint8_t firstSlot = 0;       // input slots [firstSlot, firstSlot+localPlayers)
    std::uint8_t localPlayers = 1;
    std::uint64_t seed = 0;
    std::uint8_t aiDifficulty = 0;
    std::uint32_t halfLengthTicks = 0;
    std::uint64_t squads[2] = {0, 0};
    std::uint64_t arena = 0;
    std::uint32_t startTick = 0;      // the tick the match begins on

    // What the host is running. The joiner already sent its own list in the Hello;
    // this is the other half, so both ends can show the same lobby rather than each
    // knowing only about itself. Parity has already passed by the time a Welcome is
    // sent, so this is for reading, not for deciding.
    std::string buildLabel;
    std::vector<ContentEntry> content;
};

struct RejectMessage {
    RejectReason reason = RejectReason::ProtocolMismatch;
    std::string detail;               // human-readable, shown verbatim
};

// The hot path. Redundant by design: every packet repeats the last several frames,
// so a dropped packet costs nothing unless the whole window drops.
struct InputsMessage {
    std::uint8_t slot = 0;
    Tick baseTick = 0;                // tick of frames[0]

    // Which tick the sender was simulating when it sent this. Costs four bytes on
    // a packet that already goes out sixty times a second, and it is what lets the
    // two peers agree on who is running ahead — see the frame advantage handling in
    // the session. Without it the only tool is the hard stall at the edge of the
    // rollback window, which is the difference between a game that eases and a game
    // that hitches.
    Tick senderTick = 0;

    // How far ahead of *us* the sender believes it is. Sent because the naive
    // measure — our tick minus the last tick they told us about — is dominated by
    // the flight time of the packet, so it reads as "I am nine frames ahead" on a
    // link where both peers are perfectly in step. Subtracting their measure from
    // ours cancels the latency and leaves the real skew, which is GGPO's trick.
    std::int16_t senderAdvantage = 0;

    std::vector<InputFrame> frames;   // consecutive from baseTick
};

// The desync tripwire, exchanged every 60 ticks on the reliable channel.
struct StateHashMessage {
    Tick tick = 0;
    std::uint64_t hash = 0;
};

// One piece of a world in flight. The reliable channel keeps them in order, so
// reassembly is an append rather than a jigsaw — but the index is still checked,
// because a peer that sends nonsense should be dropped rather than trusted.
struct SnapshotMessage {
    std::uint32_t transferId = 0;
    Tick tick = 0;                    // the tick the world was taken at
    std::uint16_t chunkIndex = 0;
    std::uint16_t chunkCount = 0;
    std::uint32_t totalBytes = 0;
    std::vector<std::uint8_t> chunk;
};

struct ControlMessage {
    ControlKind kind = ControlKind::Bye;
    Tick tick = 0;                    // the tick it takes effect on
    std::uint8_t slot = 0;
    std::uint8_t flag = 0;            // PauseVote: 1 to pause, 0 to resume
};

// --- coding -------------------------------------------------------------------------

// Every encoder appends; every decoder returns false rather than throwing, and
// leaves the output untouched when it does. A false return is a peer to drop, not
// a condition to recover from.
void encodeHello(const HelloMessage& message, std::vector<std::uint8_t>& out);
void encodeWelcome(const WelcomeMessage& message, std::vector<std::uint8_t>& out);
void encodeReject(const RejectMessage& message, std::vector<std::uint8_t>& out);
void encodeInputs(const InputsMessage& message, std::vector<std::uint8_t>& out);
void encodeStateHash(const StateHashMessage& message, std::vector<std::uint8_t>& out);
void encodeControl(const ControlMessage& message, std::vector<std::uint8_t>& out);
void encodeSnapshot(const SnapshotMessage& message, std::vector<std::uint8_t>& out);

// Reads the leading type byte without consuming the message. False for an empty
// buffer or a type this build has never heard of.
bool peekMessageType(std::span<const std::uint8_t> bytes, MessageType& out);

bool decodeHello(std::span<const std::uint8_t> bytes, HelloMessage& out);
bool decodeWelcome(std::span<const std::uint8_t> bytes, WelcomeMessage& out);
bool decodeReject(std::span<const std::uint8_t> bytes, RejectMessage& out);
bool decodeInputs(std::span<const std::uint8_t> bytes, InputsMessage& out);
bool decodeStateHash(std::span<const std::uint8_t> bytes, StateHashMessage& out);
bool decodeControl(std::span<const std::uint8_t> bytes, ControlMessage& out);
bool decodeSnapshot(std::span<const std::uint8_t> bytes, SnapshotMessage& out);

// The platform this build was compiled for, for the parity handshake.
Platform currentPlatform();

// A readable explanation of a refusal, for the UI and the log.
std::string describeReject(const RejectMessage& message);

// Why two content sets differ, in words a player can act on: which mods one side
// is missing, and which they both have but do not agree about.
//
// The sides are named rather than referred to as "them" and "us", because this
// sentence is composed by the host, sent to the joiner and printed in both their
// logs — so any pronoun in it is read from two opposite directions and is wrong
// from one of them. Ordered by mod id, so both machines describe one disagreement
// with one sentence.
std::string describeContentDiff(const std::vector<ContentEntry>& joiner,
                                const std::vector<ContentEntry>& host);

// Which tuning files the two machines disagree about. Unlike mods, both sides have
// every table, so this only ever names the ones whose values differ.
std::string describeTuningDiff(const std::vector<ContentEntry>& joiner,
                               const std::vector<ContentEntry>& host);

}  // namespace fb
