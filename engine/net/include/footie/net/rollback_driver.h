#pragma once

// The rollback driver (DESIGN.md 3.7).
//
// This is the piece that makes a tackle at 150 ms feel like a tackle. It runs the
// simulation forward on predicted inputs, and when the truth arrives and disagrees,
// it restores the snapshot from the tick that was wrong and re-simulates to the
// present with what actually happened. Done inside a frame, nobody sees it.
//
// It owns no sockets and knows no peers. Inputs arrive by being handed to it, which
// is what lets the whole thing be tested against a virtual clock with simulated
// latency, jitter and loss, long before a packet exists — and means a desync found
// after the transport lands is a transport bug rather than a rollback one.
//
// Everything it needs was built years earlier in project time: a deterministic
// simulation, per-tick snapshot and restore, and events that carry (tick, seq) so
// presentation can ignore the ones a rollback re-emits.

#include <array>
#include <cstdint>
#include <vector>

#include "footie/net/input_ring.h"
#include "footie/sim/sim_saveload.h"
#include "footie/sim/simulation.h"

namespace fb {

struct RollbackConfig {
    // Ticks between an input being pressed and being simulated. Buys the network
    // two frames of head start, at the cost of two frames of feel — the standard
    // trade, and the reason it is tunable rather than fixed.
    int inputDelayTicks = 2;

    // Past this, the sim stalls with a connection indicator rather than predicting
    // further. Eight ticks is about 133 ms: beyond that a wrong guess has usually
    // become a wrong *match*, and stalling is the more honest failure.
    int maxRollbackTicks = 8;

    // Snapshots kept. Must exceed the rollback window with room for a late packet
    // that arrives just past it.
    int historyTicks = 16;

    // Which input slots this session actually uses, as a bitmask. It matters more
    // than it looks: confirmation is the *earliest* confirmed tick across the slots
    // being waited on, so counting a slot nobody is playing means waiting forever
    // for input that will never come. That is what it did, and the peers stalled on
    // tick one and never moved again.
    std::uint32_t activeSlotMask = 0x1;
};

struct RollbackStats {
    int rollbacks = 0;
    int rolledBackTicks = 0;
    int deepestRollback = 0;
    int stalls = 0;              // times the window was exceeded
    int predictedTicks = 0;      // ticks simulated on at least one guess
};

class RollbackDriver {
public:
    // The driver does not own the simulation: a session has one world with local
    // players in it, and online is a way of driving it rather than a different game.
    void attach(Simulation& sim, const RollbackConfig& config);

    // Input from a player on this machine. Applied at (current tick + input delay),
    // which is the delay being *for* something: it gives the packet time to arrive
    // before the remote peer needs it.
    void submitLocal(int slot, const InputFrame& frame);

    // The same, for a tick this peer has not reached yet. A peer waiting for a world
    // to be transferred is frozen but its player is not, and the rest of the session
    // needs those frames to keep moving — without them everyone stalls waiting for
    // input from the one machine that has stopped producing any, which is a deadlock
    // that resolves itself only by the match ending.
    void submitLocalAt(int slot, Tick at, const InputFrame& frame);

    // Input from a remote peer, for the tick they pressed it on. Late is normal;
    // out of order is normal; duplicated is normal, because the transport sends the
    // last eight frames in every packet.
    void submitRemote(int slot, Tick tick, const InputFrame& frame);

    // Advances one tick, rolling back first if anything that arrived contradicted a
    // prediction. Returns false when the driver stalled instead of advancing.
    bool advance();

    // Hands a slot to the AI from `at` onward, because its peer is gone
    // (DESIGN.md 3.7).
    //
    // The tick is agreed on the control channel rather than decided locally, and
    // that is the whole design: every peer applies the same change on the same tick,
    // so the takeover is part of the deterministic simulation and a replay of the
    // match is still exact. From `at` the slot's input is empty and *known* — not
    // predicted — which is also what unblocks confirmation for a peer that is never
    // going to send another frame.
    //
    // Scheduling a tick that has already been simulated is normal: the arbiter
    // picks the last tick it had real input for, and a peer running ahead on
    // predictions rolls back to it.
    void scheduleAiTakeover(int slot, Tick at);
    Tick aiTakeoverTick(int slot) const;

