# Footie Bonanza — Implementation Plan

Companion to `DESIGN.md` (section references like §4.1 point there). Eight phases,
each with a goal, deliverables, a demo-able milestone, the concrete systems/files to
create, and risks with mitigations. Phases 1–7 are the local-complete vertical
slice; Phase 8 is online multiplayer, whose prerequisites (snapshot/restore, the mod
state contract) are deliberately built and CI-tested in Phases 2 and 6 so Phase 8 is
an integration, not a rewrite. Dependency ordering is essentially linear with the
exceptions called out in "Ordering notes".

**Guiding rule:** every phase ends with something you can *play or watch*, and the
determinism test suite stays green from Phase 2 onward — no phase is allowed to
"temporarily" break the replay-hash CI job.

---

## Phase 1 — Skeleton

**Goal:** a running, well-shaped project: window up, fixed-timestep loop with
interpolation, EnTT + event bus scaffolding, CI building both platforms.

**Deliverables**

- CMake superstructure: `vcpkg.json` (raylib, entt, joltphysics, sol2, lua, cgltf,
  ozz-animation, enet, doctest, xxhash), `CMakePresets.json` for MSVC + Clang/GCC,
  targets `engine/core`, `engine/sim`, `engine/render`, `game`, `headless`, `tests`.
- `core`: fixed 60 Hz accumulator loop (§3.1) with `timeScale`, spiral clamp,
  interpolation alpha; `Pcg32` + substream splitting; event bus (variant structs,
  sim lane + presentation drain, §3.4) with the full v1 event catalog *declared*
  (most unused yet); logging; XXH64 state-hash helper.
- `core/input` (§3.6): enumerate all connected gamepads + keyboard as uniform
  devices, binding/dead-zone maps loaded from `tuning/input.lua`, processed-input
  latch consumed by `SysInputCollect`. Multi-controller support is foundation work,
  not a retrofit.
- `sim`: registry + system scheduler with the fixed system-order table (§3.3), most
  systems empty; `CTransform`/snapshot ring buffer; `SysSnapshot`.
- `render`: raylib window, flat arena floor + fence box rendered from a hardcoded
  arena description, debug camera, snapshot-interpolated rendering of debug entities.
- `headless`: runs N ticks, prints state hash. First determinism test: two runs, one
  moving debug entity, identical hashes (trivial but wires the harness + CI).
- CI: GitHub Actions, Windows + Linux, build + unit + determinism jobs, vcpkg binary
  cache configured.
- **Spike (timeboxed, 2–3 days): ozz ⇄ raylib skinning.** Load a rigged glTF cube-man,
  run `gltf2ozz`, sample an animation, upload joint matrices to a raylib skinning
  shader. Throwaway code in `tools/spikes/ozz_raylib/`. This is deliberately in
  Phase 1 because it's the least-proven integration in the stack (see Risks).
  **Done — and it works, so neither fallback is needed.** raylib 5.5 has 4-influence
  GPU skinning natively and ozz feeds it directly. Findings, including the one trap
  that fails silently, are in `tools/spikes/ozz_raylib/README.md`. It was run late
  (during Phase 6) rather than in Phase 1; that was a risk carried for no good
  reason, and the only thing that made it survivable is that nothing had been built
  on the assumption yet.

**Milestone (demo):** window with a flat lit arena and fence, debug capsules sliding
around — one per connected gamepad (plus keyboard) — at rock-solid interpolated 60 Hz sim under any render framerate
(verified with a framerate-limiter toggle); the ozz spike plays a skinned animation
in a side window; CI green on both platforms.

**Files (representative, not exhaustive):**
`engine/core/{app_loop,events,event_catalog,rng,hash,log,snapshot,input_devices}.{h,cpp}`,
`tuning/input.lua`,
`engine/sim/{registry,scheduler,components,sys_snapshot}.{h,cpp}`,
`engine/render/{window,arena_debug,interp_render}.{h,cpp}`,
`game/main.cpp`, `headless/main.cpp`, `tests/determinism/replay_hash_test.cpp`.

**Risks & mitigations**

