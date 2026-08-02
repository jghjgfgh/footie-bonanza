#!/usr/bin/env bash
#
# Builds a self-contained Linux tarball for handing to somebody else.
#
# There are no shared libraries to bundle. raylib, GLFW, Jolt, Lua, ozz, ENet and
# xxhash are all compiled into the binary, and the only things it links against are
# libc, libm, libstdc++ and libgcc. X11, OpenGL and ALSA/PulseAudio are opened by
# name at runtime rather than linked, so they must exist on the target machine —
# which on any desktop Linux they do, and shipping our own copies of them would be
# actively worse than using the system's.
#
# What does have to travel with the binary is content: assets/, tuning/ and mods/.
# The game looks for them beside the executable (walking upward), so a flat folder
# works. And they are not optional for online play — the parity handshake hashes
# every tuning table and every mod's script source, so two players with different
# content are refused before kickoff rather than desyncing later.
#
# Usage:
#   tools/package-linux.sh [output-directory]

set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
outdir="${1:-$root/dist}"
build="$root/build/package"

name="footie-bonanza-linux-x86_64"
stage="$outdir/$name"

echo "==> configuring"
cmake -S "$root" -B "$build" \
      -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DFOOTIE_BUILD_TESTS=OFF \
      -DFOOTIE_PORTABLE=ON \
      -DCMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc" \
      > /dev/null

echo "==> building"
cmake --build "$build" --target footie_game footie_headless -j"$(nproc)" > /dev/null

binary="$build/game/footie"
[ -x "$binary" ] || { echo "no binary at $binary" >&2; exit 1; }

echo "==> staging"
rm -rf "$stage"
mkdir -p "$stage"
cp "$binary" "$stage/footie"
# The pad-mapping database, beside the binary where the game looks first. A pad
# unknown to the windowing layer's built-in list has dead buttons without it.
cp "$build/game/gamecontrollerdb.txt" "$stage/gamecontrollerdb.txt"
# Shipped alongside the game so a desync can be diagnosed without networking:
# same seed, same tick count, two machines, compare the hash.
cp "$build/headless/footie-headless" "$stage/footie-headless"
# Symbols are most of the size and are only useful with the matching source, so
# the shipped binary is stripped and the debug half stays here.
objcopy --only-keep-debug "$stage/footie" "$outdir/$name.debug" 2>/dev/null || true
strip --strip-debug "$stage/footie" 2>/dev/null || true
strip --strip-debug "$stage/footie-headless" 2>/dev/null || true

cp -r "$root/assets" "$root/tuning" "$root/mods" "$stage/"

cat > "$stage/README.txt" <<'TXT'
Footie Bonanza — Linux test build
=================================

Run it:

    ./footie

Everything it needs is in this folder. No installation, no libraries to copy.

Playing online
--------------

One person hosts, the other joins.

  1. Press Enter (or A on a pad) to join a player slot.
  2. Arrow down to "Match" and press Right to pick "host online" or "join online".
  3. Joining: arrow down to "Address". A host on the same network shows up there
     by itself — Left/Right steps through everyone found. Otherwise press Enter,
     type the host's IP, Enter.
  4. F1 to kick off. The host should do this once the joiner has connected.

While you wait, the lobby shows both machines side by side — name, build, ping,
and the mods each is running — and says whether the content matches. Escape backs
out. If a match desyncs, each machine writes footie-desync-*.txt beside the game:
send both files with any report, they are most of the diagnosis.

Arrow keys drive the settings; A and D swap your team.

Or from the command line, which skips the menus:

    ./footie --host                        # machine A
    ./footie --join 192.168.1.23           # machine B, the host's address

The port is 7777 UDP unless --port says otherwise, and LAN discovery listens on
7776 UDP. On the same LAN it usually just works; across the internet the host
needs UDP 7777 forwarded, because there is no relay or NAT punchthrough yet.

Both machines must be running the *same build* with the *same* tuning/ and mods/
folders. The handshake checks that and refuses the session with a readable
reason if they differ — do not edit one side's tuning and not the other's.

While playing, the top right shows the round trip. If it turns amber the game is
waiting on the network rather than guessing further ahead; that is deliberate.

If it desyncs
-------------

