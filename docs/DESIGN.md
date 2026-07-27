# Footie Bonanza — Technical Design Document

A 3D arcade soccer game in the style of Super Mario Strikers (GameCube): 5v5 arena
soccer with tackling, powerups, charged super shots, arena hazards, and heavy
game-feel. Headline feature: a Lua-based modding framework through which the base
game's own content is implemented.

**Status:** Design. No code exists yet. Companion document: `IMPLEMENTATION_PLAN.md`.

---

## 0. Assumptions

Stated up front per the brief; each is revisitable but the design below depends on them.

1. **Multiplayer means both local (couch) and online.** Locally: 1–4 human players
   on any mix of gamepads and keyboard, in any split across the two teams (co-op vs
   AI, head-to-head, 2v2, 3v1…); AI fills all remaining field slots plus both
   keepers. Full controller support — enumeration, press-to-join assignment,
   hot-plug, data-driven bindings — is a hard requirement (§3.6). Online: up to 4
   humans per session (1v1 through 2v2; mixed couch+online works because input
   slots are device-agnostic), via rollback netcode over the deterministic sim
   (§3.7). The vertical slice (plan Phases 1–7) is local-complete; online ships as
   its own milestone (plan Phase 8) because it depends on determinism and snapshot
   machinery those phases harden — but its requirements (snapshot/restore,
   trivially-copyable components, the mod state contract §6.10) are imposed on the
   codebase from Phase 2, precisely so Phase 8 is an integration, not a rewrite.
2. **"5v5" means 4 field players + 1 keeper per team**, Strikers-style. The keeper is
   AI-only and not directly controllable (a human can call the keeper to charge out,
   but never takes stick control of them).
3. **Matches are two halves of a configurable length (default 3:00), golden-goal
   overtime on a draw.** No fouls, no offsides, no out-of-bounds — the arena is fully
   walled with an electrified fence.
4. **Default team = 1 captain (the "leader") + 3 sidekicks + 1 keeper.** The captain
   is always a field player — never the keeper. Captains and sidekicks are both
   "characters" to the engine; a captain is simply a character whose definition
   includes a Super Strike, and both come through the same mod API. The engine does
   **not** hard-code "exactly one captain per team": Super Strike capability is
   per-character, and team *presets* (§6.5) may field up to 4 captains —
   Strikers-Super-Team-style; the first-party roster ships an all-captain robot
   squad (§6.8). The one-captain rule is a default of the team-select draft flow,
   not a sim invariant.
5. **Single shared screen, single camera.** No split-screen in the slice.
6. **Content mods are trusted-ish but buggy.** The sandbox exists to contain crashes,
   infinite loops, and accidental filesystem access — not to defeat a determined
   attacker. We do not promise security against malicious native code (there is none;
   mods are Lua-only) but we do promise a buggy mod cannot freeze or crash the game.
7. **Determinism is load-bearing, not aspirational**: identical input sequence +
   seed produces an identical simulation — online play (§3.7) is built directly on
   it. Same-build/same-platform determinism is a hard requirement. Cross-platform
   (Windows↔Linux) bit-determinism is CI-tracked from Phase 2 and required only for
   *cross-play*: if it cannot be held in practice, online restricts to same-platform
   sessions — cross-play is the fallback casualty, never online itself.
8. **Art will be placeholder for a long time** (capsules, cubes, a marketplace rig or
   two). The asset pipeline is designed now; production art is out of scope.
9. **English-only, no localization plumbing** in the slice (strings live in Lua tables,
   so retrofitting is straightforward).

---

## 1. Goals and Non-Goals

**Goals**

- A match of arcade soccer that *feels* like Strikers: weighty tackles, magnetized
  ball control, readable charge-shot drama, constant juice.
- A modding framework good enough that we ship our own items, hazards, roster, and
  arenas through it (dogfooding is a hard requirement, not a slogan).
- A deterministic fixed-tick simulation that directly powers online rollback
  multiplayer (§3.7) and replays.
- Online play for up to 4 humans that preserves the game's feel (rollback, not
  input-delay lockstep), including with mods enabled on both sides.

**Non-Goals (for now)**

Matchmaking/lobby services, NAT-traversal relays, dedicated servers, spectator mode,
console ports, in-game editors, character customization, ranked/meta progression,
split-screen. See `IMPLEMENTATION_PLAN.md` §"Deliberately not building".

---

## 2. Technology Stack and Dependency Management

| Concern | Choice |
|---|---|
| Language / build | C++20, CMake ≥ 3.25, MSVC + Clang/GCC, Windows + Linux |
| Window/render/input/audio | raylib |
| Skeletal animation | ozz-animation (runtime); `gltf2ozz` as an offline import tool |
| Physics | Jolt Physics |
| ECS | EnTT |
| Scripting | Lua 5.4 via sol2 (LuaJIT-swappable, see §6.9) |
| Model format | glTF 2.0, loaded at runtime via **cgltf** (not assimp) |
| Content data | Lua tables (mod manifests, character stats, tuning) |
| Networking (online) | ENet — UDP transport for the rollback session layer (§3.7) |
| Tests | doctest + custom headless-sim harness |

### 2.1 Dependency management: vcpkg (manifest mode)

**Decision: vcpkg, not FetchContent.** Rationale:

- Every dependency we need has a maintained vcpkg port: `raylib`, `entt`, `joltphysics`,
  `sol2`, `lua`, `cgltf`, `ozz-animation`, `enet`, `doctest`.
- **Binary caching.** Jolt and ozz are slow to compile; FetchContent rebuilds them on
  every clean configure of every checkout and every CI job. vcpkg's binary cache makes
  clean builds cheap, which matters for a two-platform CI matrix.
- Manifest mode (`vcpkg.json` in-repo) pins versions via a builtin-baseline commit, so
  builds are reproducible without vendoring source.
- One escape hatch: if we need a patched dependency (most likely ozz, for tooling), we
  add an **overlay port** in `tools/vcpkg-overlays/` rather than switching systems.

Jolt must be built with `JPH_CROSS_PLATFORM_DETERMINISTIC` and identical feature flags
on both platforms (set via vcpkg port features / overlay if needed) — see §3.5.

