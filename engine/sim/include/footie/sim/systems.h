#pragma once

// Simulation systems (DESIGN.md 3.3).
//
// Each system is a free function over the World. They are invoked in one fixed
// order by Simulation::tick(); see simulation.cpp, where that order is written
// out literally so it can be read and reviewed in one place.
//
// Systems marked "Phase N" are declared now to lock the ordering in from the
// start — inserting a system into an existing order later is how tick-order
// bugs get introduced. Their Phase 1 bodies are empty.

namespace fb {

class World;

void sysInputCollect(World& w);      // 1  latch device input into CPlayerInput
void sysRules(World& w);             // 2  match-phase FSM                    (Phase 4)
void sysAI(World& w);                // 3  AI decisions -> CPlayerInput       (Phase 4)
void sysCharState(World& w);         // 4  character state machine            (Phase 2)
void sysMovement(World& w);          // 5  kinematic controllers, displacement
void sysCombat(World& w);            // 6  tackle hitboxes, knockback         (Phase 3)
void sysBallControl(World& w);       // 7  possession magnet, trajectories    (Phase 2)
void sysJoltStep(World& w);          // 8  physics world update               (Phase 2)
void sysBallTransitions(World& w);   // 9  post-physics capture/steal         (Phase 2)
void sysKeeper(World& w);            // 10 keeper brain + save resolution     (Phase 4)
void sysItemsHazards(World& w);      // 11 pickups, item use, hazard phases   (Phase 6)
void sysStatus(World& w);            // 12 tick down stuns, i-frames, lifetimes
void sysScriptTick(World& w);        // 13 mod per-tick callbacks under budget(Phase 6)
void sysEventDispatch(World& w);     // 14 deliver this tick's events
void sysPlayerSwitching(World& w);   // 15 manual + automatic control handover
void sysSnapshot(World& w);          // 16 publish the render snapshot

// Hands a slot's character back to the AI (DESIGN.md 3.7, disconnect handling).
//
// Simulation state, not presentation: who is human-controlled changes what the AI
// system does, so online it must happen on the same tick for everyone. The netcode
// therefore applies it from inside the tick loop at an agreed tick rather than the
// moment a socket closes, and a rollback across that tick re-applies it.
void releaseHumanSlot(World& w, int slot);

// Gives it back, at the tick everyone agreed the player returns (DESIGN.md 3.7).
void resumeHumanSlot(World& w, int slot);

}  // namespace fb