| Risk | Mitigation |
|---|---|
| ozz/raylib integration friction (raylib's mesh/skinning path is opinionated) | ~~The Phase-1 spike; fallback decision documented if painful: custom skinned-mesh draw bypassing `rlgl` model API, or CPU skinning for placeholder art~~ **Retired.** The spike ran and passed: raylib 5.5's `mesh.boneIds`/`boneWeights`/`boneMatrices` path takes ozz's matrices directly. Remaining unknown is cost at ten characters × ~40 joints, which Phase 5 measures |
| vcpkg port gaps/version pins (esp. ozz-animation port lacking tools) | `gltf2ozz` built separately in `tools/` from source; overlay ports directory established day one |
| Fixed-timestep interpolation jitter | The framerate-limiter test toggle exists from day one; jitter bugs are 10× harder to see later with animation on top |

---

## Phase 2 — Ball + one character  ⚠️ GO/NO-GO MILESTONE

**Goal:** the heart transplant. One kinematic character and the hybrid ball on a flat
arena: move, sprint, pass (to a wall target), lob, shoot, trap. If this doesn't feel
like proto-Strikers, the project pivots or stops — everything else is decoration on
this loop.

**Deliverables**

- Jolt integration: world setup, `SysJoltStep` at fixed `TICK_DT`,
  `JPH_CROSS_PLATFORM_DETERMINISTIC` verified in CI hash test.
- `CharacterVirtual`-based `SysMovement` with accel/turn/sprint from `CStats`.
- Character FSM subset (§4.2): `Idle/Run/Sprint/Dodge/Trapping/Pass/Lob/Charge/Shoot`
  + 6-tick input buffer.
- Hybrid ball (§4.1): all four `EBallMode`s, analytic pass/lob/shot trajectory
  solvers, kinematic⇄Jolt handoff, shape-sweep interception scaffolding (vs. walls
  and the one character), magnetized capture + `Trapping`, dribble follow.
- Charge meter mechanics (no super yet): charge rate, sweet spot, overcharge.
- **One-timer / Perfect Pass plumbing (§4.5):** reception-window shoot fires a
  first-time shot (skipping trap/charge); `CBall.perfect` flag, perfect flight-speed
  multiplier, tightened interception thresholds — exercised against a static dummy
  receiver (opportunity *detection* needs teammates and lands in Phase 4). This is
  feel-critical timing work, so it lives in the go/no-go phase.
- **Auto-switch (§3.6), pulled forward from Phase 4.** Control has to follow a pass
  to its receiver or a solo player cannot reach the one-timer at all, which makes
  the pass-and-finish loop — the thing this phase exists to evaluate — unjudgeable.
  Manual switching ships with it.
- **Sim snapshot/restore (§3.7 prerequisite):** memcpy-per-pool registry snapshot
  (`static_assert` trivially-copyable on every sim component), Jolt
  `SaveState`/`RestoreState`, RNG/FSM state. CI test: snapshot at tick k, restore,
  resim → hashes identical to the uninterrupted run. Built now because retrofitting
  copyability onto components is brutal later.
- Events wired for real: `OnBallTouch`, `OnPossessionChange`, `OnPass`, `OnShot`,
  `OnChargeStart/Release` — verified by a console event-tap.
- **Tuning hot reload** (§7.3): `tuning/ball.lua`, `tuning/movement.lua` reload on
  save; F3 debug overlay (ball mode, state, trajectory visualization, capture radii).
  Built now — this is the feel-iteration loop for the rest of the project.
- Determinism CI upgraded: scripted-input replay of a pass/shoot/trap sequence,
  10,800 ticks, hash-gated.

**Milestone (demo):** one player on the flat arena: dribble with magnetized ball,
sprint, dodge, pass against the fence and re-trap the rebound, lob, charged shot into
an empty goal mouth, and one-time a rebound first-touch into the net — and it already
*feels deliberate*, with visible trajectory debug. Tuning values change live on
file-save.

**Files:** `engine/sim/{sys_movement,sys_char_state,sys_ball_control,
sys_ball_transitions,sys_jolt,ball_trajectory,jolt_world,input_buffer,
sim_saveload}.{h,cpp}`,
`engine/core/tuning.{h,cpp}` + watcher, `tuning/{ball,movement}.lua`,
`tests/unit/{trajectory_test,capture_test,charstate_test}.cpp`,
`tests/determinism/save_restore_test.cpp`.

**Risks & mitigations**

| Risk | Mitigation |
|---|---|
| **Ball feel is wrong** (the project-killing risk) | Tuning hot reload + trajectory debug draw built *in this phase*; budget explicit feel-iteration days; reference capture of Strikers footage for side-by-side |
| Kinematic⇄Jolt handoff pops (visible hitches at mode changes) | Handoff velocity always derived from trajectory derivative (§4.1); a dedicated test scene that cycles modes rapidly |
| `CharacterVirtual` vs. walls/ball edge cases (tunneling, step-up weirdness) | Sweep-based ball collision (not discrete); keep arena collision convex and chunky; Jolt debug renderer hooked up early |
| Determinism broken by Jolt config drift | Hash test in CI from the first Jolt commit; single place constructs the Jolt world |

**Go/no-go review:** playable build to stakeholders; explicit decision recorded
before Phase 3 spend.

---

## Phase 3 — Contact

**Goal:** the physical comedy: tackling, knockback, possession stealing, stuns,
i-frames, fence slams. Two characters on the pitch (second on a dumb chase-ball
brain or second gamepad).

**Deliverables**

- FSM completion for combat: `TackleLunge/SlideTackle/Recover/Stunned/KnockedDown/
  FenceSlammed/GetUp` with the frame data from §4.2.
- `SysCombat` (§4.3): swept tackle hitboxes, sorted deterministic resolution, damage
  tiers via `power`/`defense`, loose-ball pop vs. slide-steal, dodge i-frames,
  `CIFrames`/`CStun` lifecycle in `SysStatus`.
- Knockback as displacement curves through `CharacterVirtual`; fence-slam detection
  (blocked knockback threshold) → `FenceSlammed` + `OnFenceSlam`. (Engine-side slam
  only; the electric *shock* arrives with mods in Phase 6–7.)
- Sim-side hitstop: `CHitstop`, system skip-gating, `OnHitstop`.
- Events: `OnTackle`, `OnKnockdown`, `OnFenceSlam`, `OnGetUp`, `OnDodge`.
- `tuning/combat.lua` (frame counts, knockback curves, stun durations).
- Unit tests: tackle resolution matrix (i-frames × dodge × carrier × tiers).

**Milestone (demo):** two players brawling — lunge and slide tackles knocking the
ball loose, a charge-shot interrupted by a hard tackle, a knockback that carries the
victim into the fence for a slam and a long stun, i-frames visibly protecting a
get-up. Hitstop makes hard hits *land*.

**Files:** `engine/sim/{sys_combat,tackle_tables,knockback,sys_status}.{h,cpp}`,
`tuning/combat.lua`, `tests/unit/combat_test.cpp`.

**Risks & mitigations**

| Risk | Mitigation |
|---|---|
| Tackles feel floaty/unfair without animation | Frame-data-first design (windup/active/recovery counts in tuning); debug hitbox draw; accept placeholder-art jank, judge timing only |
| Hitstop breaking determinism or softlocking (frozen entity holds the ball) | `CHitstop` capped (8 ticks), status system is the single decrementer, chaos-replay test includes combat |
| Knockback-through-wall or fence-slam misfires | Displacement runs through `CharacterVirtual` collide-and-slide; slam threshold in tuning; test scene: knockbacks at 16 compass angles into corners |

---

## Phase 4 — Full match

**Goal:** an actual game of soccer: keeper, goals, rules FSM, clock, and 5v5 with
role-based AI. Ugly but *complete*.

**Deliverables**

- Rules FSM (§4.7): kickoff formations, clock, halves, goal detection/celebration/
  reset, golden goal, match end — consuming events like any other subscriber.
- Keeper (§4.6): FSM, positioning arc, shot-time save roll + probability model,
  catch/parry/beaten playout, distribution, fatigue. `tuning/keeper.lua`.
- Field AI (§4.8): zone + ball-offset positioning, mark assignment, staggered
  utility action selection (all §4.8 actions except `UseItem`), pass-target resolver
  shared human/AI, difficulty knobs (reaction delay, noise, lead error, one-timer
  timing error, perfect-pass window reaction delay).
- **Perfect Pass system completed (§4.5):** opportunity detection in
  `SysBallControl` (attacking-zone + openness + lane gates), `OnPerfectPassWindow` /
  `OnPerfectPass` events, voice-call cue + over-head indicator (placeholder audio),
  keeper `f_finish` multipliers (one-timer 0.6 / perfect 0.25), AI: dominant Pass
  bonus on active windows and `MakeRun` targeting the goal-box corners so AI
  *creates* windows.
- 10 characters on pitch from a hardcoded roster table (stats only, capsule art);
  team select stub; **local multiplayer join flow** (§3.6): press-to-join binds up
  to 4 controllers/keyboard to human slots on either team (co-op and head-to-head),
  controller disconnect auto-pauses with reassign prompt; human player switching
  with per-human claim cursors (nearest unclaimed teammate on button), plus
  **auto-switch** (§3.6) in its three modes — control following a pass to its
  receiver at release is what makes Perfect Pass one-timers reachable for a solo
  player, so it ships with the AI rather than after it.
- Events: `OnMatchStart/End`, `OnKickoff`, `OnGoal`, `OnShotResolved`, `OnSave`,
  `OnParry`, `OnPassComplete/Intercepted`, `OnClockExpired`, `OnGoldenGoalStart`.
- Headless soak test: 50 AI-vs-AI matches nightly, crash/NaN/score-sanity gates.
- Minimal HUD: score, clock, charge meter (engine-drawn; mod HUD comes later).

**Milestone (demo):** a full 5v5 match with capsules: kickoff countdown, AI teams
that pass, shoot, tackle, and defend zones; keeper saves and parries creating
scrambles; a striker makes a run, calls for it, and a perfect pass one-timer beats
the keeper; goals, celebrations, halftime, golden goal; one to four humans join on
their own controllers in any team split (2v2 with AI filling the rest works), and a
human can win 3–2 against medium AI and it resembles a sport.

**Files:** `engine/sim/{rules_fsm,sys_rules,sys_keeper,keeper_model,sys_ai,
ai_utility,ai_positioning,pass_targeting,perfect_pass,player_switching,
auto_switch}.{h,cpp}`,
`engine/ui/join_flow.{h,cpp}`, `tuning/{keeper,ai}.lua`, `tests/unit/{rules_fsm_test,keeper_model_test,
utility_test}.cpp`, `tests/soak/`.

**Risks & mitigations**

| Risk | Mitigation |
|---|---|
| AI clumping / kickball-kids emergent chaos | Zones + separation steering are the backbone; utility hysteresis; overhead debug view showing zones/targets/marks; soak-test metrics (avg pairwise distance) |
| Keeper feels random (players can't read save outcomes) | Shot-time roll means animation telegraphs outcome fully; tune `P(save)` curves so placement/charge dominate luck; expose roll factors in F3 overlay |
| Rules FSM edge cases (goal during celebration, clock expiry mid-shot) | FSM unit tests enumerate transitions; events are the only rules input, so replays reproduce any bug exactly |
| 10 controllers + ball tanks perf | Budget: sim tick < 4 ms debug on target hw; Jolt broadphase is trivial at this scale — profile before optimizing |

---

## Phase 5 — Juice pass

**Goal:** make it feel like Strikers. Camera, hitstop pairing, shake, slow-mo,
skeletal animation replacing capsules, audio. Also the Super Strike, which is
mostly presentation + one input minigame on mechanics that already exist.

**Deliverables**

- Match camera (§5.1): weighted framing, spring-damped zoom, velocity look-ahead,
  `tuning/camera.lua`.
- Juice systems (§5.2): trauma-based screen shake, outer-loop `timeScale` slow-mo on
  charged/super shots, impact flashes, particle system (raylib-based, pooled),
  `tuning/juice.lua`. All driven purely off the drained event queue — grep-able
  proof: zero juice calls in `engine/sim/`.
- Animation: ozz runtime in `engine/anim` (spike code productionized), `PAnimSM`
  derived from sim state (§5.3), locomotion blend space, one-shot layers for
  pass/shoot/tackle, full-body knockdown/getup/celebrate, upper-body carry/charge.
  One placeholder rig shared by all characters.
- Super Strike (§4.4): `SuperWindup`/`SuperMeter` states, two-click meter UI, world
  hitstop, scripted 2-shot cinematic camera, keeper `StunnedBySuper`/unsavable
  outcomes, `OnSuperStrike*` events.
- Audio: mixer wrapper with stinger priority/ducking; placeholder SFX bank wired to
  events (tackle thud, fence zap, goal horn, crowd loops, charge whine).
- Perfect Pass juice (§4.5/§5.2): tiered ball-trail VFX, chime, per-character
  "I'm open!" voice calls, over-head window indicator polish, slow-mo dip on the
  Perfect-Shot one-timer.
- Determinism guard: slow-mo/pause toggling mid-replay leaves hashes unchanged
  (the §7.4 invariance test).

**Milestone (demo):** the Phase-4 match, transformed: animated characters, a camera
that breathes with play, tackles that *hit* (hitstop + shake + thud), a Super Strike
stopping the world with a two-click meter and slow-mo net-ripper, goal explosion of
confetti + horn + crowd. Side-by-side capture vs. Phase 4 build for the diff.

**Files:** `engine/render/{particles,camera_match,impact_fx}.{h,cpp}`,
`engine/anim/{ozz_runtime,anim_sm,blendspace}.{h,cpp}`,
`engine/audio/{mixer,stingers,event_audio}.{h,cpp}`,
`engine/sim/{super_strike}.{h,cpp}`, `engine/ui/super_meter.{h,cpp}`,
`tuning/{camera,juice}.lua`.

**Risks & mitigations**

| Risk | Mitigation |
|---|---|
| ozz productionization exceeds spike scope (blend trees, layers) | Spike de-risked the pipeline; keep blend logic dead simple (one blendspace + override layers); animation is presentation-only so failure can't hurt the sim |
| Juice tuned on top of bad feel hides Phase-2 problems | Keep a `--no-juice` flag; feel checklists evaluated with juice off first |
| Slow-mo/hitstop interactions confusing (double time distortion) | One policy: hitstop = sim, slow-mo = outer loop, never stack both from one event (arbiter in the juice system) |
| Camera makes players motion-sick / loses the ball | Hard framing clamp on ball; shake magnitude cap + accessibility slider stub in tuning |

---

## Phase 6 — Modding API

**Goal:** the Lua layer, sandbox, and hot reload — proven by *porting* the engine's
item and hazard prototypes onto it (they get thrown away and rebuilt as mods).

**Deliverables**

- `engine/script`: per-mod `lua_State` + allocator quota, restricted stdlib env,
  custom in-mod `require`, instruction-count + wall-clock budgets with
  suspension/strikes (§6.6), pcall isolation + tracebacks, per-mod GC stepping.
- Mod registry/loader: manifest parsing/validation, dependency topo-sort, load
  order, override chains, `CModOwned` tracking, clean disable (§6.1–6.3).
- API v1 bindings (§6.4) via sol2: events, match/player/ball/query reads, validated
  mutations, spawn (item_pickup/projectile/zone), timers, per-mod RNG substreams,
  fx/audio command emitters, HUD registration (presentation context), content
  registration for **items + statuses + hazards** (characters/arenas in Phase 7),
  `ipc`, `tuning.get`, `log`.
- **`strikers.state` (§6.10):** the host-owned per-mod state store — plain-data
  validation via proxy metatable, 64 KB budget, wired into hot-reload preservation
  now and into rollback snapshots in Phase 8. The mod-facing contract is documented
  and enforced from day one so base content is born rollback-safe.
- Item pickup/spawn engine plumbing (`CItemHolder`, `CItemPickup`, spawn cadence)
  and AI `UseItem` utility hook. The spawner draws from `World::pendingItemAwards`,
  the per-team pool that off-ball tackles have been filling since Phase 3
  (§4.3.1) — the rule already exists, this phase is what pays it out.
- Hot reload (§6.7): watcher, full mod teardown/rebuild mid-match, asset mtime
  reload through `ContentIndex`.
- **Ports:** 2 items (bomb, speed boots) and 1 hazard (fence electric shock — the
  §4.3.2/§6.8 dogfood centerpiece) as real mods in `mods/`.
- Test batteries: sandbox escape suite (io/os/require-escape/string.dump), budget
  suspension test, crash-isolation test (rogue mod + healthy mod), API contract
  tests, chaos replay with mods enabled (§7.4 test 2).

**Milestone (demo):** live-edit `mods/dev-bomb/scripts/init.lua` while a match runs —
save, watch the bomb's blast radius change on next throw. A deliberately
infinite-looping mod gets suspended with an on-screen notice while the match
continues at 60 Hz. Fence shocks are now demonstrably a mod: delete the folder,
slams stop sparking.

**Files:** `engine/script/{lua_host,sandbox,budgets,mod_registry,mod_loader,
api_events,api_query,api_mutate,api_spawn,api_content,api_hud,api_fx,hot_reload}.
{h,cpp}`, `engine/sim/{sys_items,item_spawner}.{h,cpp}`,
`mods/{dev-bomb,dev-boots,base-hazards}/…`, `tests/modapi/…`,
`docs/modding-api.md` (skeleton).

**Risks & mitigations**

| Risk | Mitigation |
|---|---|
| Lua in the tick breaks determinism subtly (table order, GC timing, mod state) | API returns arrays not hash-maps; per-mod RNG substreams; chaos-replay-with-mods is the CI gate, added the same week as the first binding |
| Budget/suspension machinery fights sol2 error handling | Thin C-API layer for hooks/pcall boundaries under sol2 usage; dedicated tests for error-inside-error paths |
| API too weak for real content (discovered late) | The Phase-6 ports are chosen adversarially (projectile + status + event-reaction hazard); Phase 7 is the full audit |
| Hot reload leaves dangling handles/subscriptions | All registrations funnel through the per-mod ledger; teardown = walk ledger; test reloads 100× in a soak loop |
| sol2 compile-time bloat | Bindings isolated in few TUs; explicit template instantiation where painful |

---

## Phase 7 — Content & tooling

**Goal:** the vertical slice's actual content, built entirely as first-party mods,
plus the developer-facing story: docs and an example mod. This phase is the
dogfooding audit made real.

**Deliverables**

- `register_character` + `register_arena` + `register_team_preset` API completion
  (anims mapping w/ fallback rig, super-strike spec, `can_keep`, formations, hazard
  slots, item spawn points, locked squads).
- **`base-items`** (6 items), **`base-hazards`** (fence pulse, trapdoor, lightning
  storm, debris), **`base-roster`** (2 captains w/ Super Strikes + 6 sidekicks +
  default keeper + the locked all-captain **robot squad** preset team),
  **`base-arenas`** (Training Yard, Thunder Dome) — per §6.8, each proving its API
  slice; hardcoded Phase-4 roster/arena tables deleted.
- Dogfooding audit: written pass over every base-content file confirming zero
  private hooks; each temptation → API-growth decision logged in `DESIGN.md`
  Appendix A (the §6.8 table maintained as-built).
- `docs/modding-api.md`: full reference (every function, event payloads, sandbox
  rules, budgets, manifest schema, hot-reload behavior).
- **Example mod** `mods/example-beachball/`: over-commented item + hazard + HUD
  widget + cosmetic goal fx, structured as the copy-me template; referenced by a
  `docs/modding-tutorial.md` walkthrough.
- Mod list UI in match setup (enable/disable, load-order display, error/suspension
  status).
- Final polish gate: feel checklist sweep, soak stability (0 crashes / 200 matches),
  determinism suite green with all base + example mods enabled.

**Milestone (demo) — this is the vertical slice:** from a fresh clone: build, pick
captains/teams/arena from mod-provided content, play a juiced 5v5 in Thunder Dome
with items, hazards, and Super Strikes — then follow `modding-tutorial.md` as a
newcomer and get a custom item into a match in under 30 minutes.

**Files:** `mods/base-*/**`, `mods/example-beachball/**`,
`engine/script/api_content_{characters,arenas}.{h,cpp}`,
`engine/ui/mod_menu.{h,cpp}`, `docs/{modding-api,modding-tutorial}.md`.

**Risks & mitigations**

| Risk | Mitigation |
|---|---|
| Roster-via-API forces late anim/asset plumbing changes | Fallback-rig design (§6.5) means characters ship stats-first; anim mapping tested with the placeholder rig in Phase 5 |
| Base content quietly grows private hooks under deadline pressure | The audit is a deliverable with a written artifact; CI lints `mods/` for any require of engine paths |
| Docs drift from API | API contract tests double as doc examples (extracted from `modding-api.md` code blocks and executed) |
| Content tuning explodes timeline | Slice needs 6 items/4 hazards/8 characters *total* — scope is fixed; extras become post-slice backlog |

---

## Phase 8 — Online multiplayer

**Goal:** rollback netplay (§3.7) for 2–4 humans over the internet, mods included.
By this point the hard parts already exist and are CI-green: deterministic sim
(Phase 2 onward), snapshot/restore (Phase 2), and the mod state contract (Phase 6).
This phase is transport + session + the rollback driver + hardening.

**Prerequisites:** Phase 2's save/restore test suite green; Phase 6's
`strikers.state` contract enforced in base mods; cross-platform hash CI status
known (it decides whether cross-play ships or same-platform-only, per assumption 7).

**Deliverables**

- `engine/net`: ENet transport wrapper (unreliable-redundant input channel carrying
  last-8 frames, reliable control channel); session layer (join, slot assignment,
  arbiter bookkeeping, mixed couch+online input contribution).
- Parity handshake: build version + platform + content hash (mod ids/versions/script
  hashes + tuning) with readable mismatch diffs.
- Rollback driver over the Phase-2 snapshot machinery: prediction (repeat-last),
  confirmed-frame tracking, 8-tick rollback cap with stall indicator, GGPO-style
  frame-advantage clock sync, 2-tick default input delay (tunable).
- Presentation event dedupe by `(tick, seq)` (§3.7) + speculative-juice policy.
- Rollback snapshot of `strikers.state` (copy-on-write) wired into the driver.
- Desync detection (hash exchange every 60 ticks), one-shot resync via snapshot
  transfer, diagnostic journal dump on failure.
- Disconnect handling: stall → AI takeover at an agreed tick (recorded in the input
  stream), 10 s rejoin window with snapshot + catch-up resim.
- Vote-pause quantized to the input stream; online HUD (connection quality,
  rollback meter in debug builds).
- Menus: direct IP connect + LAN discovery; online lobby shows both sides' mod
  lists and parity status.
- Tests: `tests/netsim/` in-process two-client harness with simulated
  latency/jitter/loss on a virtual clock — gate: no desync over 10,800 ticks at
  150 ms RTT + 3% loss; chaos-rollback determinism test with all base mods (§6.10)
  added to CI; disconnect/rejoin soak.

**Milestone (demo):** two machines (one Windows, one Linux if cross-platform hashes
held; otherwise same-platform) play a full juiced 5v5 over a real network and over
netsim at 150 ms — tackles and one-timers feel local, a mid-match cable pull flips
the slot to AI and the player rejoins into the running match, and a deliberately
mismatched mod set is refused with a readable diff.

**Files:** `engine/net/{transport,session,handshake,input_ring,rollback_driver,
clock_sync,desync,rejoin}.{h,cpp}`, `engine/ui/{online_menu,connection_hud}.{h,cpp}`,
`tests/netsim/{netsim_harness,desync_test,rejoin_test,chaos_rollback_test}.cpp`.

**Risks & mitigations**

| Risk | Mitigation |
|---|---|
| Mod/Lua state desyncs under rollback (the marquee risk) | §6.10 contract enforced since Phase 6; chaos-rollback CI runs every base mod; violations desync detectably in-harness, not in the wild |
| Jolt `SaveState` gaps (some state not captured) | Phase 2's save/restore invariance test has been hammering exactly this for six phases; any gap is a known quantity by now |
| Snapshot/resim blows the frame budget | Budgets in §3.7 (<0.5 ms snapshot, <6 ms restore+8 ticks) profiled in netsim CI; component pools are memcpy by construction |
| Speculative juice reads as glitchy (rolled-back goal horn) | Gate irreversible presentation (goal horn, banners) on 2-tick confirmation lag; instant feedback (hits, particles) stays speculative — standard rollback practice |
| Cross-platform determinism fails late | It's been CI-*tracked* since Phase 2, not discovered here; fallback is same-platform matchmaking (assumption 7), decided by data |
| ENet NAT reality (players can't connect) | Direct IP/LAN is the shipped scope; document port-forward; relay/matchmaking is explicit post-slice backlog |

---

## Ordering notes

- Strict chain: 1 → 2 → 3 → 4 → 5 → 6 → 7 → 8. Genuine parallelism if staffed: the
  ozz spike (P1) and anim productionization (P5) can proceed alongside sim phases;
  `engine/script` sandbox internals (P6) can start during P5 since they touch no sim
  code; `engine/net` transport/session plumbing (P8) can start any time after P4
  since it touches no sim code either — only the rollback *driver* needs the
  finished world; placeholder art/audio sourcing is fully parallel.
- Online prerequisites are deliberately front-loaded: snapshot/restore + component
  copyability in Phase 2, `strikers.state` + the §6.10 contract in Phase 6. Phase 8
  must not be the first time either is exercised.
- Hot reload infrastructure is built in **Phase 2** (for tuning) and *reused* in
  Phase 6 (for mods) — don't build it twice.
- The event bus exists from Phase 1 and every phase adds real emitters/consumers;
  by Phase 6 the mod-facing surface is battle-tested, not speculative.

## Definition of Done — vertical slice

1. Fresh clone → `cmake --preset default && cmake --build` succeeds on Windows and
   Linux with no manual steps beyond vcpkg bootstrap.
2. Full 5v5 match: mod-provided roster/arena/items/hazards (including the
   all-captain robot squad preset), Super Strikes, juice pass, 1–4 human players on
   controllers in any team split + AI at three difficulties, halves + golden goal.
3. All shipped gameplay content lives in `mods/` against the public API (audit
   artifact exists; zero private hooks).
4. Determinism suite green: replay-hash, chaos-with-mods, timescale invariance;
   200-match headless soak with zero crashes.
5. A rogue mod (infinite loop, throw, OOM-attempt) cannot crash or freeze a match —
   demonstrated by the standing test battery.
6. Hot reload: script + asset changes land mid-match in dev builds.
7. `modding-api.md` + tutorial verified by someone who didn't build the system.
8. 60 fps render / <8 ms sim tick on the mid-tier reference machines (one Windows,
   one Linux box, chosen in Phase 1).
9. Perfect Passes work end-to-end: AI runs create windows, the voice call/indicator
   telegraphs them, and a perfect one-timer visibly outperforms a trapped shot.

**Online milestone DoD (Phase 8, gates "online done" — separate from the slice):**

1. Full match between two real machines and in the netsim harness at 150 ms RTT +
   3% loss with zero desyncs; state-hash exchange green throughout.
2. All base + example mods enabled on both sides; chaos-rollback CI green.
3. Disconnect → AI takeover → rejoin round-trip works mid-match.
4. Parity mismatch (version, mods, tuning) refused with a readable diff.
5. Input latency online ≤ local + input-delay setting; rollback artifacts
   subjectively acceptable at 100 ms in playtest.

## Deliberately NOT building yet

- **Matchmaking, lobbies, NAT-traversal relays, dedicated servers** (online ships
  with direct IP + LAN discovery; the rest is post-Phase-8 backlog)
- Spectator mode (the replay format supports it; no UI yet)
- Console ports; anything beyond Win/Linux
- In-game editors or GUI mod tooling (mods are folders + text)
- Character customization / cosmetics systems / progression / unlocks
- Split-screen or multi-camera
- Localization plumbing
- Replay *viewer* (the replay data path exists for testing; UI does not)
- Workshop/mod-distribution integration; mod signing/security hardening beyond the sandbox
- LuaJIT swap (designed for, not executed)
- Production art/audio pipeline automation beyond `gltf2ozz` + ContentIndex

## Open questions that need playtesting

1. **Charge-shot risk curve:** how vulnerable should charging feel — is 40% move
   speed + hard-knockdown-on-hit too punishing to ever charge in traffic, or exactly
   the drama we want?
2. **Perfect Super Strike = truly unsavable?** Or a 2% miracle-save for keeper hero
   moments? (Affects how demoralizing supers feel at high skill.)
3. **Slide-tackle steal vs. loose-ball pop split** — does direct stealing make slides
   strictly dominant over lunges?
4. **Keeper parry frequency:** what catch/parry ratio maximizes scramble excitement
   without making keepers feel incompetent?
5. **Item pacing:** spawn cadence and whether trailing teams get item-luck pity
   weighting (rubber-banding is a philosophy question).
6. **Fence slam duration (90 ticks):** hilarious or rage-inducing at 4v5? Does it
   need diminishing returns per victim?
7. **Ball-relative AI offsets vs. human expectations:** do AI runs read as
   intentional (can humans *anticipate* the pass lane opening)?
8. **Camera zoom range:** how far can `zoomMax` pull back before charge meters and
   item pickups become unreadable at couch distance?
9. **Match length default (3:00 halves):** right for the scoring rate the tuning
   lands on?
10. **Human player switching** (nearest-to-ball button): does it need Strikers-style
    pass-follows-switch or cursor pre-selection?
11. **Per-tick mod budget (200k instructions):** generous enough for ambitious total
    conversions, tight enough to protect the tick? Needs real mod-author data from
    the example-mod playtest.
12. **All-captain robot squad:** with four super-capable carriers, is charge-state
    vulnerability enough of a governor, or does the per-team super cooldown knob
    (default 0) need a real value — or a meter/cost system — to prevent super spam?
13. **Auto-switch defaults and feel:** is `OnPass` the right default, or does
    losing control of the passer mid-run frustrate more than it helps? Does
    `Full` (switching on possession loss too) read as helpful or as the game
    grabbing the stick? And is release-time handover enough flight time to line
    up a one-timer, or does it need a brief control-assist on the receiver?
14. **Multi-human switching etiquette:** with 3–4 humans on one team, does
    nearest-unclaimed switching cause claim-stealing frustration (does it need
    Strikers-style pass-follows-switch per human)?
15. **Perfect Pass tuning:** window length (45 ticks?), `f_finish` 0.25 — should a
    perfect one-timer feel *near*-unsavable, and if so does it eclipse Super
    Strikes as the dominant scoring path (the original balanced them as parallel
    threats)?
16. **Online feel:** best default input delay (0–3 ticks) vs rollback artifacts for
    tackle/one-timer timing at typical 60–120 ms ping; and which juice must be
    confirmation-gated vs speculative (goal horn definitely gated — what else)?
