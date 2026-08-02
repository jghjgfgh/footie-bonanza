# Playtest checklist — the things only real hardware can answer

Everything below is implemented and green in CI; none of it has been felt.
This is the list of what a session on real machines needs to answer, with the
knobs to turn when the answer is "not quite". Bring: two Linux boxes on one
network, a WUP-028 adapter with a GameCube pad, and any Xbox/PS-shaped pad.

## 1. The online milestone (Phase 8's demo, never performed)

- [ ] Host from the setup screen on machine A. On machine B, the host should
      appear **in the address row by itself** within a couple of seconds
      (left/right cycles found hosts; the name shows beside the address).
- [ ] The lobby shows both machines' cards — names, builds, ping, the full mod
      list — and the green "both machines are running the same content" line.
      Escape backs out cleanly on both sides.
- [ ] Play a full 5v5 in the Thunder Dome. Watch the debug overlay's net lines
      (F3): rollback ticks/s should sit low and go amber only on real
      congestion; "ahead" should hover near the input delay.
- [ ] Mid-match, pull machine B's cable. A's match must continue (B's players
      go AI) rather than freeze. Reconnect and rejoin from B: it should land in
      the running match, and a bomb thrown before the drop should still mean
      something after it.
- [ ] Edit one mod on one machine (change any line in
      `mods/base-items/scripts/init.lua`), rejoin: the refusal must **name the
      mod** — "base-items 1.0.0 differs (same version, edited scripts)" — not
      quote hashes.
- [ ] If anything desyncs: each machine writes `footie-desync-tick*.txt`
      beside the game. Keep both files; they diff into a diagnosis.

## 2. The GameCube adapter (the layout is the manual's; the feel is untested)

Setup: the udev rule from the tarball README, then plug in. Input should feel
per-frame — a long-standing bug had the adapter polled once a second, fixed
2026-08-02; if aiming feels like syrup, that fix regressed.

- [ ] The manual's grammar: A passes (switches off-ball), B shoots (slides
      off-ball), Y dekes (big-hits off-ball), X uses the item, Z cycles it,
      L+A lob pass, L+B lob shot, R turbo, C-stick flick dekes.
- [ ] **Thresholds to judge by feel** (constants in
      `engine/render/src/input_devices.cpp`, `heldFromGcPad`): triggers count
      at 0.35 of travel, the C-stick flick at 0.6 deflection. Too hair-trigger
      or too stiff → change the numbers; if they need real iteration, promote
      them to `tuning/input.lua` so the loop is edit-save.
- [ ] Rebinding: Escape → Controls → GAMECUBE column; pick a row, press a GC
      button. The capture must not fire from a button that was already held.
- [ ] Hot-plug: unplug the pad mid-match and replug — the port should come
      back, without inheriting a stale stick centre (no drift).
- [ ] Dolphin conflict: if Dolphin is open, whichever claimed the adapter
      first keeps it, and the log should say so rather than looking broken.

## 3. Regular pads (same grammar, positional layout)

- [ ] The letters match the GameCube: A passes, B shoots, X uses the item,
      Y dekes; RB cycles the item; LT lobs; RT sprints; right-stick flick
      dekes; LB calls the keeper; Start pauses (and only pauses).
- [ ] An Xbox pad that is dead despite evdev seeing it means
      gamecontrollerdb.txt is not beside the binary — the log names every pad
      the windowing layer can see.
- [ ] Shared buttons in anger: deke with the ball, get tackled — no phantom
      big-hit afterward. Pass, and you must not switch away from your own pass.

## 4. Screens seen only through software GL

The layout tool verified these at 800x600–2560x1440 under llvmpipe
(`footie_layout_shot`, run under Xvfb). Confirm on a real GPU and monitor:

- [ ] Controls page: three columns inside the panel at your resolution.
- [ ] Lobby cards, setup screen's join row, match HUD and the item queue line.

## 5. The other half of the Definition of Done

- [ ] Windows: fresh clone, `cmake --preset msvc`, build, test. Linux half is
      proven (fresh-clone CI run, 2026-07-30); Windows has never been tried.
- [ ] If Windows works: a cross-platform online match decides assumption 7
      (cross-play vs same-platform matchmaking). The determinism suite and the
      det_math layer exist precisely to make this a yes.

## Reporting back

Balance impressions welcome but measure first:
`footie-headless --match-stats --matches 12 --difficulty N` is the instrument;
tuning lives in `tuning/*.lua` and reloads live. For anything that feels wrong
in netplay, the desync journals and `--net-debug`'s once-a-second log line are
the evidence worth keeping.
