#pragma once

// The session layer (DESIGN.md 3.7).
//
// Everything between "there is a socket" and "the rollback driver has inputs":
// the parity handshake, slot assignment, redundant input exchange, the desync
// tripwire, and what happens when somebody's connection dies mid-match.
//
// There is no server. Every peer runs the whole simulation and only inputs cross
// the wire. One peer is *arbiter*, and only for bookkeeping that has no bearing on
// the match — who gets which slot, and which tick a departed player's character
// starts being driven by the AI. It never decides an outcome, because the moment
// something in here could decide an outcome, the peers would have to trust it, and
// then the sim would be served rather than replicated.
//
// The session drives the transport but never touches a socket, which is what lets
// a whole match be played over an in-memory network with 150 ms of latency and 3%
// loss, deterministically, in under a second.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "footie/core/time.h"
#include "footie/net/protocol.h"
#include "footie/net/rollback_driver.h"
#include "footie/net/transport.h"
#include "footie/sim/input.h"
#include "footie/sim/simulation.h"

namespace fb {

// What came of asking the session to run a tick.
enum class TickOutcome : std::uint8_t {
    Advanced,
    // Held back one tick on purpose, to stay level with a peer whose clock runs
    // slightly slower. Healthy, invisible, and emphatically not a stall: showing a
    // connection warning for this would light up on every well-behaved session.
    Paced,
    // Waiting on input that has not arrived. This is the one worth telling the
    // player about.
    Stalled,
};

enum class SessionState : std::uint8_t {
    Idle,
    Connecting,     // socket opened, waiting to be told we are connected
    Handshaking,    // Hello sent, waiting for Welcome or Reject
    Lobby,          // agreed on the match, not yet playing
    Playing,
    Ended,          // finished, or someone said goodbye
    Failed,         // refused, timed out, or desynced — see failureText()
};

// Who we are, for the parity handshake. Any difference in the hashes means the two
// machines would simulate different matches, so the session refuses rather than
// letting it be discovered forty seconds in.
struct SessionIdentity {
    std::uint64_t buildId = 0;
    std::string buildLabel;           // what to call it when refusing a session
    std::uint64_t contentHash = 0;    // enabled mods: ids, versions, script sources
    std::uint64_t tuningHash = 0;
    // The same mods, itemised. The hash decides whether to refuse; this decides
    // whether the refusal tells anybody anything.
    std::vector<ContentEntry> content;
    // One entry per tuning file, so a mismatch can name the file.
    std::vector<ContentEntry> tuning;
    std::string displayName;
    int localPlayers = 1;             // couch co-op joining as a single peer
};

// What everyone has to agree the match *is*. The host decides it; joiners are told.
struct SessionMatch {
    std::uint64_t seed = 0;
    int aiDifficulty = 0;
    TickCount halfLengthTicks = 0;
    std::uint64_t squads[2] = {0, 0};
    std::uint64_t arena = 0;
};

struct SessionConfig {
    RollbackConfig rollback;

    // Where to write the desync journal, or empty for nowhere. On detection each
    // peer dumps what it still holds — recent state and input hashes, and the
    // frames each tick was actually simulated with — so two players can exchange
    // files instead of reading hex off a screenshot. The two journals diff into a
    // diagnosis: the first tick where the state hashes differ under identical
    // input hashes is a determinism bug, differing input hashes mean a frame was
    // delivered wrong.
    std::string journalDirectory;

    // How often peers exchange a state hash, and how far back the hash refers to.
    // The lag has to clear the rollback window (so the tick is settled) and stay
    // inside the snapshot ring (so the receiver still has it to compare against).
    TickCount hashIntervalTicks = 60;
    TickCount hashLagTicks = 16;

    // How long a peer may be silent before the arbiter hands its slots to the AI.
    TickCount silenceBeforeTakeover = 120;   // 2 s

    // How far ahead of the furthest-behind peer this one may run before it gives a
    // tick back (GGPO's frame advantage). Two machines never tick at exactly the
    // same rate — one is on a 60 Hz panel, one is on 59.94, one is thermally
    // throttled — so without this the faster one drifts forward until it hits the
    // rollback window and hard-stalls, over and over. Skipping one tick
    // occasionally is invisible; hitching eight ticks at a time is not.
    int maxFrameAdvantage = 2;

    // How long to wait after giving a tick back before considering it again. The
    // skew measurement is a round trip old, so correcting every frame is correcting
    // for something already fixed.
    int paceCooldownTicks = 30;

