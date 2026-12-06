# Built-in netplay (lockstep) — design

Status: prototype working on one PC, 2026-12-06 (uncommitted, Windows build,
developer switch only). See "Prototype results" at the end.

## The idea in one paragraph

Both PCs run the whole game. Every 1/60 s frame, each PC sends the other the
state of its own controllers. A frame only runs once both PCs have the inputs
for it, so both games see exactly the same controller presses on exactly the
same frames. Because the game is now deterministic (same inputs → same frames,
proven on three boots through the attract demo), the two games stay identical
without ever sending game state. Only controller data crosses the network:
a few hundred bytes a second.

This is the "delay-based lockstep" model of classic netplay (Kaillera, early
emulator netplay). Rollback (GGPO style) is out of scope: it needs saving and
restoring the whole machine (64 MB guest RAM plus GPU, APU, USB and kernel
state on the host side) several times a frame.

## What we already have

| Piece | Where | State |
|---|---|---|
| Frame boundary, once per game frame | `nhl_det_34000` wraps `sub_00034000` (pad update) | works |
| Virtual clock, frame-exact game timer | `overrides/kernel_hal.c` | works |
| APU locked to 25 frames per game frame | `overrides/apu_core.c` | works |
| One vblank per frame, interrupts run at the boundary | `kernel_bridge.c`, `kernel_hal.c` | works |
| Deterministic start-up (before frame 1) | game-thread vblanks and APU grants | works |
| Game-data hash (masked .data/.bss) | `nhl_det_masked_hash` + `mask.bin` | works |
| Pad read hook | `sub_002F7831` (XAPI XInputGetState) wrapper | works |

## 1. Where the inputs go in

Today a controller press travels: SDL → `overrides/xinput_device.c` → the
emulated USB gamepad → the OHCI host thread → the USB interrupt and DPC →
XAPI's buffers in guest RAM → the game's `XInputGetState`. The USB part runs
on host timing, so the frame a press lands on differs between PCs.

In netplay the game's `XInputGetState` (our `sub_002F7831` wrapper) returns
the **netplay input for the current frame** instead of what XAPI has:

- `dwPacketNumber` = frame number + 1, and the 18 bytes of `Gamepad`
  (buttons, 8 analog buttons, 2 sticks) from the agreed input for that frame
  and port.
- Every call between boundary N−1 and boundary N returns frame N's input,
  however many times the game asks.
- The emulated USB pads still exist (the game needs to see them plugged in)
  but are fed neutral input on both PCs, so XAPI's own work is the same on
  both even though its timing is not.

Local input is sampled once per frame on the game thread at the boundary,
from the same host source the USB pad uses today (`hitz_PadPeekNow`,
keyboard merged into the local player's pad as now).

## 2. Who owns which controller

The host assigns game ports at session start, for example:

| Session | Host PC | Guest PC |
|---|---|---|
| 1 v 1 (first target) | port 1 | port 2 |
| 2 v 2, two per PC | ports 1, 2 | ports 3, 4 |

A PC sends input only for its own ports; the other ports are always the
remote's or empty. Ports nobody owns are "connected, idle" on both PCs or
"not connected" on both, decided by the host and sent at start. Rumble
(`XInputSetState`) is played only for the ports a PC owns.

## 3. Input delay and the frame loop

At its boundary for frame N, a PC:

1. Samples its local pads and stores them as its input for frame **N + D**
   (D = input delay in frames).
2. Sends a packet (section 4).
3. Waits until it has the remote's input for frame **N + 1** (the frame about
   to run), then lets the game continue.

Input delay D hides the network delay: a press made now takes effect D frames
later on both PCs. With D = ⌈one-way latency / 16.7 ms⌉ + 1, the input for a
frame has normally arrived before it is needed and nobody waits.

| Connection | Typical round trip | D | Delay felt |
|---|---|---|---|
| Same LAN | < 5 ms | 2 | 33 ms |
| Same city, Tailscale direct | 20–40 ms | 2–3 | 33–50 ms |
| Across the country | 60–90 ms | 4–5 | 67–83 ms |