`gltf2ozz` (ozz's offline glTF importer) is a *host tool*, not a runtime dependency: we
build it once from the ozz repo in `tools/` and invoke it from the asset pipeline
(§7.3). It never ships.

---

## 3. Architecture

### 3.1 Core loop: fixed 60 Hz simulation, interpolated rendering

```
                 ┌─────────────────────────────────────────────┐
 real time ──▶   │ accumulator += frameDt * timeScale          │
                 │ while (accumulator >= TICK_DT):  // 1/60 s  │
                 │     simulate_tick(inputs)        // pure    │
                 │     accumulator -= TICK_DT                  │
                 │ alpha = accumulator / TICK_DT               │
                 │ present(alpha)                   // render  │
                 └─────────────────────────────────────────────┘
```

- `TICK_DT = 1/60 s`, hard-coded into the sim. **No sim code ever sees frame delta
  time.** Anything that needs time counts ticks (`u64 tickIndex`) or tick counters.
- A spiral-of-death clamp: at most 5 catch-up ticks per frame; beyond that we drop
  accumulated time (the game visibly slows rather than locking up).
- `timeScale` lives in the *outer loop*, not the sim. Slow-mo on a Super Strike is
  implemented by scaling how fast real time feeds the accumulator. The sim still
  executes the same tick sequence — determinism is about the tick sequence, not wall
  time — so slow-mo/pause are presentation-safe (§7.2). Hitstop, by contrast, *does*
  affect gameplay and is therefore a sim-side mechanic (§4.3.4).
- Rendering interpolates between the previous and current tick's transform snapshot
  using `alpha`.
- The same outer-loop scaling gives a **held slow-motion for practice** (F8 cycles
  1.0 / 0.5 / 0.25 / 0.1 / 0.05). It composes with the juice dips rather than
  replacing them, and because it only changes how fast real time feeds the
  accumulator, the world runs slowly while rendering stays at full frame rate —
  which is what makes a Super Strike meter practisable at 10% speed instead of
  guessable. It cannot desync anything, by the same argument as slow-mo.

### 3.2 Layer separation

Three layers with a one-way data flow: **Simulation → Events/Snapshots → Presentation**,
and **Scripting** hosted inside both with different capabilities.

| Layer | Owns | May read | May write |
|---|---|---|---|
| **Simulation** (`sim` lib) | EnTT registry (sim components), Jolt world, rules FSM, AI, sim-side Lua callbacks | Player inputs, seeded RNG | Sim state, sim event queue |
| **Presentation** (`render`/`anim`/`audio`/`ui` libs) | Models, ozz skeletons, particles, camera, HUD, presentation Lua callbacks (HUD draw) | Sim snapshots (read-only), drained event queue | Its own state only. **Never writes sim state.** |
| **Scripting host** (`script` lib) | Lua VMs, sandboxes, budgets, mod registry | Depends on which layer invoked it | Sim-side callbacks mutate sim *through the curated API only*; presentation callbacks can only draw/play |

Enforcement is structural, not honor-system: the presentation layer receives a
`const SimSnapshot&` and the drained `std::vector<SimEvent>` for the frame — it never
holds a non-const reference to the registry. Sim-side Lua never receives pointers or
raw entity access, only opaque handles resolved by the API layer (§6.4).

The sim is buildable and runnable **headless** (no raylib linked) — this is the basis
of determinism tests and CI (§7.4).

### 3.3 ECS design (EnTT)

One `entt::registry` for the simulation; presentation-only state lives in a *second*
registry (or plain structs) keyed by sim entity where needed, so a headless build
simply doesn't compile the presentation components.

**Sim components** (exhaustive for the slice):

| Component | Fields (abridged) | Notes |
|---|---|---|
| `CTransform` | `pos: Vec3`, `rot: Quat` | Authoritative sim pose |
| `CVelocity` | `linear: Vec3` | Kinematic bodies only; free ball's velocity lives in Jolt |
| `CCharController` | `joltCharId`, `moveSpeed`, `sprintSpeed`, `accel`, `turnRate` | Wraps `JPH::CharacterVirtual` |
| `CCharState` | `state: EState`, `ticksInState`, `stateArg` | The FSM in §4.2 |
| `CPlayerInput` | `move: Vec2`, buttons (pressed/held/released bitmasks), `chargeHeldTicks` | Written by input system *or* AI — downstream systems can't tell the difference |
| `CTeam` | `team: 0/1`, `role: Keeper/Defender/Mid/Striker`, `rosterSlot` | |
| `CStats` | `speed, power, defense, chargeRate, mass` (0–10 scale) | From character definition (mod content) |
| `CBall` | `mode: EBallMode`, `carrier: entity`, `trajectory: TrajectoryDef`, `trajTick`, `perfect: bool` | §4.1, §4.5 |
| `CPossession` | `captureRadius`, `captureCone`, `dribbleOffset`, `lastTouchTeam` | On characters |
| `CTackleHitbox` | `activeFromTick, activeToTick`, `halfExtents`, `knockback`, `stunTicks` | Spawned during tackle active frames |
| `CStun` | `remainingTicks`, `kind: Soft/Knockdown/FenceSlam` | Presence = stunned |
| `CIFrames` | `remainingTicks` | Presence = invulnerable to tackles |
| `CStatusEffects` | small vector of `{statusId, remainingTicks, sourceModId, params}` | Generic (frozen, giant, speed-boost…) — the mod-facing status system |
| `CChargeMeter` | `charge: 0..1`, `stage: EChargeStage`, `meterCursor` | §4.4 |
| `CKeeper` | `homePos`, `brainState`, `diveCooldown`, `superMeterPenalty` | §4.6 |
| `CAIBrain` | `zone: AABB`, `ballOffset: Vec2`, `utilityTimerTicks`, `currentAction`, `difficulty` | §4.8 |
| `CItemHolder` | `heldItemDefId`, `charges` | |
| `CItemPickup` | `itemDefId`, `despawnTick` | Floating pickup entities |
| `CHazard` | `hazardDefId`, `phase`, `phaseTick` | Instance of a mod-defined hazard |
| `CRigidBody` | `joltBodyId` | Free ball, item projectiles, debris that matters to gameplay |
| `CLifetime` | `despawnTick` | |
| `CHitstop` | `remainingTicks` | Entity-scoped freeze; systems skip frozen entities (§4.3.4) |
| `CModOwned` | `modId` | Everything a mod spawns is tagged; enables cleanup on reload/disable |

**Presentation components** (never in headless builds): `PRenderModel`,
`PSkeleton` (ozz instance), `PAnimSM` (animation state machine, §7.3),
`PInterp` (prev/curr transform pair), `PParticleEmitter`, `PAudioEmitter`,
`PShadowBlob`.

**System order within a tick** (fixed; determinism demands a stable order):

```
 1. SysInputCollect      – latch buffered device input into CPlayerInput (human slots)
 2. SysRules             – match-phase FSM; may gate everything below (§4.7)
 3. SysAI                – decisions → writes CPlayerInput for AI slots (§4.8)
 4. SysCharState         – input + current state → state transitions (§4.2)
 5. SysMovement          – CharacterVirtual updates, kinematic displacement arcs
 6. SysCombat            – tackle hitbox sweeps, hit resolution, knockback, fence slams (§4.3)
 7. SysBallControl       – possession magnet, dribble follow, trajectory stepping (§4.1)
 8. SysJoltStep          – Jolt world update (free ball, projectiles, queries)
 9. SysBallTransitions   – post-physics capture/steal/deflection checks; mode changes
10. SysKeeper            – keeper brain + save resolution (§4.6)
11. SysItemsHazards      – pickups, item use, hazard phases → mod callbacks (sim-side Lua)
12. SysStatus            – tick down stuns, i-frames, statuses, hitstop, lifetimes
13. SysScriptTick        – mod per-tick callbacks under budget (§6.6)
14. SysEventDispatch     – deliver this tick's sim events to sim-side subscribers
                           (rules layer + mods), in deterministic order
15. SysPlayerSwitching   – manual and automatic control handover (§3.6); runs after
                           dispatch so it can react to this tick's OnPass, and
                           before the snapshot so the change is visible this frame
16. SysSnapshot          – copy CTransform (+ anim-relevant state) into the render
                           snapshot ring buffer; move remaining events to the
                           presentation queue
```

Iteration-order determinism: EnTT iteration order depends on the sequence of
create/destroy/emplace operations, which is itself deterministic given deterministic
code — but it is fragile under refactoring. Rule: **any system whose per-entity effects
can interact (combat resolution, possession contests) first collects candidates, sorts
by entity id, then resolves.** Cheap insurance, testable (§7.4).

### 3.4 Engine event bus

One event system, two consumption lanes:

- **Sim lane (synchronous, deterministic):** events emitted during a tick are delivered
  at step 14 to sim-side subscribers (rules layer, mods) *in emission order*, with
  subscriber order = registration order (mods register in load order → deterministic).
  Handlers may emit further events; the queue drains to a bounded depth (8 cascades,
  then error + drop, so mod loops can't hang the tick).
- **Presentation lane (asynchronous, same frame):** after the tick(s), the frame's
  events are handed read-only to presentation systems (juice, audio, HUD) and
  presentation-side mod callbacks. Presentation cannot emit sim events.

Events are plain structs in a `std::variant` (no inheritance, no allocation in the
common path). Payload entity references are `entt::entity` in C++, opaque handles in Lua.

**Event catalog** (v1 — the modding API's `api_version` gates additions):

| Event | Payload | Emitted by |
|---|---|---|
| `OnMatchStart` | `arenaId, teams[2]{characters, captain}` | Rules |
| `OnMatchEnd` | `score[2], winnerTeam, wasGoldenGoal` | Rules |
| `OnPeriodStart` / `OnPeriodEnd` | `period (1,2,OT)` | Rules |
| `OnKickoff` | `takingTeam, tick` | Rules |
| `OnClockExpired` | `period` | Rules |
| `OnGoldenGoalStart` | — | Rules |
| `OnGoal` | `scoringTeam, scorer, assister?, shotKind (Normal/Charged/Super), shotSpeed` | Ball/goal trigger |
| `OnBallTouch` | `player, prevToucher?, ballMode` | Ball control |
| `OnPossessionChange` | `newCarrier?, prevCarrier?, reason (Trap/Steal/Pickup/Loose)` | Ball control |
| `OnPass` | `passer, targetPlayer?, kind (Ground/Lob), aimPos, perfect` | Char state |
| `OnPassComplete` | `passer, receiver, wasOneTimer` | Ball control |
| `OnPassIntercepted` | `passer, interceptor` | Ball control |
| `OnShot` | `shooter, kind (Normal/Charged/Super/OneTimer), charge (0..1), aimPos, perfect` | Char state |
| `OnPerfectPassWindow` | `player, expiresTick` | Ball control |
| `OnPerfectPass` | `passer, receiver` | Ball control |
| `OnShotResolved` | `shooter, outcome (Goal/Save/Parry/Miss/Blocked), keeper?` | Keeper/goal |
| `OnChargeStart` / `OnChargeRelease` | `player, charge` | Char state |
| `OnSuperStrikeStart` | `shooter, characterId` | Char state |
| `OnSuperStrikeMeter` | `shooter, cursorResult (Perfect/Good/Ok/Fail), orbCount` | Super system |
| `OnTackle` | `tackler, kind (Lunge/Slide), hit: bool, victim?` | Combat |
| `OnKnockdown` | `victim, source (player/hazard/item id), stunTicks` | Combat/Status |
| `OnFenceSlam` | `victim, slammer?, fenceSegment` | Combat |
| `OnGetUp` | `player` | Char state |
| `OnDodge` | `player, dodgedTackler?` | Char state |
| `OnSave` / `OnParry` | `keeper, shooter, shotKind` | Keeper |
| `OnOffBallTackle` | `tackler, victim, awardedTeam` | Combat |
| `OnItemSpawn` | `pickupEntity, itemDefId, pos` | Items |
| `OnItemPickup` | `player, itemDefId` | Items |
| `OnItemUse` | `player, itemDefId, aimPos?` | Items |
| `OnHazardActivate` / `OnHazardDeactivate` | `hazardEntity, hazardDefId` | Hazards |
| `OnHazardHit` | `hazardEntity, victim, hazardDefId` | Hazards |
| `OnStatusApplied` / `OnStatusExpired` | `target, statusId, sourceModId` | Status |
| `OnHitstop` | `entities[], ticks` | Combat (presentation uses this for shake pairing) |

Presentation-only notifications (not in the sim lane): `OnCameraShakeRequested`,
`OnHudMessage` — emitted *by* presentation/mod-presentation code for other
presentation systems.

### 3.5 Determinism charter

Rules every contributor (and the mod API) must obey — enforced by tests, not vigilance:

1. Fixed tick, integer tick counting. No `float dt` parameters anywhere in `sim/`.
2. **One PRNG**: a `Pcg32` owned by the sim, seeded at match start. All randomness —
   AI noise, keeper save rolls, item spawn tables, *and Lua* `strikers.rng` — draws
   from streams split off this seed (one substream per consumer category, so adding a
   mod doesn't shift AI rolls). `math.random` is removed from the sandbox.
3. No wall clock, no frame rate, no pointer-order iteration in sim code. Sort before
   resolving cross-entity interactions (§3.3).
4. Jolt: compiled with `JPH_CROSS_PLATFORM_DETERMINISTIC`, fixed update of exactly
   `TICK_DT`, single collision step, deterministic body-creation order (bodies created
   in entity-id order at arena load). `CharacterVirtual` is not a body, so every
   controller must be registered with a shared `CharacterVsCharacterCollision` —
   without it players pass straight through one another and there is no such thing as
   being blocked off or shielding the ball.
5. Floating point: same compiler flags per platform (`/fp:precise`, `-ffp-contract=off`
   on the sim library); no `-ffast-math` in `sim/` ever.
6. Lua: sim-side scripts get no `os`, no `io`, no `math.random`; table iteration order
   is avoided in the API design (API returns arrays, not hash tables, wherever order
   matters). Mods execute in load order (deterministic).
7. Every sim event, input, and RNG draw is loggable: the headless harness can record
   `(tick, inputs)` and replay them, then compare a rolling `XXH64` hash of
   `(CTransform, CBall, CCharState, score, rngState)` per tick (§7.4).

### 3.6 Input, controllers, and local multiplayer

Local multiplayer is first-class: 1–4 humans, any split across the two teams.

- **Device layer (`core/input`):** enumerates all connected raylib gamepads plus the
  keyboard as uniform `InputDevice`s. A per-frame poll latches raw state;
  `SysInputCollect` maps *assigned* devices to player slots and writes
  `CPlayerInput`. Downstream sim code never knows what a gamepad is — AI writes the
  same component (§3.3), which is also why recorded inputs replay identically
  regardless of the device that produced them.
- **Assignment:** match setup runs a press-A/Enter-to-join flow that binds a device
  to a human slot and a team side. Any split is legal (4 co-op vs AI, 2v2, 3v1).
  Assignments persist for the session. The keyboard counts as one device.
- **Hot-plug:** a controller disconnect mid-match auto-pauses with a
  reconnect/reassign prompt; reconnection restores the binding by device GUID.
  Pause is outer-loop `timeScale = 0` (§3.1), so replays and determinism are
  untouched by disconnect churn.
- **Bindings:** data-driven per device type in `tuning/input.lua` — action map for
  move / sprint / pass / lob / shoot-charge / tackle / dodge / use-item / switch /
  call-keeper — hot-reloadable like all tuning. Dead zones and stick response
  curves live there too; the sim consumes only the processed stick vector, so
  device quirks stay out of the determinism domain (recorded inputs are
  post-processed values). A rebinding UI is out of slice scope; editing the file is
  the supported path.
- **Player switching with multiple humans per team:** each human has an independent
  switch cursor. Pressing switch claims the nearest *unclaimed* AI teammate
  (scored ball-relative, ties by entity id — deterministic). Two humans can never
  own the same character; keepers are never claimable (assumption 2).

- **Auto-switch (per-human setting, three modes).** Manual switching alone makes
  the game's central team-play mechanic unreachable for a solo player: pass to an
  AI teammate and you are not controlling the receiver, so you cannot hit the
  one-timer, so Perfect Passes (§4.5) only ever pay off in couch co-op. Auto-switch
  is what connects the passing game to the finishing game for one player.

  | Mode | Behaviour |
  |---|---|
  | `Off` | Manual switch button only. |
  | `OnPass` (default) | Control follows a pass to its intended receiver. |
  | `Full` | As `OnPass`, plus switching to the best defensive candidate on losing possession. |

  **Switch at release, not at reception.** The handover happens when the pass is
  launched, not when the ball arrives. Switching on arrival would hand over a
  character who is already committed and make one-timers a reflex test rather
  than a readable action; switching early lets the player line the finish up and
  have the shot button already held. The passer's character reverts to AI for
  the flight.

  The receiver does **not** become free to run. They enter `Receiving` (§4.2) and
  hold the spot the pass was aimed at, because the trajectory was solved to where
  they stood at release — a receiver who runs simply moves out of their own pass.
  What the player gets during the flight is the finish: facing, aim, and a
  one-timer press primed for the moment it lands.

  Rules that keep it from being annoying:
  - Only the *passer's own* cursor follows the ball. A teammate already claimed by
    another human is never taken from them, and in that case no switch happens —
    couch play must never yank a character out from under someone.
  - A pass into space (no resolved receiver, §4.8 pass targeting) does not switch.
  - On interception, `OnPass` reverts control to the passer; `Full` switches to the
    best defensive candidate instead.
  - **Switching stays available while play is frozen.** Kickoff countdowns,
    celebrations and half time all block movement and actions, but choosing which
    player you control is not a gameplay action — and the countdown is exactly
    when you want to choose. Freezing input wholesale left the player stuck with
    whoever the formation reset happened to hand them.
  - Auto-switch is **not** deferred by the passer's committed state. Passing puts
    the passer into `Pass`/`Lob`, so deferring on "mid-action" would block every
    auto-switch there is. The passer plays their release animation out under AI
    while control has already moved on. (Deferral still applies to *manual*
    switching, which has no such self-cancelling relationship.)
  - Releasing a character clears its input frame and buffer. Otherwise the
    character keeps acting on the last input the human gave it — a player who was
    sprinting when they passed would sprint away forever.
  - The receiving character's held-button mask is **seeded with what the player
    is physically holding**, not zeroed. Zeroing it makes the next tick's edge
    detection read every held button as a fresh press, so handover manufactures
    phantom input — which is how charging a shot and then passing ended up firing
    a shot from the receiver.

  **Determinism:** switching moves `CHumanControlled` between entities, so it is
  simulation state, not a UI convenience. It is driven off `OnPass` in the sim lane
  and resolves deterministically (claimed-cursor checks, then entity id), which
  keeps it replay- and rollback-safe. The mode itself is per-human match setup,
  hashed into the Phase 8 parity handshake alongside tuning.

### 3.7 Online multiplayer: rollback over the deterministic sim

GGPO-style rollback. Every client runs the full deterministic sim; **only inputs
cross the wire** — there is no server authority because there is no server: the sim
is replicated, not served.

- **Session model:** 2–4 humans (1v1 through 2v2), P2P full-mesh input exchange.
  One peer is *arbiter* for bookkeeping only (join order, slot assignment,
  AI-takeover timing) — never for sim outcomes. Mixed couch+online falls out of the
  input-slot model (§3.6): a peer may contribute two local players' inputs.
- **Transport:** ENet (UDP). Inputs go unreliable-redundant — every packet carries
  the last 8 input frames, so a lost packet costs nothing unless 8 in a row drop.
  Handshake, state hashes, and control messages use a reliable channel. First cut
  connects by direct IP / LAN discovery; matchmaking and NAT relays are deferred.
- **Timing:** default online input delay 2 ticks; prediction = repeat last received
  input; rollback window capped at 8 ticks (~133 ms) — past the cap the sim stalls
  with a connection indicator rather than mispredicting further. GGPO-style frame
  advantage exchange keeps either peer from running sustained ahead.
- **Snapshot/restore** (the tax the whole codebase pays, imposed from Phase 2):
  - Every sim component is trivially copyable (fixed-capacity inline vectors, no
    heap indirection — `static_assert`ed), so a registry snapshot is a
    memcpy-per-pool.
  - Jolt state via `SaveState`/`RestoreState` (StateRecorder — built for exactly
    this use).
  - RNG streams, rules FSM, event sequence counters: POD.
  - Mod sim state: confined to host-owned `strikers.state` (§6.10) — snapshot is a
    bounded copy; Lua VMs themselves are never snapshotted.
  - Budgets: full snapshot < 0.5 ms; restore + 8-tick resim < 6 ms. Snapshots run
    every tick online, and the same machinery backs the save/restore determinism
    test (§7.4), so it is CI-exercised years before a real packet touches it.
- **Events under rollback:** re-simulated ticks re-emit their events. The
  presentation lane dedupes by `(tick, per-tick seq)` — already-fired pairs don't
  refire; effects fired for ticks that got rolled back were speculative, which is
  standard rollback behavior and rare inside an 8-tick window. Sim-lane subscribers
  (rules, mods) simply re-run — they are part of the deterministic sim.
- **Timescale online:** slow-mo curves are a pure function of sim events, so all
  peers derive identical tick pacing (§3.1). Free pause doesn't exist online; pause
  is a vote encoded in the input stream, taking effect at an agreed tick.
- **Parity handshake:** on connect, peers exchange build version, platform, and a
  content hash covering the enabled mod set (ids + versions + script hashes) and
  tuning files. Any mismatch refuses the session with a readable diff ("they have
  crazy-bombs 1.2.0, you have 1.1.0"). Cross-play Windows↔Linux is gated on the
  cross-platform determinism suite actually passing (assumption 7).
- **Desync safety net:** peers exchange the rolling state hash every 60 ticks.
  Mismatch → one resync attempt (full snapshot transfer from the lowest peer id);
  a second mismatch ends the match and dumps both sides' journals for diagnosis.
- **Disconnect:** 10 s rejoin window — the slot stalls briefly, then flips to AI at
  a tick agreed on the control channel (recorded as an input-stream event, so
  replays remain exact). Rejoin = snapshot transfer + resim catch-up.
- **Replays/spectators:** a replay is `(seed, content hash, input stream)` — the
  determinism harness format. A spectator is a replay with ~1 s delay; UI deferred.

---

## 4. Match Simulation

### 4.1 Hybrid ball model

The ball is one entity that changes *control mode*. Jolt owns it only when it's free.

**`EBallMode` state machine:**

```
            trap/steal/pickup                 pass input
   ┌──────┐ ──────────────────▶  ┌─────────┐ ───────────▶ ┌───────────────┐
   │ FREE │                      │ CARRIED │              │ PASS_IN_FLIGHT│
   └──────┘ ◀────────────────── └─────────┘ ◀──────────── └───────────────┘
     ▲  ▲      tackle knocks loose,   │            receiver traps
     │  │      carrier stunned         │ shoot input
     │  │                              ▼
     │  │                        ┌───────────────┐
     │  └──── deflection/parry── │ SHOT_IN_FLIGHT│
     │                           └───────────────┘
     └─────────── keeper parry / miss hits fence ──┘
                  (keeper catch → keeper CARRIED)
```

| Mode | Physics | Description |
|---|---|---|
| `Free` | **Jolt dynamic body** (sphere, high restitution vs fence, tuned rolling friction) | Bounces, rolls, deflects. The only mode where Jolt integrates the ball. |
| `Carried` | Kinematic; Jolt body set to sensor | Ball glued to a dribble offset in front of the carrier with spring-damper smoothing (position magnetism, purely cosmetic wobble — the *authoritative* position is the offset). |
| `PassInFlight` | Kinematic, analytic trajectory | Ground pass: constant-speed segment with slight ease-out. Lob: ballistic arc solved for (start, target, apex height, arrival tick). |
| `ShotInFlight` | Kinematic, analytic trajectory | Straight or curved (quadratic Bézier) path solved for target point in goal plane + flight time from shot power. Super Strikes use authored trajectory + timing from the meter result. |

**Scripted-flight collision:** while kinematic, each tick the ball performs a **Jolt
shape sweep** from its previous to next trajectory position. Sweep hits are classified:

- **Intended receiver** inside trap window → `Carried` (receiver), emit
  `OnPassComplete`, `OnPossessionChange`, `OnBallTouch`.
- **Other player** → interception check: defender needs facing cone + `defense` stat
  roll vs pass speed; success → `Carried` (interceptor) + `OnPassIntercepted`; failure
  → deflect: hand the ball to Jolt (`Free`) with a velocity derived from the incoming
  trajectory direction reflected off the body, damped by 40%.
- **Keeper** (shots only) → keeper resolution (§4.6) *before* the goal plane.
- **Fence/geometry** → `Free` with reflected velocity (Jolt takes over on the bounce).
- **Goal trigger plane** → `OnGoal` path via rules.

**Magnetized possession (capture):** when the ball is `Free` or an unclaimed
`PassInFlight`, each character tests: ball within `captureRadius` (≈1.2 m, stat-scaled),
within a 120° frontal cone, relative speed under a trap threshold (higher `defense`/trap
stat raises the threshold). Success → short `Trapping` state (6 ticks) during which the
ball lerps to the dribble offset, then `Carried`. Multiple simultaneous claimants:
sort by (distance, entity id) and take the first — deterministic.

**Transition mechanics (physical ↔ scripted):** entering a kinematic mode disables the
Jolt body (sensor + kinematic flags); returning to `Free` teleports the Jolt body to the
ball's current sim transform, sets its velocity explicitly, and re-enables simulation.
The velocity at handoff is always *derived from the scripted trajectory's instantaneous
derivative* so there is never a visible hitch in ball motion.

### 4.2 Character controller and state machine

Characters are **`JPH::CharacterVirtual`** (kinematic character controllers) — never
dynamic bodies. All movement, knockback, and displacement arcs are explicit code; Jolt
provides collide-and-slide vs arena geometry and other characters.

**`EState` enumeration and transitions:**

| State | Enter from | Exits to | Notes |
|---|---|---|---|
| `Idle` | any grounded neutral | `Run`, `Charge`, `Pass`, actions | |
| `Run` | stick input | `Sprint`, `Dodge`, `TackleLunge`, `SlideTackle`, `Pass`, `Shoot`, `Charge`, `Trapping` | Base locomotion; speed from `CStats.speed` |
| `Sprint` | hold sprint w/ stamina | `Run` (release/empty), `Dodge` | Carrier sprints slower than chasers (rubber-band pressure, Strikers-style) |
| `Dodge` | dodge input in `Run/Sprint` | `Run` | 18-tick burst sidestep; grants `CIFrames` (10 ticks) vs tackles; carrier keeps ball |
| `TackleHeavy` | heavy input (L / B), no ball | `Recover` | 38 ticks: 8 windup, 8 active (hitbox), 22 recovery; lunges forward for 9 ticks at dodge speed then plants; always knocks the victim down, ball spills loose |
| `SlideTackle` | slide input (O / d-pad up), no ball | `Recover` (whiff) or `GetUp` | Longer reach, travels throughout, steals the ball cleanly on contact and only staggers; 30-tick whiff recovery on the floor |
| `Receiving` | a pass is played to this player | `Trapping` / `Idle` | Holds position for the whole flight. A pass is solved to where the receiver stood at release, so a receiver who runs moves out of their own pass; movement is scaled by `receiving_move_scale` (0 by default). Turns to face the incoming ball, and may still fire a one-timer. |
| `Trapping` | capture check passed | `Run` (carrying) | 6 ticks, magnetizes ball in |
| `Pass` | pass tap (carrier) | `Run` | 8-tick anim-synced release; direction = stick w/ target snapping (§4.8 pass targeting) |
| `Lob` | lob input (carrier) | `Run` | As `Pass`, ballistic solve. **Always a pass** — never a shot. |
| `Charge` | hold shoot (carrier) | `Shoot` (release), interrupted by hit | Movement slows to 40%; meter per §4.4 |
| `Shoot` | release in `Charge` / tap shoot | `Run` | 10-tick release; ball → `ShotInFlight` |
| `Lob` (chip) | release of the **lofted shot** button | `Run` | Lofted shot at goal: a `Lob` trajectory in `ShotInFlight`, since arc shape and ball mode are orthogonal. Its own action rather than a chord on Lob — the pass buttons must never shoot, and a chord was undiscoverable. Charges identically to `Shoot`; the two shot buttons differ only in trajectory. |
| `SuperWindup` | full charge as captain | `SuperMeter` | Cinematic lock, hitstop world (§4.4) |
| `SuperMeter` | — | `Shoot` (resolved) or `Stunned` (fail) | Timing minigame |
| `Recover` | after tackle states | `Run` | Vulnerable (no i-frames) |
| `Stunned` | soft hits, some items | `Run` | Keeps feet, drops ball; 50 ticks |
| `KnockedDown` | hard tackle, hazards | `GetUp` | Ragdoll-lite pose; 100 ticks |
| `FenceSlammed` | knockback into fence | `GetUp` | Electric jolt, 150 ticks, big VFX; longest stun in the game |
| `GetUp` | knockdown ends | `Run` | 22 ticks, grants `CIFrames` (30 ticks) on exit |
| `Celebrate` | rules-driven (goals) | rules-driven | Non-interactive, rules FSM owns it |

Input is **buffered 6 ticks** (a press during `Recover` fires on the first legal tick)
— this is a large fraction of "feel".

**Knockback** is a scripted displacement: a per-tick displacement curve (ease-out over
N ticks) fed to `CharacterVirtual::Update` as extra velocity, so knockback respects
walls (which is how fence slams are detected: knockback displacement blocked by a fence
collider with remaining knockback energy above a threshold → `FenceSlammed`).

### 4.3 Contact / combat system

**4.3.1 Tackle hitboxes.** During a tackle's active frames, a `CTackle` component on
the tackler defines a reach that is tested along the tackler's motion each tick. (Kept
on the tackler rather than spawned as a separate hitbox entity: it is swept from the
tackler either way, and this avoids per-tackle entity churn that rollback would have to
snapshot.) Overlaps collect victims → sort by entity id → resolve each:

- Victim has `CIFrames` → whiff (no event).
- Victim dodging → `OnDodge` with `dodgedTackler`.
- Outcome by **which challenge it was**, and nothing else:

| | Heavy (`Button::Tackle`, L / B) | Light slide (`Button::Slide`, O / d-pad up) |
|---|---|---|
| victim | always `KnockedDown` + knockback arc away from the tackler | always `Stunned`, staggered where they stand |
| ball | pops **loose** (`Free`, small upward impulse biased toward the tackler) into a scramble | **direct steal** → tackler `Trapping` |
| approach | dodge-speed burst for `heavyLungeTicks`, then plants to swing; short reach | travels the whole way; longest reach |
| whiff | long recovery, on your feet | longest recovery in the game, on the floor |

Two moves for two jobs — take the ball, or take the player — so which one happens has
to be a decision. It used to depend on a `power` vs `defense` comparison plus a
sprint modifier, which meant the same button did different things to different players,
neither outcome was something a player could set out to cause, and the choice was made
by whether they happened to be holding sprint to close someone down. `hardHitPowerRatio`
is gone with it.

The heavy's launch is a burst rather than a shove carried through the whole swing: at
constant speed it covered nearly three metres and still read as a step, because running
is already 6–9 m/s. It is now dodge speed for the first nine ticks — about half a dodge's
distance — and then the character plants.

**Tackling a non-carrier hands the opposing team an item.** This is the original's
substitute for a referee, and it is the thing that makes "no fouls" work: play is never
stopped, but hacking down players who are nowhere near the ball is self-punishing,
because the victim's team gets a powerup out of it. Without it, off-ball tackling is
free and the correct strategy is to tackle constantly.

So the cost of a challenge is time *plus*, when it lands on someone not carrying, an
item for the opposition. `OnOffBallTackle` carries the award, and the item system
(Phase 6) is what turns it into something in a player's hand — the engine states the
rule, content decides what the reward is.

**Awards go to a team pool, not to the fouled player's hand.** `pendingItemAwards[team]`
accrues (saturating, so repeated fouls cannot bank an unbounded stack) and the item
system draws from it when it next grants that team an item. Two reasons this beats
arming the victim instantly: item *pacing* stays owned by the item system rather than
being dictated by whenever a tackle happens, and the reward reaches whoever is actually
in a position to use it instead of a player who is at that moment lying on the floor.

Open question for playtesting: whether this should fire during a loose-ball scramble.
Taken literally — "the victim was not carrying" — it does, which may be harsh when two
players are legitimately contesting a free ball. Faithful to the original is the
starting point; `combat.award_item_on_off_ball_tackle` can gate it.

**4.3.2 Fence slams.** The arena wall is two colliders: the physical fence and, at
knockback time, the slam detector described in §4.2. A slam applies `FenceSlammed`
(150-tick stun), emits `OnFenceSlam`, and triggers the arena's fence hazard hook —
the *electrified* part is itself first-party hazard content (§6.8): the base arena mod
subscribes to `OnFenceSlam` and plays the electric VFX/SFX and an extra 30-tick
`shocked` status. A mod arena could make the fence bouncy instead.

**4.3.2b Sprint-contact steals.** Running into a carrier while sprinting takes the ball
without a tackle — the original's other route to winning it back, and what makes sprint
a defensive tool rather than only a way to move faster. Resolved in `SysCombat` alongside
tackles, against the carrier only, and gated on the stealer's actual controller speed
(`sprintStealMinSpeed`, above walking speed) so it fires on a genuine collision rather
than on any contact.

It is deliberately weaker than a tackle, because it costs nothing — no commitment, no
recovery, and it cannot whiff: possession changes hands and the victim takes a short soft
stagger, but nobody is knocked down and no item is awarded (this only ever happens against
the carrier, so §4.3.1's off-ball penalty does not apply). Contenders arriving on the same
tick are sorted by entity id, like every other cross-entity interaction (§3.5).

Carriers may sprint too; `carrierSpeedScale` is what keeps a chaser faster than the player
being chased. Forbidding it outright made dribbling feel like wading.

These were roughly half as long, and a landed challenge was over — stun and get-up
together — in well under a second. It read as a flinch, and a tackle whose victim
loses almost nothing is not worth the whiff risk, which takes the point out of the
whole charge/tackle loop. Doubling them costs the match nothing: measured over
AI-vs-AI matches, shots and goals both went slightly *up*, because a landed challenge
now creates space, and players spend about 7% of a match on the floor rather than 4%.

**4.3.3 I-frames.** Granted by: dodge (10), get-up (30), certain items. Presence of
`CIFrames` blocks tackle resolution only — hazards and items decide individually
(API exposes `has_iframes`).

**4.3.4 Hitstop (sim-side).** Hard hits apply `CHitstop{4–8 ticks}` to tackler+victim
(and ball if involved). Systems 4–10 skip entities with `CHitstop`. Because it affects
gameplay timing it *must* be sim-side and deterministic. World-hitstop (Super Strike
windup) applies `CHitstop` to everyone except the shooter. `OnHitstop` lets
presentation pair shake/frames with it.

### 4.4 Charged shot and Super Strike

**Charge:** holding shoot builds `CChargeMeter.charge` at `chargeRate` (~1.0 over 50
ticks). Movement slows; carrier is vulnerable (tackle during `Charge` = hard knockdown
+ loose ball — the core risk/reward loop). Release maps charge → shot speed, curve
authority, and keeper-save penalty (§4.6). A **sweet spot** (charge ∈ [0.80, 0.95])
gives +15% power and a distinct SFX/flash; overcharging past 1.0 for >30 ticks
auto-releases at 0.7 (punishes greed).

**Super Strike (captains — any character whose definition includes `super_strike`):**
reaching full charge as a captain with clear ground
enters `SuperWindup`: world hitstop, camera push-in, then `SuperMeter` — a two-click
timing bar (cursor sweeps right then left; two stop inputs), Strikers-style:

Each click is scored twice over (`core/super_meter.h`, one definition shared by the
FSM, the keeper and the HUD so they cannot disagree): a **grade** for the player to
read, and a continuous **accuracy** 0..1 — 1.0 anywhere inside the perfect window,
falling linearly to 0 at the outer edge of the ok window. The two accuracies combine
into one **strike quality** as their geometric mean, which uses both clicks rather
than only the worse of them while still letting one whiffed click drag the strike to
zero. Fewer than two clicks is quality zero: not clicking is the worst outcome, not a
half score.

| Strike quality | Keeper interaction |
|---|---|
| 1.0 (both clicks perfect) | **Unsavable** — the keeper goes into the net with it; the save-chance floor is bypassed so it cannot leak a few percent |
| between | Save chance × `(1 - quality) ^ saveScaleCurve`. At the default 1.7 a strike 80% of the way to perfect leaves ~7% of the keeper's normal chance, and a scruffy 30% one leaves ~55% |
| 0 (meter missed, or fewer than two clicks) | **Always caught**, and caught cleanly rather than parried, wherever the keeper is standing. The shot also fizzles: weak `ShotInFlight`, shooter `Stunned` 30 ticks |

Pace and charge penalties are deliberately **not** applied to a super. A super is
always full charge and always fired at the super's own speed, so those terms are
constants for it — and together they cut the save chance so far that the meter stopped
mattering at all: every strike went in regardless of how it was hit. For a super the
meter *is* the save model.

Meter windows are the prime difficulty/accessibility tuning knob. The sequence is
interruptible only before `SuperWindup` — once the cinematic starts, defenders are
hitstopped (the *defense* against supers is preventing the charge, which is why
charge-state vulnerability matters). That freeze is refreshed a few ticks at a time for
exactly as long as the windup and meter last, rather than applied once for the worst
case: freezing everyone for `windup + meterTimeout` up front meant a player who clicked
quickly left the world frozen through the entire flight of the ball, so the keeper was
still frozen when it arrived and *every* strike scored. Grading the meter is pointless
if the keeper is never allowed to react to the shot.

Nothing in the sim limits a team to one super-capable character: an all-captain
preset team (§6.8's robot squad) simply has the option on every carrier. Balance
rests on charge-state vulnerability plus a per-team super cooldown knob
(`tuning/combat.lua`, default 0 — an explicit playtest question), never on engine
composition rules.

### 4.5 Perfect Passes and one-timers

Modeled on the original game, where this was the team-play scoring path: an open
teammate near the opponent's goal *calls for the ball* (voice cue), a quick pass to
them earns a "Perfect Pass" (distinct trail + chime), and first-timing the shot
while the ball is still hot yields a bullet-time flourish and a dramatically better
chance to score. Deliberately **not** the Wii sequel's pass-counting ball-charge
meter — that would double-count with our charge-shot system; here the reward is
positional team play, and charging is the contrasting solo path.

**Opportunity detection (engine, in `SysBallControl`):** each tick while a team has
possession, teammates of the carrier qualify for a *perfect-pass window* when all of:
inside the attacking zone near the goal box (zone geometry per arena, default = the
box corners the original taught players to occupy), openness above threshold (the
same scorer pass targeting uses, §4.8), and a clear pass lane. Qualifying emits
`OnPerfectPassWindow{player, expiresTick}` (window ≈ 45 ticks, per-player re-arm
cooldown 120 ticks). Presentation reacts with the character's "I'm open!" voice call
and a small over-head indicator — the original's telegraph, reproduced.

**The pass:** a pass launched during the window, targeting that teammate, becomes a
**Perfect Pass**: `PassInFlight` with `perfect = true`, ×1.35 flight speed, tighter
interception thresholds (defenders need a better roll to cut it), tiered trail VFX +
chime, `OnPerfectPass{passer, receiver}` on completion.

**The finish (one-timer):** the receiver *declares* a first-time strike by
pressing either shot button while the ball is on its way. That **arms** the
strike: an armed receiver is skipped by the possession magnet, so the ball is
never taken down and then kicked — the reception becomes the kick. `Trapping` and
`Charge` are both skipped, and the shot is `OnShot` kind `OneTimer`. A press
after the ball has already been trapped still gives a quick shot out of the trap
(≤10 ticks), but that is the fallback, not the mechanic.

Arming requires a *press*, never a held button, so holding a shot button and then
passing cannot silently commit the receiver to shooting.

Which shot button is pressed picks the outgoing trajectory, and the two axes
combine into four finishes. None of them trap; what differs is when the ball
becomes playable for the shot asked for, so any wait is the ball falling rather
than an animation:

| Pass | Shot | Contact | Relative speed |
|---|---|---|---|
| Ground | Drive (`Shoot`) | struck at boot height immediately | quick |
| Ground | Chip (`LobShot`) | scooped off the deck; aerial reach connects early | quickest |
| Lob | Chip (`LobShot`) | met in the air on its way down | quick |
| Lob | Drive (`Shoot`) | waits for the ball to drop below `one_timer_flat_max_height` | slowest |

An aerial strike reaches further than a boot-height one
(`one_timer_lofted_reach_scale`), which is what lets a chip meet a lob early
rather than waiting for it to arrive at the striker's feet. Technique costs a
little power: a flat drive out of the air, or a scoop off the ground, is scaled
down relative to meeting the ball as it already travels. Keeper interaction (§4.6 save model, `f_finish`):

| Finish | `f_finish` on P(save) | Presentation |
|---|---|---|
| One-timer off a normal pass | × 0.6 | quick cut, streak VFX |
| One-timer off a Perfect Pass ("Perfect Shot") | × 0.25 | short slow-mo dip (§5.2), full trail flare |
| Trap first, then shoot | × 1.0 (normal/charged rules) | — |

If the receiver traps and holds instead, `perfect` decays after 30 ticks and it's
ordinary possession. The flag also clears on any turnover or keeper touch.

**Control handover:** hitting a one-timer means controlling the receiver, so a
solo player depends on auto-switch (§3.6) handing them over at pass release.
With auto-switch off, Perfect Passes are a co-op-only mechanic.

**Design intent:** one-timers can't be charged (no time), so Perfect Passes and
charged/Super shots are *parallel* scoring paths — team positioning play vs.
individual risk — the strategic axis the original balanced on. The keeper fatigue
rule (§4.6) makes "parried one-timer → second perfect pass → finish" the canonical
combo.

**FSM/data changes:** `Shoot` gains a one-timer entry edge from `Run`/early
`Trapping` during the reception window (input-buffered as usual, §4.2); `CBall`
carries `perfect: bool`. **AI:** the `Pass` action gets a dominant utility bonus
when a window is active on the candidate; `MakeRun` targets the goal-box corners
(so AI *creates* windows, and humans can read the run); difficulty adds one-timer
timing error and window-reaction delay. **Mods:** everything is public —
`OnPerfectPassWindow`/`OnPerfectPass` events, `ball.state().perfect`, `OnShot.kind`
— a mod could build "three perfect passes = flaming unstoppable shot" from events
alone. **Tuning:** windows, multipliers, and zone geometry in `tuning/ball.lua`.

### 4.6 Goalkeeper

The keeper is a **scripted agent + save-probability model**, not physics. They use the
same character chassis (kinematic controller, anim states) but a dedicated brain.

**Keeper FSM:** `Positioning → Tracking → {DiveSave | Catch | Charge­Out} → Distribute`,
plus `Beaten`, `StunnedBySuper`, `HoldingBall`.

- **Smothering:** a carrier who comes within `smother_radius` is knocked down and
  dispossessed outright. This is the original's answer to walking the ball into the
  net, and it is deliberately *not* a tackle: a tackle can whiff, and any unreliability
  leaves dribbling it in viable. Only ever against the carrier, so it never incurs the
  off-ball penalty (§4.3.1), and it respects i-frames so a player who has just risen is
  not flattened again on the spot.

  The radius is small on purpose. A wide one does not punish getting too close, it
  denies attacking altogether — at 5.5m a whole test match produced a single shot. It
  has to be a zone the attacker can see and choose to shoot from outside of, which also
  means **the AI must know where it is**: strikers pull up at its edge and shoot rather
  than dribbling in, or they simply donate possession every attack.
- `Positioning`: hold a point on an arc between goal center and ball, biased by ball x.
- `Tracking`: shot detected (`ShotInFlight` targeting own goal) → compute save decision
  *once, at shot time* (not per-tick): this is the **save roll**.
- **Save model:** `P(save) = clamp(base(keeperStats) · f_reach(interceptDistance) ·
  f_speed(shotSpeed) · f_charge(1 - 0.5·charge) · f_finish(one-timer 0.6, perfect
  one-timer 0.25, else 1; §4.5) · f_state(screened? recentDive? statusEffects) ·
  f_super(meterResult), 0.02, 0.98)`. One `Pcg32` roll (keeper stream)
  decides outcome **at shot time**; the keeper then *plays out* the predetermined
  outcome: `Catch` (possession → `Distribute`), `Parry` (ball → `Free`, deflected to a
  seeded position weighted toward the wings — parries create scramble gameplay), or
  `Beaten` (dive animation that misses; ball continues to goal plane).
- Deciding at shot time makes outcomes deterministic, lets the animation commit fully
  (reads better than physics flailing), and gives mods a clean hook:
  `OnShotResolved` fires when the ball reaches keeper/goal, but items can modify the
  roll via status effects applied *before* the shot (e.g., `keeper_frozen` status
  multiplies `f_state` by 0.1). The roll inputs are queryable, the roll itself is not
  overridable by mods in v1 (§6.4).
- `Distribute`: after a catch, keeper AI throws to the least-marked defender
  (utility pick) within 90 ticks — no holding forever.
- Fatigue: consecutive saves within a short window apply a stacking `-P(save)` penalty
  (`superMeterPenalty` also feeds this) so sustained pressure is a strategy.

Human "call keeper out" input sets a 60-tick `ChargeOut` bias; no direct control.

### 4.7 Rules layer

A flat FSM **above** the sim systems (it gates them — e.g., during `GoalCelebration`
character states are forced to `Celebrate`/`Idle` and input is ignored):

```
Boot → MatchIntro → Kickoff → InPlay ⇄ (GoalScored → GoalCelebration → ResetToKickoff → Kickoff)
                       │
                       ├─ clock 0, period 1 → HalfTime → Kickoff (period 2)
                       ├─ clock 0, period 2, score differs → FullTime → MatchEnd
                       └─ clock 0, period 2, tied → GoldenGoalKickoff → GoldenGoalInPlay → (goal) → MatchEnd
```

- Match clock ticks only during `InPlay` states. Golden goal: first goal wins,
  no clock.
- `Kickoff`: formation reset (positions from the arena definition), ball to center,
  taking team's center touches first; 3-2-1 gate.
- `GoalScored` freezes the sim result instantly (score increments on the goal-plane
  event) but celebration length is fixed (240 ticks) for pacing.
- The rules FSM is the *sim-side* subscriber that consumes `OnGoal`, `OnClockExpired`,
  etc. — it is itself a client of the event bus, which keeps it decoupled from ball
  code and proves the bus early.

### 4.8 Field AI

Two layers: **positioning** (continuous) and **action selection** (discrete,
utility-based). Keeper AI is separate (§4.6).

**Positioning:** each role has an arena-relative **zone** (AABB, defined per-arena
formation data) and a **ball-relative offset** (e.g., strikers float 6 m goal-side of
the ball). Target = clamp(ballPos + roleOffset, zone), plus separation steering from
teammates (min 2.5 m) and a mark assignment (nearest opponent in zone, hysteresis 60
ticks to prevent flip-flopping). Off-ball attackers make **runs**: when their team
carries the ball into the attacking third, the utility layer can pick `MakeRun`
(sprint to a far-post/near-post point) — this is what creates pass targets.

**Action selection:** re-evaluated every 10 ticks (staggered by entity id so AI cost is
spread across ticks and order is deterministic). Candidate actions are scored
`0..1` by hand-tuned considerations (each a product of response curves):

| Action | Considerations (abridged) |
|---|---|
| `Shoot` | distance & angle to goal, keeper displacement, charge opportunity (space around carrier), score/clock desperation |
| `Pass(target)` | lane clearance (swept-sphere query vs opponents), target's openness, target's advance toward goal, one-timer bonus, **active perfect-pass window on target (dominant bonus, §4.5)** |
| `Lob(target)` | as pass but lane check ignores grounded defenders in mid-segment |
| `Dribble(dir)` | open space ahead, pressure behind, sideline… none — fence! walls are dribble aids (bank passes are legal) |
| `TackleTarget` | distance/closing angle to carrier, carrier's charge state (interrupting `Charge` scores very high), whiff risk |
| `MakeRun` | team in attacking third, lane potential, striker role bias |
| `UseItem` | item-specific Lua utility hook (§6.5) with engine fallback |
| `ReturnToZone` | distance from zone (baseline action, never zero) |

Best score wins with a 0.1 hysteresis margin, and the incumbent action is **re-scored in
the current situation** rather than compared against the score it had when it was chosen:
comparing against a stale score latches the AI onto whatever it picked first.

**Difficulty is Lua data**, in `tuning/difficulty.lua`, as an ordered list of named levels
easiest-first. The directory is *resolved* at runtime rather than assumed — compiled-in
path, then the working directory, then beside the executable and up to three levels above
it — and a load that produces no levels warns instead of degrading quietly. Every other
table has built-in defaults close to the shipped values, so a tuning directory that cannot
be found is nearly invisible; difficulty is the one table where it shows, as an active level
stuck reading `default`. A level states only what it changes; everything else falls back to the
built-in default. The active level is an index on the world (`aiDifficulty`) — simulation
state, so it is snapshotted and hashed like anything else that changes an outcome — and it
is cycled live with F7. It starts past the end of the list and reads clamp, so adding a
level to the Lua file changes the default without touching any C++.

Per level: how hard the nearest / second / remaining defenders commit to chasing and to
pressing the carrier, whether tackling is allowed at all, whether sprint-contact steals
(§4.3.2b) are allowed, tackle cooldown, utility noise (± uniform from the AI RNG stream —
more noise = worse choices), pass-lead error in metres, reaction delay, and a scale on the
keeper's smother radius (§4.6).

Reaction delay defers *adopting* a better option: the AI keeps doing the old thing for the
delay and then adopts whatever is best at that point, re-scored. It never defers dropping
an option that has become unavailable — continuing to run an impossible plan is a freeze,
not slow reflexes.

The lowest level, `practice`, does not chase, press, tackle, sprint-steal or smother. It
exists as much for development as for players: rare mechanics (a Super Strike needs a full
charge to survive) cannot be rehearsed against a competent defence, so there has to be a
setting where nobody comes for the ball.

Difficulty never changes *rules* — no stat cheats, and never an ability a player lacks;
only decision quality. It gates what the *AI* may do, never what the controls do, so a
human sprinting into a carrier steals the ball at every level.

**Pass targeting (shared with humans):** a pass resolves its receiver by scoring every
teammate on stick alignment × distance fit, and **always returns a teammate**. Alignment
is a strong preference, not a gate: rejecting everyone outside a cone and then playing
the ball into space made the pass button look like it was randomly booting the ball
downfield. Aim chooses *who* to pass to, never *whether* to pass. The AI uses the same
resolver, so AI and human passes obey identical rules.

---

## 5. Presentation & Feel

### 5.1 Camera

Fixed **angled side-on** view (Strikers framing): yaw locked perpendicular to the
pitch's long axis, pitch ≈ 35–40°, no player rotation control.

- **Framing target:** weighted centroid of (ball × 3, carrier × 2, human players × 1),
  clamped so the ball is never outside the safe frame.
- **Zoom:** FOV/distance interpolates with the spread of framed actors, between
  `zoomMin` (tight, ball near a goal) and `zoomMax` (midfield scrambles). Critically
  damped spring on position and zoom (no lerp snapping); look-ahead by ~0.4 s of ball
  velocity so shots lead the camera.
- Special shots: Super Strike cinematic camera is a scripted 2-shot (push-in on
  shooter, cut to goal) driven off `OnSuperStrikeStart` — presentation-only, sim
  unaffected (world is hitstopped anyway).

### 5.2 Juice systems (event-bus driven)

All juice lives in presentation systems subscribing to the drained event queue —
**zero gameplay code contains juice calls**, which is precisely what makes the event
catalog trustworthy for mods.

| Event | Reaction |
|---|---|
| `OnHitstop` | (sim already froze entities) camera shake small, impact frame flash |
| `OnTackle(hit)` | particles at contact, shake 0.3, thud + crowd "oof" stinger |
| `OnFenceSlam` | shake 0.6, electric particle burst, fence light-up shader pulse, crowd surge |
| `OnShot(kind=Charged/Super)` | outer-loop `timeScale` dip (0.35 for 300 ms real time) on release, trail VFX on ball |
| `OnGoal` | shake 1.0, confetti, goal horn, crowd roar, scoreboard slam animation |
| `OnSave/OnParry` | crowd gasp, keeper glove impact fx |
| `OnItemUse/OnHazardHit` | per-content fx (the mod's own `fx.play` calls) |
| `OnChargeRelease` sweet-spot | white flash + distinct "kachunk" |
| `OnPerfectPassWindow` | receiver's voice call ("I'm open!"), over-head indicator |
| `OnPerfectPass` / perfect `OnShot` | trail flare + chime; Perfect-Shot one-timer gets a short slow-mo dip |

Screen shake: trauma model (accumulate trauma 0..1, shake = trauma², decay linearly)
so overlapping events compose. All magnitudes in one tuning file (hot-reloadable,
§7.3). `timeScale` changes are presentation-side (outer loop) and never alter the tick
sequence (§3.1).

### 5.3 Asset pipeline

- **Models:** glTF 2.0 via **cgltf** at runtime → raylib meshes/materials. (Decision:
  cgltf over assimp — we control exporters, don't need 40 formats, and assimp is a
  heavy dependency with sloppy glTF edge cases.)
- **Skeletal animation:** offline, `gltf2ozz` converts each rig's glTF to
  `skeleton.ozz` + `*_anim.ozz` (invoked by a CMake asset step with timestamp
  checking). Runtime: ozz sampling + blend trees; skinning matrices are uploaded to a
  raylib skinning shader (raylib's mesh data is used for bind pose + skin
  weights; ozz purely computes joint matrices — the two never fight).
- **Animation state machine (`PAnimSM`):** presentation-side, *derived from* sim state
  (`CCharState`, velocity) each frame — 1-frame-late is imperceptible and keeps anim
  fully out of the sim. Blend rules: locomotion blend space (idle/run/sprint by
  speed), full-body overrides for tackle/knockdown/getup/celebrate, upper-body layer
  for carry/charge. Events (`OnPass` etc.) trigger one-shot layers.
- **Textures/audio:** raylib loaders (`png/ktx`, `ogg/wav`); audio through raylib's
  sound API with a small polyphony-capped mixer wrapper (stingers get a priority
  channel).
- **Virtual asset paths:** all content references assets by virtual path
  (`"base/characters/brute/model.glb"`). A `ContentIndex` maps virtual path → real
  file, built at boot from mod load order — later mods **override** earlier ones'
  paths (§6.3). Engine code never touches the filesystem directly for content.

### 5.4 HUD / UI

raylib immediate-mode drawing, one `HudSystem` running after 3D render:

- Core HUD: score + clock plate, per-player charge meter (world-space above head),
  item slot, super-meter overlay, kickoff countdown, goal banner.
- **Super Strike meter:** the bar, the target called out explicitly (a pulsing outline
  around the perfect window plus a centre hairline, because "which colour am I aiming
  for?" is the first thing a player asks), a band light-up on each click, a mark left
  where each click landed, and an afterglow holding the result. The clicks are taken
  from `OnSuperStrikeMeter` rather than polled off `CSuperMeter`: the component is
  removed on the same tick as the second click, so a renderer that only polled could
  never draw the click that mattered most. Only the sweeping cursor is polled. The
  result line shows the strike quality and what it leaves the keeper, computed with the
  same functions the simulation used — a HUD that scores the shot its own way is a HUD
  that eventually lies.
- **Role markers** (world-space, drawn from the snapshot, never from the registry):
  captains wear a slowly spinning gold crown above the head plus a gold seam on the body,
  and whoever is under player control has a team-coloured ground ring and pip. They are
  deliberately different shapes because they answer different questions — *who can Super
  Strike* is a fixed property of a character, while *who am I* moves on every pass under
  auto-switch. `SnapshotFlag::Captain` carries the first: presentation holds no registry
  reference (§3.2), so anything the renderer must distinguish travels in the snapshot row.
- **Mod HUD registration:** `strikers.hud.register(name, drawFn)` — `drawFn` runs in
  the *presentation* Lua context each frame with a restricted draw API
  (`hud.draw.text/rect/icon/meter/bar`, layout in virtual 1920×1080 coordinates,
  auto-scaled). Budgeted like tick callbacks (§6.6) but with a per-frame time budget;
  an over-budget HUD callback is skipped for the frame, not killed.
- Menus (match setup with the press-to-join device assignment flow of §3.6,
  team/preset select, mod list): same immediate-mode approach; deliberately minimal.

---

## 6. Modding Framework

Designed in from day one; the base game is its first customer (§6.8).

### 6.1 Mod anatomy

```
mods/
  crazy-bombs/                 ← mod id = folder name (lowercase, [a-z0-9-])
    mod.lua                    ← manifest (required)
    scripts/
      init.lua                 ← entry point (required)
      bomb_logic.lua
    assets/
      models/bomb.glb
      sfx/fuse.ogg
      icons/bomb.png
```

**Manifest (`mod.lua`)** — a Lua file evaluated in a bare environment (no API access;
it must be pure data — enforced by an env with nothing in it but literals):

```lua
return {
  id           = "crazy-bombs",          -- must match folder
  name         = "Crazy Bombs",
  version      = "1.2.0",                -- semver
  api_version  = 1,                      -- modding API major version this mod targets
  author       = "ldg",
  entry        = "scripts/init.lua",
  dependencies = {                       -- loaded before this mod; hard error if missing
    { id = "base-items", version = ">=1.0.0" },
  },
  load_after   = { "some-optional-mod" },-- soft ordering, no error if absent
  priority     = 0,                      -- override tiebreak, higher wins
  provides     = { "items" },            -- informational categories
}
```

### 6.2 Load order

1. Discover `mods/*/mod.lua`, parse manifests, validate (id/folder match, semver,
   `api_version` supported).
2. Topological sort by `dependencies` ∪ `load_after` (cycle → error, offending mods
   disabled, others load).
3. Ties broken by `priority` (desc), then id (asc). Result is **the** load order —
   deterministic, and it defines event-subscriber order and asset-override order.
4. First-party mods (`base-*`) ship in `mods/` like everyone else and sort like
   everyone else (they use priority `-100` so user mods override them by default).

### 6.3 Override rules

- **Assets:** virtual-path map is built in load order; a later mod registering the
  same virtual path wins (`ContentIndex` records the full chain for debugging —
  `strikers.log` prints "crazy-bombs overrides base-items: icons/bomb.png").
- **Content definitions:** registering an id that already exists (`register_item` with
  an existing item id) *replaces* it if the new mod loads later; the replacement is
  logged. Mods may also `strikers.content.disable("base-items/banana")`.
- **No monkey-patching:** mods cannot see or modify other mods' Lua environments.
  Cross-mod interfaces happen via `strikers.ipc.export(name, table)` /
  `strikers.ipc.import(modId, name)` which shares only explicitly exported,
  deep-copied plain tables.

### 6.4 The curated Lua API (surface v1)

Principles: **opaque handles, no raw entities, no engine pointers, arrays not hash
maps where order matters, every mutation goes through a function that validates
phase + arguments.** Handles are `(index, generation)` packed integers; a stale handle
raises a Lua error in the calling mod only.

```lua
---- events -------------------------------------------------------------
local sub = strikers.events.subscribe("OnGoal", function(e)
  -- e is a read-only table mirroring the catalog payload (§3.4)
end)                                     --> SubscriptionId
strikers.events.unsubscribe(sub)

---- match / query (sim-side, read) ------------------------------------
strikers.match.state()      --> { phase="InPlay", period=1, clock_ticks=7200,
                            --    score={2,1}, arena_id="base-arenas/thunder-dome" }
strikers.match.players(team)--> array of PlayerHandle (team = 0|1|nil for all)
strikers.player.info(h)     --> { pos=vec3, vel=vec3, team=0, role="Striker",
                            --    state="Run", character_id="...", stunned=false,
                            --    has_iframes=false, held_item="..."|nil }
strikers.player.stats(h)    --> { speed=7, power=5, defense=4, charge_rate=6 }
strikers.ball.state()       --> { mode="Carried", pos=vec3, vel=vec3,
                            --    carrier=PlayerHandle|nil, last_touch_team=0,
                            --    perfect=false }               -- §4.5
strikers.query.players_in_radius(pos, r)  --> array (sorted by distance, then id)
strikers.query.clear_lane(from, to, r)    --> bool  (the AI's own lane check)
strikers.arena.info()       --> { bounds=aabb, goal_pos={vec3,vec3}, fence_segments=n }

---- mutation (sim-side, validated) ------------------------------------
strikers.player.apply_status(h, status_id, { ticks=90, params={...} })
strikers.player.clear_status(h, status_id)
strikers.player.apply_knockback(h, dir_vec3, strength)   -- strength 0..1, engine curve
strikers.player.stun(h, kind, ticks)                     -- kind = "soft"|"knockdown"
strikers.ball.impulse(vec3)          -- legal only when ball mode == "Free"
strikers.ball.force_loose()          -- knock ball out of any carry
strikers.spawn.item_pickup(item_id, pos)             --> EntityHandle
strikers.spawn.projectile{ model=vpath, pos=..., vel=..., radius=...,
  gravity=true, on_hit_player=fn(victim), on_hit_ground=fn(pos),
  lifetime_ticks=300 }                               --> EntityHandle
strikers.spawn.zone{ pos=..., radius=..., ticks=...,     -- hazard AoEs
  on_enter=fn(player), on_tick_inside=fn(player), on_expire=fn() }
strikers.entity.despawn(h)           -- only entities this mod spawned (CModOwned)

---- timing & rng (sim-side, deterministic) ----------------------------
strikers.timer.after(ticks, fn)      --> TimerId   (sim-tick based)
strikers.timer.every(ticks, fn)      --> TimerId
strikers.timer.cancel(id)
strikers.rng.random()                -- [0,1), from this mod's seeded substream
strikers.rng.range(lo, hi)           -- integer inclusive

---- rollback-safe state (sim-side) ------------------------------------
strikers.state                       -- per-mod table OWNED BY THE HOST: the only
                                     -- legal home for match-affecting mod state
                                     -- (§6.10). Snapshotted/rolled back with the
                                     -- sim online, and preserved across hot
                                     -- reloads. Plain data only; 64 KB budget.

---- fx / audio (fire-and-forget; sim never reads results) -------------
strikers.fx.play(vpath, pos, { scale=1, attach_to=h|nil })
strikers.fx.beam(from, to, style_vpath, ticks)
strikers.audio.play(vpath, { pos=vec3|nil, volume=1, pitch=1 })
strikers.audio.stinger(vpath)        -- priority channel, ducks music

---- HUD (presentation-side context only) ------------------------------
strikers.hud.register(name, function(hud)
  hud.draw.text{ x=40, y=40, size=24, text="BOMBS: 3", color="#ffcc00" }
  hud.draw.meter{ x=40, y=70, w=200, h=12, value=0.6 }
  hud.draw.icon{ x=40, y=90, vpath="icons/bomb.png", size=48 }
end)
strikers.hud.unregister(name)
strikers.hud.toast(text, seconds)    -- convenience banner

---- content registration (§6.5) ---------------------------------------
strikers.content.register_item{...}
strikers.content.register_hazard{...}
strikers.content.register_character{...}
strikers.content.register_arena{...}
strikers.content.register_team_preset{...}
strikers.content.register_status{...}
strikers.content.disable(content_id)

---- misc ---------------------------------------------------------------
strikers.log.info|warn|error(msg)
strikers.mod.id() / strikers.mod.version()
strikers.tuning.get("tackle.knockback_hard")  -- read engine tuning (not write)
```

**Sim/presentation split in the API:** `fx`, `audio`, `hud` are *command emitters* —
calling them from a sim-side callback enqueues presentation commands; the sim's state
hash never depends on them. `hud.register` callbacks run in the presentation Lua
context and get **only** the `hud`/read-only-query API. Everything under `mutation`
raises an error if called outside a sim-side callback. This split is what keeps
determinism intact with mods installed.

### 6.5 Content categories

**How items are earned.** Two routes, both from the original: a team is awarded an item
when one of its players is tackled without the ball (§4.3.1), and shooting hard at goal
earns one. Both arrive as events, so the item system decides *what* is granted while the
engine only says *that* it was earned. Awards accrue to a per-team pool that the spawner
draws from, which keeps item pacing under the item system's control.

**Items/powerups** — `register_item`:

```lua
strikers.content.register_item{
  id          = "bomb",                 -- full id becomes "crazy-bombs/bomb"
  name        = "Cartoon Bomb",
  icon        = "icons/bomb.png",       -- vpath relative to this mod's assets/
  pickup_model= "models/bomb.glb",
  spawn_weight= 10,                     -- relative weight in the item spawn table
  on_use = function(user, aim_pos)      -- sim-side
    strikers.spawn.projectile{ ..., on_hit_player = function(victim)
      strikers.player.stun(victim, "knockdown", 60)
      strikers.fx.play("fx/explosion", strikers.player.info(victim).pos)
    end }
  end,
  ai_utility = function(user, ctx)      -- optional; ctx = {carrier_dist, ...}
    return ctx.enemy_carrier_dist < 8 and 0.8 or 0.1
  end,
}
```

Item *spawning cadence* (where/when pickups appear) is owned by the match ruleset with
weights from registered items; `base-items` also demonstrates a custom spawner via
`timer.every` + `spawn.item_pickup`.

**Hazards** — `register_hazard{ id, on_arena_load(arena), schedule = {every_ticks,
jitter}, on_activate(instance), on_deactivate }`: the hazard receives spawn points
from the arena definition (arenas declare `hazard_slots = { {pos=..., tags={"pit"}} }`;
hazards claim slots by tag — this indirection is what lets any hazard run in any
arena).

**Sidekick characters** — `register_character{ id, display_name, stats = {speed, power,
defense, charge_rate, mass}, model, skeleton, anims = { idle=, run=, tackle_lunge=,
... }, is_captain = false, can_keep = false, super_strike = nil | { name, ball_fx, meter_difficulty,
cinematic = {...} }, voice = { tackle=, goal=, ... } }`. Anim keys map to the engine's
`PAnimSM` slots; missing keys fall back to the base rig set so stat-only characters
are trivial to make.

**Arenas** — `register_arena{ id, name, geometry_model, collision_model (or
"from_geometry"), goal_positions, formation = { kickoff/zones per role }, hazard_slots,
item_spawn_points, fence = { restitution, slam_hook }, music, ambient }`.

**Team presets** — `register_team_preset{ id, name, captain = "robo", sidekicks =
{ "robo", "robo", "robo" }, keeper = "robo-keeper", locked = true }`: a
pre-assembled squad selectable as one unit at match setup. `locked = true` skips
the sidekick draft — picking this entry brings the whole team,
Strikers-Super-Team-style. Sidekick slots may reference captain-class characters
(this is exactly how all-captain teams work); the engine validates only that the
ids exist, the captain/sidekick slots are field characters, and the keeper slot has
`can_keep = true`. Presets with `locked = false` act as a default loadout the draft
can edit.

**Statuses** — `register_status{ id, on_apply(target, params), on_tick(target),
on_expire(target), stacking = "refresh"|"stack"|"ignore", hud_icon }` — the generic
substrate items/hazards apply (frozen, shocked, giant, speed…).

**Cosmetic/juice mods** need no registration: subscribe to events, call `fx/audio/hud`.

### 6.6 Sandboxing and budgets

- **One `lua_State` per mod** (not shared environments in one state): hard memory
  isolation via per-state allocator with a quota (default 64 MB, manifest can request
  more, user confirms), and a mod that must be killed can be destroyed without
  poking at shared GC state. Cross-mod `ipc` copies plain data between states.
  (Decision note: costs some memory and copies vs. one-state-many-envs; buys real
  isolation and per-mod budgets that actually work. §Appendix A.)
- **Restricted stdlib:** `table`, `string` (minus `string.dump`), `math` (minus
  `random`/`randomseed` — replaced by `strikers.rng`), `utf8`, `pairs/ipairs/next/
  select/type/tostring/tonumber/pcall/xpcall/error/assert/setmetatable(own tables
  only)`. **Removed:** `io`, `os` (except `os.clock` shim → sim tick time), `debug`,
  `load/loadstring/dofile/loadfile`, `require` (replaced by a custom loader that
  resolves only within the mod's own `scripts/` — no path escapes, no C modules),
  `collectgarbage` (shimmed to no-op; host controls GC), coroutines allowed.
- **Per-tick budgets:** every sim-side callback batch runs under
  `lua_sethook(LUA_MASKCOUNT, N)` with N ≈ 200k instructions per mod per tick
  (tunable). Hook fires → error thrown into the callback → caught by the host:
  the mod is **suspended for 60 ticks** (its callbacks skipped, HUD shows "mod
  overrun: crazy-bombs"), then resumed. Three strikes in 10 s → suspended until
  manual re-enable. Wall-clock backstop: 2 ms per mod per tick measured host-side.
  Suspension is a *deterministic sim decision only in replay terms if instruction
  counts are deterministic — they are, given deterministic code paths; the wall-clock
  backstop is recorded as an input event when it fires so replays remain exact.*
- **Error isolation:** every callback runs under `pcall` with a traceback handler.
  An error logs (with mod id + stack), cancels that callback only, and increments the
  strike counter. One mod's error never unwinds into another mod or the engine.
  Registration errors at load time disable that mod cleanly before match start.
- **GC control:** host runs `lua_gc(LUA_GCSTEP)` per mod per tick with a step budget,
  keeping GC pauses off the critical path.

### 6.7 Hot reload

Development-mode file watcher (efSW or a 250 ms poll — poll is fine) on `mods/`:

1. On change to a mod's scripts: destroy the mod's `lua_State`, despawn its
   `CModOwned` entities, drop its subscriptions/timers/HUD/content registrations
   (all are tracked per-mod in the mod registry — this bookkeeping exists anyway for
   clean disable).
2. Re-run manifest + entry point; re-register content. Content ids are stable, so
   in-flight references (a held item id) resolve to the new definition or, if gone,
   are dropped with a log line.
3. Match keeps running throughout. State the mod kept in Lua locals is lost —
   documented; reload-surviving state lives in `strikers.state` (host-owned, §6.10),
   which is the same store the rollback contract requires — following one rule buys
   both behaviors.
4. Asset changes (model/texture/sfx) reload via the `ContentIndex` watching mtimes.
5. Engine tuning tables (`tuning/*.lua`) hot-reload with the same machinery — this is
   the ball-feel iteration loop (§7.3), so hot reload is built in Phase 2, long before
   the full mod system.

Hot reload is compiled out / disabled outside dev mode.

### 6.8 Dogfooding: first-party mods

Ships in `mods/`, written strictly against the public API:

- **`base-items`** — Strikers-analog set: chain-chomp-alike homing brute, bomb,
  banana/slip hazard drop, shield, speed boots, giant-grow. Proves: projectiles,
  statuses, AI utility hooks, HUD item slot.
- **`base-hazards`** — electrified-fence pulse (the *charged* fence behavior itself,
  per §4.3.2), roaming pit/trapdoor, crowd-thrown debris, lightning storm telegraphs.
  Proves: hazard slots, zones, telegraph FX timing.
- **`base-roster`** — 2 captains + 6 sidekicks + 1 default keeper (stats spread
  across speed/power/balance archetypes), each with anims mapped to the shared rig
  set; captains define the two launch Super Strikes. Also ships **the robot squad**:
  a locked all-captain preset team (4 identical super-capable robo units + robo
  keeper — homage to the original's Super Team) via `register_team_preset`. Proves:
  character registration end-to-end, multi-captain teams, locked presets.
- **`base-arenas`** — 2 arenas (plain "Training Yard" with zero hazards; "Thunder
  Dome" with fence pulse + lightning). Proves: arena registration, formations,
  hazard slots.

**Dogfooding audit checkpoints** (called out per the brief — places the first-party
content will be tempted to cheat, pre-resolved so it doesn't need private access):

| Temptation | Resolution in API |
|---|---|
| Electric fence wants to *extend* the engine's fence-slam stun | `OnFenceSlam` + `apply_status` is sufficient; base slam stun is engine, the *shock* is content |
| Super Strike cinematics look engine-y | Cinematic spec is data in `register_character.super_strike`; the meter minigame is engine (it's an input mechanic), the presentation dressing is content |
| Homing item needs ball/keeper interaction | `spawn.projectile` got `homing = { target=h, turn_rate }` added to the schema instead of a private hook |
| Item spawn pacing feels like a rules concern | Exposed `spawn_weight` + public spawner primitives; default cadence lives in engine tuning, overridable by a total-conversion mod via `timer` + `spawn` |
| Keeper-freeze item wants to force a save-roll outcome | Not granted. Statuses can scale the roll's `f_state` factor via `register_status` params; direct roll override stays engine-private in v1 |

If Phase 7 finds any base content unimplementable without private access, **the API
grows a public capability instead** — that's the standing rule.

### 6.9 LuaJIT swap path

- API uses no Lua 5.4-exclusive semantics in mod-facing surfaces: no reliance on
  integer subtype distinctions, no `//` or bitwise-op requirements in documented
  examples, no `goto`-based patterns, `utf8` optional. (5.4 niceties are fine
  *inside the engine's own* Lua.)
- sol2 abstracts the C API differences; the budget hook is the one real divergence —
  LuaJIT's `debug.sethook` disables JIT compilation on hooked coroutines. Swap plan:
  under LuaJIT, budgets switch to the wall-clock backstop only (already implemented)
  + optional instruction sampling. Documented as "budgets are best-effort under
  LuaJIT".
- One `lua_State` per mod already matches LuaJIT's preferred isolation model.

### 6.10 Mods under rollback (the online contract)

Online play snapshots and restores the sim every tick (§3.7). Lua VMs are never
snapshotted — instead, everything match-affecting a mod can do already lives in
host-owned stores that roll back for free: spawned entities (`CModOwned`), statuses,
timers, subscriptions, and `strikers.state`. The contract:

1. **Match-affecting mod state MUST live in `strikers.state`** — plain data only
   (tables/numbers/strings/bools; opaque handles are fine — they're integers; no
   functions). Writes are validated through a proxy metatable; serialized size is
   budgeted at 64 KB. Lua locals/upvalues are legal only for presentation-side
   callbacks or caches recomputed within a single callback.
2. **Sim-side callbacks must be deterministic functions** of (event payload, API
   queries, `strikers.state`, `strikers.rng`). They *re-run* during rollback
   re-simulation — that's correct and invisible if rule 1 is followed.
3. **fx/audio/hud calls from re-simulated ticks are deduped** by the presentation
   lane's `(tick, seq)` filter (§3.7) — mods don't need to think about it.
4. Timers/spawns created during re-simulated ticks are naturally idempotent because
   the timer table and registry are part of the snapshot that was rolled back.

Enforcement: the chaos-rollback CI test (§7.4) runs matches with all base mods
enabled while forcing random 1–8 tick rollbacks every few seconds, and
hash-compares against a rollback-free run of the same inputs. A mod that violates
rule 1 desyncs *itself* in a detectable way during this test — which is why base
content runs under it from the day the netcode lands. Offline, the contract is
still recommended (rule 1 also gives hot-reload state survival, §6.7).

---

## 7. Project Layout, Modules, Testing

### 7.1 Directory structure

```
footie-bonanza/
├── CMakeLists.txt, CMakePresets.json, vcpkg.json
├── docs/                       ← this document, plan, modding-api.md (Phase 7)
├── engine/                     ← libraries (each its own CMake target)
│   ├── core/                   ← app loop, time, event bus, PRNG, vpath ContentIndex,
│   │                             hashing, logging  (no raylib, no Jolt)
│   ├── sim/                    ← EnTT registry, all §3.3 systems, rules FSM, AI,
│   │                             keeper, ball, combat. Links: core, Jolt, EnTT, Lua(sim API)
│   ├── script/                 ← Lua host: sandbox, budgets, mod registry/loader,
│   │                             API bindings (sim + presentation halves), hot reload
│   ├── net/                    ← ENet transport, session/handshake, input exchange,
│   │                             rollback driver, clock sync, desync detection (§3.7)
│   ├── render/                 ← raylib integration, glTF/cgltf loading, skinning
│   │                             shader, particles, camera
│   ├── anim/                   ← ozz runtime, PAnimSM, blend trees
│   ├── audio/                  ← mixer wrapper, stinger priorities
│   └── ui/                     ← HUD system, immediate-mode widgets, menus
├── game/                       ← the executable: wires layers, match setup, main()
├── headless/                   ← headless sim executable (links core+sim+script only)
├── mods/                       ← first-party mods (base-items, base-hazards,
│                                  base-roster, base-arenas) + user mods
├── assets/                     ← engine-reserved assets only (shaders, fallback rig,
│                                  debug font); all game content lives in mods/
├── tuning/                     ← hot-reloadable engine tuning (ball.lua, combat.lua,
│                                  camera.lua, juice.lua)
├── tools/
│   ├── vcpkg-overlays/
│   └── asset-pipeline/         ← gltf2ozz invocation scripts, CMake asset step
├── tests/
│   ├── unit/                   ← doctest: trajectory solver, utility scorer, FSMs,
│   │                             manifest parsing, sandbox escapes
│   ├── determinism/            ← replay-hash + save/restore + rollback harness (§7.4)
│   ├── netsim/                 ← in-process two-client harness w/ simulated network
│   └── modapi/                 ← Lua API contract tests (run scripts, assert events)
└── .github/workflows/          ← Win+Linux build, unit+determinism CI
```

**Library vs executable:** everything under `engine/` is a static library;`game/` and
`headless/` are the only executables (plus test binaries). `sim` must never link
raylib — enforced by the `headless` target existing in CI.

### 7.2 Module dependency rules

`core ← {sim, render, anim, audio, ui, script}`; `sim ← script(sim-API half)`;
`game ← everything`; **`render/anim/audio/ui` never ← `sim` internals** — they consume
`SimSnapshot` + events only (a narrow header, `engine/core/snapshot.h`).

### 7.3 Tuning workflow

All feel-critical constants (ball trajectory shaping, capture radii, knockback curves,
state frame counts, camera springs, juice magnitudes) live in `tuning/*.lua`, loaded
into typed C++ structs at boot and **hot-reloaded on change** (same watcher as §6.7,
built in Phase 2). A debug overlay (F3) shows current values and the last reload
status. This is the primary mitigation for "ball feel is wrong" risk.

### 7.4 Test strategy

- **Unit tests (doctest):** trajectory solvers (given start/target/apex → verify
  arrival tick and goal-plane crossing), possession-capture geometry, tackle
  resolution tables, save-probability model curves, rules FSM transitions, manifest
  parsing/ordering (dependency cycles, priority ties), sandbox (io/os absent,
  path-escape `require` blocked, budget hook fires).
- **Determinism tests (the crown jewel, CI-gated from Phase 2):**
  1. *Replay-hash:* headless match, scripted or recorded inputs, N=10,800 ticks
     (3 min); rolling XXH64 of sim state per 60 ticks; run twice → hashes identical.
     Run on Windows + Linux → cross-platform hashes *compared and reported* (goal,
     not gate, per assumption 7).
  2. *Chaos replay:* random inputs from a seeded fuzzer + all base mods enabled →
     same property. Catches mod-API determinism leaks.
  3. *Save/load-free invariance:* pause/resume and slow-mo toggling mid-replay must
     not change hashes (proves timeScale isolation).
  4. *Save/restore invariance (from Phase 2):* snapshot at tick k, restore, resim →
     hashes identical to the uninterrupted run. This is the rollback machinery
     (§3.7) exercised in CI long before netcode exists.
  5. *Chaos rollback (from Phase 8):* forced random 1–8 tick rollbacks during a
     mods-enabled match, hash-compared against a rollback-free run (§6.10).
- **Netsim tests:** two full clients in one process over a simulated network
  (deterministic virtual clock; configurable latency/jitter/loss). Gate: no desync
  across 10,800 ticks at 150 ms RTT + 3% loss; disconnect → AI-takeover → rejoin
  round-trips cleanly.
- **Mod API contract tests:** a test mod exercising every API function; assertions on
  event payloads, handle invalidation, budget suspension, error isolation (one test
  mod deliberately crashes; harness asserts the other keeps running).
- **Headless soak:** 50 AI-vs-AI matches nightly; assert no crashes, no NaNs
  (NaN-checks on transforms each tick in debug), score distribution sanity.
- **Manual feel checklists** per phase (documented in the plan) — feel can't be unit
  tested, but its regressions can be noticed deliberately.

---

## Appendix A — Decisions

| # | Decision | Rationale (one line) |
|---|---|---|
| 1 | vcpkg over FetchContent | Binary caching for Jolt/ozz + all deps have ports; overlay ports cover patches |
| 2 | cgltf over assimp | We control exporters; assimp is heavy and sloppy with glTF edge cases |
| 3 | One `lua_State` per mod | Real memory/budget/kill isolation; cost (copies for IPC) is acceptable |
| 4 | Keeper save decided by one roll at shot time | Deterministic, lets animation commit, cleaner mod hooks than per-tick physics contests |
| 5 | Hitstop sim-side, slow-mo presentation-side | Hitstop alters gameplay timing (must be deterministic); slow-mo only stretches wall time per tick |
| 6 | Knockback as scripted displacement on `CharacterVirtual`, not impulses | Kinematic controllers per brief; walls naturally detected → fence slams fall out for free |
| 7 | Ball interception resolved via shape-sweeps during scripted flight | Keeps passes authored/reliable while preserving physical interception counterplay |
| 8 | Save-roll override *not* exposed to mods in v1 | Keeps keeper integrity; statuses scaling roll factors covers observed content needs |
| 9 | AI difficulty = decision quality only, never stat cheats | Fair-feeling scaling; keeps sim rules identical across difficulties |
| 10 | Presentation anim SM derives from sim state 1 frame late | Keeps ozz/anim fully out of sim & headless builds; latency imperceptible |
| 11 | Event bus: variant structs, sync sim lane + drained presentation lane | No allocation, deterministic delivery, one catalog serves juice and mods |
| 12 | Base-game fence *shock* implemented as first-party hazard content | Sharpest possible dogfooding test of the event + status APIs |
| 13 | Item spawn cadence engine-owned w/ public primitives to replace it | Default game needs pacing control; total conversions keep full freedom |
| 14 | Two-click Strikers-style super meter | Most readable risk/reward drama; windows are the accessibility knob |
| 15 | doctest over Catch2/GTest | Fastest compile times for a header-only assert-style framework |
| 16 | Per-mod RNG substreams off the match seed | Mods can't perturb engine/AI RNG sequences → mod installs don't break replays of vanilla inputs |
| 17 | Local couch multiplayer (1–4 humans, any team split) ships in the slice; online lands as its own milestone (Phase 8) with prerequisites front-loaded from Phase 2 | Feel iterates fastest locally; online integrates onto proven determinism instead of co-evolving with it |
| 18 | Super Strike is per-character capability; composition rules live in team presets, not the sim | All-captain teams (robot squad) work with zero engine special-casing |
| 19 | Online = GGPO-style rollback, P2P input exchange, no server authority | The deterministic sim already paid rollback's hardest cost; input-delay-only lockstep would ruin tackle timing feel |
| 20 | ENet for transport | Small, proven, vcpkg port; encryption/relay-class features deferred with matchmaking |
| 21 | Online capped at 4 humans (2v2), couch+online mixing allowed | Bounds rollback CPU/bandwidth; matches the original's competitive format; input slots were already device-agnostic |
| 22 | Mod rollback contract = host-owned `strikers.state`, never Lua VM snapshots | The only tractable way to make Lua mods rollback-safe; doubles as hot-reload state survival |
| 23a | Off-ball tackle awards go to a team pool, not straight into the fouled player's hand | Keeps item pacing owned by the item system, and the reward reaches someone able to use it rather than a player currently on the floor |
| 23 | Auto-switch hands control over at pass *release*, not arrival | Flight time is when the receiver needs positioning; switching on arrival makes one-timers a reflex test rather than a positioning one, and leaves solo players unable to use Perfect Passes at all |
| 25 | Difficulty levels are Lua data (`tuning/difficulty.lua`), not C++ enums or per-AI fields | Levels are shared by a whole team and switchable mid-match; per-entity copies would only be a second place for them to disagree, and a designer changing a ramp should not need a rebuild |
| 26 | The active difficulty index lives on the world and is snapshotted | It changes match outcomes, so a rollback that lost it would resimulate against different opponents |
| 27 | The lowest difficulty is a shipped level, not a debug flag | The mode needed to rehearse rare mechanics is also the mode a new player wants; one implementation, exercised by tests, beats a `#ifdef` nobody plays |
| 28 | Reaction delay defers adopting a better option, never dropping an impossible one | Holding a plan the situation has invalidated reads as the AI freezing — the exact bug that rank-based chasing was introduced to fix — rather than as slow reflexes |
| 29 | Sprint-contact steals resolve in `SysCombat`, gated on measured controller speed | One place owns "possession changed by contact"; a speed gate is what distinguishes it from ordinary bumping, without which tackling stops being worth the commitment |
| 30 | Captain marker is a distinct shape from the control marker, and travels as a snapshot flag | They answer different questions (fixed capability vs. who you are driving right now), and presentation holds no registry reference |
| 31 | Super Strike quality is continuous, not four buckets | "Not perfect" has to sit somewhere between unsavable and certain catch, graded by how close *both* clicks were; buckets cannot express "nearly perfect" and so cannot reward it |
| 32 | The super freeze is refreshed per tick, not applied once for the worst case | A single up-front freeze outlived the meter and covered the ball's flight, so the keeper could never contest a strike and the meter's grade changed nothing |
| 33 | Pace and charge penalties are skipped for a super | They are constants for a super and together made every strike unsavable regardless of the meter — for a super the meter is the save model |
| 34 | The HUD reads clicks from events and the cursor from the component | The meter component dies on the tick of the second click; the completed meter is only drawable from the event stream |
| 35 | The tackle tier is the button, not the stats | Two moves that do opposite jobs must both be things a player can set out to do; a stat comparison made the same press mean different things against different opponents |
| 36 | The light slide is the ball-winning tool, the heavy is the player-stopping one | Gives defending a real choice with a real cost on each side, and keeps a clean steal available without it also being a knockdown |
| 37 | Item cadence is engine, item behaviour is content | Pacing is a property of the match; if installing an item mod changed how often items appear, no two installs would play alike |
| 38 | Projectile motion and collision live in the simulation, contact meaning lives in the mod | Anything that decides a match has to be in the tick and snapshottable; a Lua function held by the sim could not be either |
| 39 | `strikers.state` validates plain data at the write | The rollback contract is unenforceable as documentation; rejecting a stored function at the call turns a future desync into an immediate, local error |
| 40 | Bindings on sol2 over the raw C API | It is the stack the project fixed, and the sandbox work it does not help with — allocator, hooks, environment — is raw C API either way; measured at ~1.1s per translation unit, which is affordable for the few TUs involved |
| 41 | The AI uses items through the same `ai_utility` hook mods declare, not a private table | An item system only a human can use is half a feature, and an engine-side opinion about a mod's item would be wrong the moment the mod changed |
| 42 | Slow-motion invariance is a test, not an argument | F8 makes it one keypress for a player to slow a replay; "the tick sequence is untouched" is the claim every recorded replay rests on, so it is checked at 900 ticks against a scrambled frame clock |
| 43 | The placeholder SFX bank is synthesised in code, not shipped as files | Same reasoning as the spike's generated rig: feel work should not wait on assets, and a bank you can read in fifteen lines is easier to argue with than fifteen recordings |
| 44 | Presentation tests live in their own executable | The unit and determinism suites earn their value by running where there is no GL and no sound card; linking raylib into them to test audio would delete that guarantee to save one target |
| 45 | Character poses are synthesised from movement, not sampled | The rig that exists has no clips; a placeholder that moves the right limbs at the right speed is worth more than a T-pose sliding around, and it is the first thing deleted when clips arrive |
| 46 | Mesh loading goes through raylib rather than cgltf directly | raylib vendors cgltf internally, so a second copy is a duplicate-symbol link error; raylib already fills in bone ids, weights and the bind pose, and the parts it does not do are exactly the parts ozz exists for |
| 47 | Twenty character states map to nine poses, and the mapping lives in the renderer | Most states differ in what the simulation does, not in what a body looks like doing it; keeping the mapping at the boundary is what lets engine/anim stay free of the sim's FSM, which is why the snapshot carries the state as a plain byte |
| 48 | The snapshot carries ticks-in-state as well as the state | Getting up and swinging a leg are progressions, not positions; deriving the elapsed time presentation-side by watching for changes would drift the moment rollback re-simulates a tick |
| 49 | Two typefaces, bundled: Bebas Neue for numbers and banners, Barlow for anything read | raylib's built-in 10px bitmap face is a debug print, not a HUD; a couch game is read from across a room, and the two jobs — glanced at versus read — want different faces |
| 50 | The pause menu is hand-rolled, not raygui / Nuklear / Clay | None of them models a focus cursor, so pad navigation is hand-written under all of them; raygui additionally reads the mouse directly and would need synthetic mouse state to drive from a pad. The library would have saved widget drawing, which the HUD already does, and cost the input model, which is the hard part |
| 51 | Pause is outer-loop `timeScale = 0`, not a simulation state | The tick sequence is untouched, which the invariance test now proves, so pausing cannot desync a replay or (Phase 8) a netplay session |
| 52 | Bindings and settings share one plain-text file next to the working directory | From a player's side there is one lot of settings; two files is two things to lose, and text means a binding made unreachable can be fixed without launching the game |
| 53 | Juice values live in `tuning/juice.lua`, not in the renderer | They are the numbers you most want to tune by eye, and they were the only ones in the game that needed a rebuild to change |
| 54 | Particles are a fixed pool that overwrites its oldest, never grows | A frame asking for a thousand sparks is a bug; dropping the oldest is the failure that looks like nothing, while growing is the one that surfaces as a stutter three minutes later |
| 55 | The game opens on match setup rather than straight into a match | Claiming every connected device at startup meant the second player had no way to say they were there, which made couch multiplayer — the reason controller support exists — unreachable without editing code |
| 56 | Team choice comes from the device that owns the slot, not from whoever holds the keyboard | Four players each changing each other's team is the obvious failure of a shared cursor, and the assignment model already knows which device owns which slot |
| 57 | Start is its own button, not "everybody presses confirm" | Confirm is how you join and how you pick; overloading it means the first player starts the match while trying to choose a team |
| 58 | An arena *names* its hazards rather than defining them | Keeps what a hazard does with the mod that registered it, and lets the same hazard sit installed and silent in an arena that never asked for it — which is what makes the fence shock content rather than a global rule |
| 59 | Arena geometry is clamped on registration | The camera fit, the keeper's arc and the AI's zones are all fractions of these; a 400-metre pitch would break all three quietly rather than loudly |
| 24 | Perfect Pass = positional window + voice telegraph + one-timer finish (original SMS style), not the Wii sequel's ball-charge meter | Faithful to the GameCube original; a pass-count meter would double-count with the charge-shot system |
