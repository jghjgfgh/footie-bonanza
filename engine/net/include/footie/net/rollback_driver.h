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

    // Input from a remote peer, for the tick they pressed it on. Late is normal;
    // out of order is normal; duplicated is normal, because the transport sends the
    // last eight frames in every packet.
    void submitRemote(int slot, Tick tick, const InputFrame& frame);

    // Advances one tick, rolling back first if anything that arrived contradicted a
    // prediction. Returns false when the driver stalled instead of advancing.
    bool advance();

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

private:
    struct Snapshot {
        SimSnapshotState state;
        std::uint64_t hash = 0;   // the structured state hash, for peer comparison
        std::uint64_t inputHash = 0;
        Tick tick = 0;
        bool used = false;
    };

    void takeSnapshot();
    bool restoreTo(Tick tick);
    void applyInputsFor(Tick tick);

    Simulation* sim_ = nullptr;
    RollbackConfig config_{};
    RollbackStats stats_{};

    std::array<InputRing, kMaxHumanSlots> inputs_{};
    std::vector<Snapshot> history_;

    // The earliest tick known to be wrong. Set when a remote frame contradicts a
    // prediction; cleared once we have re-simulated past it.
    Tick dirtyFrom_ = 0;
    bool dirty_ = false;
};

}  // namespace fb