D is measured during the handshake (ping a few times) and fixed for the
session; a setting can override it. Inputs for frames 1…D are "neutral" on
both PCs (the boot and intro movies don't care).

**Pacing.** The boundary already holds the game to 60 frames a second on the
host clock. Two PCs' clocks drift a little, so each packet carries the sender's
frame number; a PC that is consistently more than one frame ahead of the remote
adds a little wait (up to 1 ms a frame) until it isn't. Without this, the
faster PC would hit a full stall every few seconds instead.

**Stalls.** If the remote's input is late, the game thread waits at the
boundary (the picture holds, audio has a gap). After 0.5 s the game shows
"Waiting for <player>…"; after 10 s the session ends.

## 4. Network packets

UDP, one packet per frame each way, about 60 packets a second:

```
magic, session id
frame          the sender's current frame
inputs         its own ports' input for frames frame+D-7 … frame+D (the last 8)
ack            the newest frame it has the remote's input for
hash           (frame-H, hash of game data at that frame)   see section 5
```

Sending the last 8 frames' inputs every time means a lost packet costs
nothing; the next one carries the same inputs again. With one port, a packet is
about 8 × 18 + 40 ≈ 190 bytes: ~11 KB/s each way.

**Connecting.** First version: direct IP and port (default UDP 47610). The
host's port must be reachable: on the same LAN, or both PCs on Tailscale (the
setup already used for the test laptops), or a forwarded port. NAT hole
punching or a relay server is a later step.

**Handshake** (before the game starts), host and guest exchange and must
agree on:

- protocol version, game build id (exe hash), XBE hash;
- the settings that change the simulation (section 6);
- port ownership and input delay D;
- a start signal, after which both start the game.

## 5. Desync check

Each PC hashes the game data (the masked `.data`/`.bss` hash the determinism
test uses, about 2.4 MB, already computed in well under a millisecond) at every
frame and keeps the last 120. Each packet carries one recent hash. If a remote
hash doesn't match the local one for the same frame:

- the session stops at once with "Out of sync at frame N";
- both PCs write a desync report: the frame, both hashes, the session's input
  log, and a dump of the game data for that frame (`NHL_DET_DUMP` code).

Because the inputs are logged, a desync can be replayed offline on one PC
(section 8) to find the cause.

## 6. What must match on both PCs

The simulation must start from the same place, so the handshake compares and
the host's values win:

- **Game build:** same exe and XBE. A different version refuses to connect.
- **Save data that the game loads at boot** (settings, rosters, records on the
  emulated hard disk): the guest runs the session from a copy of the host's
  save folder in a temporary netplay folder, so its own saves are untouched.
  Saves the game writes during the session go to that copy and are thrown away.
- **Simulation settings forced in netplay:** lockstep on (`NHL_DET_VTIME`
  behaviour), display rate 60 Hz (no higher frame rate setting), flip pacing
  off, gate behaviour as tested.
- **Not compared** (presentation only): resolution, renderer, anti-aliasing,
  texture pack, widescreen look, volume, window mode. To verify: that the
  widescreen and UI work writes nothing the game reads back.

## 7. Session start: boot together

Both PCs start the game together, with lockstep from frame 1. The boot is
already deterministic before frame 1, so nothing needs to be exchanged there;
frame 1 waits until the remote has also reached frame 1. Players then go
through the menus together (either player can press buttons; both see the same
menus).

Joining a running game would mean transferring the whole machine state,
which is the same hard problem as rollback. Not planned.