The game checks, at kickoff and then continuously, that both machines are
simulating the same match, and ends the session rather than letting two people
play two different matches without being told. What it says matters:

  "did not start from the same match"
      The two machines built different worlds before a single tick was played.
      Almost always different builds — check that `./footie --help` came from the
      same tarball on both machines.

  "desynced ... at tick N"  (N greater than zero)
      They started identically and drifted apart during play. That points at the
      machines rather than at the build. To confirm it, run this on both:

          ./footie-headless --ticks 3600 --quiet

      Same seed, same ticks, no networking. If the two hashes differ, the two
      CPUs are computing different answers to the same arithmetic — please send
      both lines along with what CPU each machine has.

Requirements
------------

A 64-bit desktop Linux with X11, OpenGL 3.3 and glibc 2.38 or newer (Ubuntu
24.04, Fedora 39, Debian 13 and anything later). On an older distribution it
will refuse to start with a message about GLIBC — that needs a build made on
that distribution rather than a file you can copy across.

GameCube controllers
--------------------

The official adapter (WUP-028, the one with two USB plugs) is supported directly:
plug it in and its ports appear as players, with A to join. It is read over USB
rather than as a joystick, because Linux does not create one for it.

That needs permission to talk to the device. Once, as root:

    cat > /etc/udev/rules.d/51-gcadapter.rules <<'RULE'
    SUBSYSTEM=="usb", ATTRS{idVendor}=="057e", ATTRS{idProduct}=="0337", MODE="0666"
    RULE
    udevadm control --reload-rules && udevadm trigger

Unplug and replug the adapter afterwards. Without the rule the game says so in the
log rather than pretending the adapter is broken.

Note that Dolphin and this game cannot both hold the adapter at once — whichever
claims it first keeps it.

The layout is the Super Mario Strikers manual's, and most buttons mean two
things depending on whether you have the ball:

    A        pass                  -- without the ball: switch player
    B        shoot                 -- without the ball: slide tackle
    Y        deke                  -- without the ball: the big hit
    X        use the power-up      Z  switch to the next one
    L (hold) turns A into the lob pass and B into the lob shot
    R (hold) turbo run
    C stick  flick to deke
    D-pad up call the keeper       Start  pause

The triggers are analog: a squeeze is enough, the click also counts.

Regular controllers
-------------------

Xbox- and PlayStation-shaped pads use the same letters the GameCube does —
A passes, B shoots, X uses the item, Y dekes:

    A / Cross      pass              -- without the ball: switch player
    B / Circle     shoot             -- without the ball: slide tackle
    Y / Triangle   deke              -- without the ball: the big hit
    X / Square     use the power-up  RB  switch to the next one
    LT (hold)      turns pass into the lob pass, shoot into the lob shot
    RT (hold)      turbo run
    Right stick    flick to deke
    LB             call the keeper   Start  pause

If your controller shows up in evdev (or works in other games) but does nothing
here, its GUID is missing from the windowing layer's mapping list. The game
loads gamecontrollerdb.txt from beside the binary at startup — it ships in this
tarball; keep it next to ./footie. A custom mapping in the
SDL_GAMECONTROLLERCONFIG environment variable (the same one Dolphin and SDL
games honour) is loaded last and wins. The log says which pads are visible.

Everything on this page can be rebound: Escape -> Controls lists keyboard,
gamepad and GameCube columns side by side, and rebinding a GameCube button works
the same way as the others — pick the row, press the button.

Useful keys
-----------

    Escape   pause menu, keybinds, audio
    F1       start the match / toggle the fence debug view
    F5       put the ball back on the centre spot
    F6       restart the match
    F8       cycle slow motion, for practising Super Strike timing
TXT

echo "==> archiving"
tar -C "$outdir" -czf "$outdir/$name.tar.gz" "$name"

printf '\n%s\n' "packaged: $outdir/$name.tar.gz ($(du -h "$outdir/$name.tar.gz" | cut -f1))"
printf '%s\n' "debug symbols kept separately: $outdir/$name.debug"
printf '\nlinks against:\n'
ldd "$stage/footie" | sed 's/^/    /'
printf '\nneeds at runtime (opened by name, not linked): libX11, libGL, libasound or libpulse\n'
printf 'glibc floor: %s\n' "$(objdump -T "$stage/footie" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)"
