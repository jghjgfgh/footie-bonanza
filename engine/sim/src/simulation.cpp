#include "footie/sim/simulation.h"

#include "footie/sim/systems.h"

namespace fb {

void Simulation::tick() {
    // Stamp the bus so every event emitted this tick carries the right tick
    // index and a per-tick sequence number. Phase 8 uses that pair to dedupe
    // presentation effects across rollback re-simulation (DESIGN.md 3.7).
    world_.bus.setCurrentTick(world_.tick);

    // THE TICK ORDER (DESIGN.md 3.3). Determinism depends on this being fixed;
    // reordering these lines changes gameplay and invalidates every recorded
    // replay. Do not reorder without updating the design document and
    // regenerating the determinism fixtures.
    sysInputCollect(world_);      //  1
    sysRules(world_);             //  2
    sysAI(world_);                //  3
    sysCharState(world_);         //  4
    sysMovement(world_);          //  5
    sysCombat(world_);            //  6
    sysBallControl(world_);       //  7
    sysJoltStep(world_);          //  8
    sysBallTransitions(world_);   //  9
    sysKeeper(world_);            // 10
    sysItemsHazards(world_);      // 11
    sysStatus(world_);            // 12
    sysScriptTick(world_);        // 13
    sysEventDispatch(world_);     // 14
    // After dispatch so it sees this tick's OnPass; before the snapshot so the
    // handover is visible on the same frame (DESIGN.md 3.6).
    sysPlayerSwitching(world_);   // 15
    sysSnapshot(world_);          // 16

    ++world_.tick;
}

}  // namespace fb