UI (in the game's own look, no OS windows): "Host game" and "Join game" in the
Setup/settings window, before the game starts. While playing, a small overlay
line shows ping, input delay and "waiting" or "out of sync" messages.

## 8. Input log and replay (comes almost for free)

Writing each frame's agreed input to a file gives:

- **Replay:** run the game with the log instead of pads and get the exact
  same game again, on any PC.
- **Desync debugging:** replay the log on each PC with hashes on and see
  which one strays, and where.
- **Automatic tests** without people or two PCs: record once, replay many times.

## 9. Known risks

| Risk | Why | What we do |
|---|---|---|
| Different CPUs or compilers give different float results | recompiled x87/SSE code, any host math library calls | Windows ↔ Windows only at first; test champ (this PC) against the E6440 (Intel Haswell); desync check catches it |
| Determinism not yet tested during real play | tested on boot, intros and the attract demo; not yet in menus with input, in a match, or across saves | replay tests of recorded matches before the two-PC test |
| One-frame data blip at frame 7312 in one run | unexplained | find it during the replay tests |
| KeTickCount written in real time before frame 1 | ack thread | stop the ack thread writing it once lockstep is on |
| Guest reads back GPU results (fences, GET) | the ack thread advances them in real time | so far no effect seen; the desync check would show it |
| USB keeps running on host timing | needed for pads to appear | neutral input on both PCs; inputs come from netplay, not USB |
| Linux build | lockstep code is Windows-only so far | port after the Windows prototype |
| Stall when a window is dragged or the PC is busy | the game thread waits for nothing else | the other player waits; session ends only after 10 s |

## 10. Prototype plan (step 7)

1. Netplay core in a new `native/src/netplay.c`: UDP socket thread, input
   ring per port, handshake, packets, hashes, input log. Developer switch
   first: `NHL_NETPLAY=host:47610` / `NHL_NETPLAY=join:<ip>:47610`.
2. Boundary: `nhl_det_34000` calls `netplay_frame()` (sample, send, wait).
3. `sub_002F7831` wrapper returns the netplay input.
4. Replay mode (`NHL_NETPLAY=replay:<log>`) and a two-instance test on this PC
   (two copies of the game folder, localhost).
5. Two-PC test: this PC and the E6440 over Tailscale. 1 v 1, a full match,
   with the desync check on.
6. Then the Setup UI, the overlay line, save-folder copy, and the Linux port.

## Prototype results (2026-12-06)

Built: `src/netplay.c` (host / join / record / replay, frame scripts, input and
hash logs), the boundary call in `nhl_det_34000`, the pad hook in the
`sub_002F7831` wrapper (port = (state − 0x4DF640) / 22 mod 4), neutral USB pads
(`nhl_usb_neutral_pads`), two fixed pads in netplay (`RECOMP_USB_PADS=2`).

Two fixes the tests needed:

- **Match load hung in lockstep** at the same frame every run: the game thread
  polls DirectSound (lock 0x2DAA10) waiting for a sound, and audio only moved
  at frame boundaries. Now, past 20000 such calls in one frame, every 2000
  more run one frame's vblank, audio and DPCs on the spot (`nhl_ls_spin_note`,
  kernel_hal.c). Counted in game calls, so it lands at the same point on both PCs.
- **Host waiting at frame 1** for the guest let the 2-second boot fallback
  raise an extra vblank: held off during that wait (`nhl_pre_hold_fallback`).

Results on this PC:

| Test | Frames | Result |
|---|---|---|
| Record (scripted menus into a match), then replay of the log | 19,560 | identical except 8 single frames that came back in step next frame |
| Host + guest, two game folders, localhost, both pads scripted | 21,420 | identical every frame, 0 blips, no stalls, input logs identical |

The desync check ignores a mismatch that clears within 30 frames (counted as
a "blip" in the log); one that lasts is reported as out of sync.

Two PCs (2026-12-06): E6440 (i7-4610M, Win10) hosting, champ joining over
Tailscale, both pads scripted (player 1 picks Away, player 2 Home, then a
match): 27,000 frames, input logs identical, game data identical except 19
single-frame blips during the match, reported "in sync" throughout. Needed:
three USB-driver addresses masked from the hash (0x59854C, the XAPI transfer
descriptor free list head, and 0x596B20 / 0x596BA4); they are set at boot from
USB timing and differ between boots, not game state. The host can send to the
guest first (`NHL_NETPLAY_PEER`, guest `NHL_NETPLAY_LOCALPORT`) so neither PC
needed a firewall rule.

Open: the cause of the single-frame blips (more frequent in a match); the mask
file is still a test file and has to ship with the game.
