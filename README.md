# NUAGE FM-1

A granular cloud for the **M-VAVE FM-1**. Play a sound into the FM-1 over the USB cable (from a computer or a
phone), and four streams turn it into grains: position, size, density, pitch, spray, scan, width, a room.
Bluetooth audio out to headphones or a speaker.

Built on the platform of [PlayLoop FM](https://github.com/perplex-on/playloop-fm) (Bluetooth audio fork), itself on
[Felucca](https://github.com/hugelton/Felucca) and felucca-bsp. GPL-3.0 (see LICENSE and LICENSES/).

## Controls

| | |
|---|---|
| HOME | the cloud; on the cloud: VISION, and back |
| REC | the catch page; REC again: arm (it starts with the sound), REC again: stop |
| GLO | Bluetooth |
| K1..K4 | the selected stream: POS SIZE DENS PITCH (EDIT held: SPRAY SCAN WIDTH LEVEL) |
| SELECT | the stream (1..4) |
| ALGO | the room |
| PRESETS | the grains' shape (soft .. sharp) |
| PLAY | the cloud on / off |
| SCL | the stream on / off |
| FX | freeze (hold, or tap to latch) |
| ENV | backwards: never, half, always |
| LFO | the stream wanders |
| SEQ | dice the stream |
| ARP | the keys gate the cloud (else they transpose it) |
| keys | the pitch while held (C4: as caught), OCT-/OCT+ the octave |

On VISION the cloud is drawn as light: every grain a spot on a glowing screen with an afterglow, fed back on
itself. Every control still plays the cloud; with EDIT held K1..K4 are TRAIL ZOOM TURN GLOW, ALGO the mode
(CLOUD: the sound left to right, pitch up and down; ORBIT: the sound around a circle, a ring a stream; RAIN: the
grains fall, the cloud's history down the screen; THREAD: one beam from grain to grain) and PRESETS the colours
(PAPER, ROSE, NIGHT, DAWN, ASH). A kick in the sound punches the zoom. FX frozen: the picture holds. A touch shows
the bar and the knobs for a moment.

On the catch page: K1 LO (8 bit 32 kHz, ~9.6 s) or HI (16 bit 44.1 kHz, ~3.5 s), K2 hear the cable.

## Build

`python3 tools/build.py --bta` (see BUILDING.md for the toolchain). Host simulator: `host/nu_sim.c`.