    int maxPeers = 3;

    // How long a peer that has gone quiet may take to come back before its slot is
    // given up for good. The design's ten seconds (DESIGN.md 3.7).
    TickCount rejoinWindowTicks = 600;

    // How many ticks a peer catching up after a transfer may run per frame. High
    // enough to close a two-second gap in a couple of seconds, low enough that the
    // frame it happens in is not a freeze.
    int catchUpTicksPerFrame = 4;
};

struct SessionPeerView {
    int index = 0;
    int firstSlot = 0;
    int localPlayers = 0;
    std::string name;
    bool connected = false;
    bool ready = false;      // handshake complete
    int roundTripMs = -1;

    // What they are running, for the lobby to show. A session that got this far
    // agrees about all of it — the handshake refuses anything else — so this is
    // here to be read rather than compared: "we are both on these four mods" is
    // worth seeing before kickoff, and is the only place a player can check.
    std::string buildLabel;
    std::vector<ContentEntry> content;
};

// What a desync looks like when it happens. Kept rather than logged and discarded,
// because the first question is always "which tick, and by how much".
// How far ahead of the other peers this one is running, in ticks, and what it has
// done about it. Shown in the debug overlay; a healthy session hovers near zero.
struct ClockReport {
    int frameAdvantage = 0;      // positive means this peer is ahead
    int ticksGivenBack = 0;      // how often it has waited a frame to even things up
};

struct DesyncReport {
    bool detected = false;
    Tick tick = 0;
    std::uint64_t localHash = 0;
    std::uint64_t remoteHash = 0;
    int peerIndex = 0;

    // A desync gets one chance to be repaired by taking the other peer's world
    // (DESIGN.md 3.7). A second one ends the match: if the states diverge again
    // after a resync, something is wrong that copying state cannot fix, and
    // carrying on means two people playing two different matches.
    int resyncAttempts = 0;
};

// What a peer is doing about a world it is receiving or has just received.
enum class TransferState : std::uint8_t {
    Idle,
    Sending,
    Receiving,
    CatchingUp,
};

class Session {
public:
    Session();
    ~Session();

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    // Opens a session others can join. The host is peer 0 and the arbiter, and
    // takes the first slots.
    bool host(Transport& transport, std::uint16_t port, const SessionIdentity& identity,
              const SessionMatch& match, const SessionConfig& config);

    // Connects to a host. Everything else — slots, seed, match settings — arrives
    // in the Welcome, because a joiner does not get an opinion about the match it
    // is joining.
    bool join(Transport& transport, const std::string& address, std::uint16_t port,
              const SessionIdentity& identity, const SessionConfig& config);

    // Drains the transport and services whatever state we are in. Safe — and
    // expected — every frame, including before a match exists.
    void pump();

    // Binds the simulation the session drives. Called once both ends agree on the
    // match; the world must already be spawned from `match()`.
    void beginMatch(Simulation& sim);

    // One tick. `localFrames` holds this peer's own players' input, in slot order
    // from firstSlot(). When it returns anything but Advanced the caller should draw
    // the previous frame again — and only show a connection indicator for Stalled.
    TickOutcome advance(std::span<const InputFrame> localFrames);

    // Asks everybody to pause, or to carry on (DESIGN.md 3.7).
    //
    // A vote, not a command, and not a local freeze: pausing your own simulation
    // while everyone else plays on is just falling behind. The arbiter names a tick,
    // every peer stops on that same tick, and the tick sequence itself is untouched
    // — so a replay of a paused match is identical to one that was never paused.
    void votePause(bool wantPaused);

    // True once the agreed tick has been reached. Between the vote and the tick, a
    // peer is still playing.
    bool isPaused() const;

    // Leaves cleanly, so the other end can tell quitting from crashing.
    void leave();

    SessionState state() const;
    const std::string& failureText() const;

    bool isArbiter() const;
    int localIndex() const;
    int firstSlot() const;
    int localPlayers() const;
    const SessionMatch& match() const;

    // True while this peer is receiving or replaying somebody else's world. The
    // caller should keep drawing but expect the tick to jump.
    TransferState transfer() const;

    std::vector<SessionPeerView> peers() const;
    const DesyncReport& desync() const;
    const ClockReport& clock() const;

    // Null until beginMatch. Exposed because the debug overlay and the connection
    // indicator want the stall and rollback counters.
    RollbackDriver* driver();
    const RollbackDriver* driver() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fb