    // And the way back, once the player has reconnected and caught up. Also agreed
    // on the control channel, also applied inside the tick loop, so a rollback
    // across the moment somebody rejoined replays it identically.
    void scheduleHumanResume(int slot, Tick at);
    Tick humanResumeTick(int slot) const;

    // Adopts a world someone else sent us — a rejoin, or a resync after a desync —
    // and continues from the tick it was taken at. The input rings are kept: they
    // hold the frames that arrived while the snapshot was in flight, which is
    // exactly what the catch-up needs.
    bool adoptSnapshot(const SimSnapshotState& state);

    // The most recent tick this peer has real input for on a slot, searching back no
    // further than the ring holds. The session uses it to answer "how long has this
    // player been silent" and to pick the tick the AI takes over on.
    Tick lastKnownTick(int slot) const;

    // What this peer believes a slot pressed on a tick. Used to flush a departing
    // player's final frames to everyone, and to tell the two kinds of desync apart:
    // same inputs and different states means the simulation is not deterministic,
    // different inputs means the driver was fed the wrong frame.
    InputFrame inputFor(int slot, Tick tick) const;
    bool isSlotKnown(int slot, Tick tick) const;

    // The first tick at or after `from` this peer has no input for. What a stalled
    // session is always actually waiting on, and far more use than the newest tick
    // known — a slot can hold a frame for a much later tick and still be missing the
    // one that matters.
    Tick firstMissing(int slot, Tick from) const;

    Tick currentTick() const { return sim_ ? sim_->currentTick() : 0; }

    // The earliest tick any peer could still contradict. Nothing before it will ever
    // be re-simulated, so it is what a snapshot ring is allowed to forget.
    Tick confirmedTick() const;

    // The simulation's state hash as it was at the start of a stored tick.
    //
    // This is how two peers are compared honestly. Comparing their *current* states
    // is meaningless — each is running ahead on predictions about the other, and
    // they are supposed to differ there. What must match is any tick both have
    // confirmed.
    //
    // The sim's own structured hash rather than a hash of the snapshot bytes: a
    // snapshot is memcpy'd component pools, so it carries whatever happens to be in
    // the padding between fields. Two peers in genuinely identical states can
    // produce different bytes, and hashing them reported a desync on tick 1 of a
    // session that had not yet diverged.
    bool snapshotHash(Tick tick, std::uint64_t& out) const;

    // The inputs that tick was actually simulated with, hashed. Pairs with
    // snapshotHash to tell the two kinds of desync apart: same inputs and
    // different states means the simulation is not deterministic, different inputs
    // means the driver delivered the wrong frame.
    bool snapshotInputHash(Tick tick, std::uint64_t& out) const;

    const RollbackStats& stats() const { return stats_; }
    void resetStats() { stats_ = RollbackStats{}; }

    // For the desync journal: the frame this slot's simulation actually used at
    // `tick`, and whether it was a known frame or still a prediction. Diagnostic
    // only — the journal wants what happened, including the guesses.
    bool journalInput(int slot, Tick tick, InputFrame& out, bool& known) const;
    const RollbackConfig& config() const { return config_; }

private:
    struct Snapshot {
        SimSnapshotState state;
        std::uint64_t hash = 0;   // the structured state hash, for peer comparison
        std::uint64_t inputHash = 0;
        Tick tick = 0;
        bool used = false;
    };

    void applyTakeovers(Tick tick);
    void takeSnapshot();
    bool restoreTo(Tick tick);
    void applyInputsFor(Tick tick);

    Simulation* sim_ = nullptr;
    RollbackConfig config_{};
    RollbackStats stats_{};

    std::array<InputRing, kMaxHumanSlots> inputs_{};

    // When each slot stops being a player. Past the end of a match by default, so
    // the common case is one comparison against a number that is never reached.
    std::array<Tick, kMaxHumanSlots> aiFrom_{};

    // When a slot goes back to its player. A slot is AI-played on tick t when
    // aiFrom_ <= t < humanFrom_, which reads oddly but is what lets both
    // transitions be part of the simulation instead of the netcode's private
    // bookkeeping.
    std::array<Tick, kMaxHumanSlots> humanFrom_{};
    std::vector<Snapshot> history_;

    // The earliest tick known to be wrong. Set when a remote frame contradicts a
    // prediction; cleared once we have re-simulated past it.
    Tick dirtyFrom_ = 0;
    bool dirty_ = false;
};

}  // namespace fb
