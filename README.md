# NUAGE FM-1

A granular cloud for the **M-VAVE FM-1**. Play a sound into the FM-1 over the USB cable (from a computer or a
phone), and four streams turn it into grains: position, size, density, pitch, spray, scan, width; a resonant filter, a ping-pong delay, a room; two LFOs;
the keys play it in transpose, mono or four-voice poly; grains on the beat of an inner tempo or a MIDI clock.
Bluetooth audio out to headphones or a speaker.

Built on the platform of [PlayLoop FM](https://github.com/perplex-on/playloop-fm) (Bluetooth audio fork), itself on
[Felucca](https://github.com/hugelton/Felucca) and felucca-bsp. GPL-3.0 (see LICENSE and LICENSES/).

## Controls

| | |
|---|---|
| HOME | the cloud |
| REC | the catch page; REC again: arm (it starts with the sound), REC again: stop |
| GLO | FX (filter, delay, tempo); again: Bluetooth |
| LFO | the two LFOs |
| ENV | the keys (envelope, mode, hold) |
| K1..K4 | CLOUD: the selected stream's POS SIZE DENS PITCH (EDIT held: SPRAY SCAN WIDTH LEVEL) |
| SELECT | the stream (1..4); on LFO: LFO 1 / 2 |
| ALGO | the room (EDIT held, on CLOUD: the stream's wander) |
| PRESETS | the grains' shape (EDIT held, on CLOUD: how often grains play backwards) |
| SEQ | the stream on the beat: DENS becomes a division, 1/1 .. 1/64 (EDIT+SEQ: dice the stream); on LFO: sync |
| PLAY | the cloud on / off |
| SCL | the scale page; EDIT+SCL: the stream on / off |
| F#5 (the last black key) | freeze: held, while held; tapped, latched (a snowflake on the cloud page) |
| FX | the PERFORM page (the effects on the white keys, the cloud above), and back; EDIT+FX: every effect off |
| ARP | the keys' mode: transpose, mono, poly |
| keys | the pitch (C4: as caught), OCT-/OCT+ the octave; MIDI notes in (USB, the jack) play too |

FX page: K1 FILTER (left of the middle a low-pass closes, right a high-pass), K2 RESO, K3 TIME (5..80 ms, then
1/32 .. 1/4 of the tempo; ~0.37 s at most), K4 FEEDBACK. EDIT held: K1 MIX, K2 TONE, K3 ROOM, K4 TEMPO. A MIDI clock
(USB, the jack, Bluetooth MIDI) leads the tempo while it comes; START sets the beat to its start.

LFO page: K1 RATE (Hz, or a division on the beat), K2 SHAPE (sine, triangle, saw, ramp, square, S&H, drift), K3
DEPTH (+/-), K4 DEST (POS SIZE DENS PITCH SPRAY WIDTH LEVEL of one stream or all, or FILTER RESO TIME FEEDBACK
ROOM). EDIT held: K1 sync, K4 which stream.

KEYS page: K1 ATTACK, K2 RELEASE, K3 MODE, K4 HOLD (the keys latch; a second press lets go).

SCALE page: K1 KEY (the tonic), K2 SCALE (chromatic, major, minor, harmonic and melodic minor, dorian, phrygian,
lydian, mixolydian, pentatonic, minor pentatonic, hijaz, blues, in sen, whole tone, fifths, octaves), K3 SPREAD (each
grain a note of the scale at random, up to two octaves around), K4 TUNE. Every grain's pitch (the stream's, the
keys', an LFO on PITCH) lands on the scale. After a catch NUAGE listens for the sound's note (YIN) and tunes it onto
the nearest C, so a key plays the note it says; a chord or a noise has no clear note: tune it by hand. EDIT held: K1
KEYMAP (the keys play the scale's degrees), K4 right: find the note again, left: tune 0 (as caught).

PERFORM (FX): the white keys F3 .. C5 play twelve effects, on while held, latched by a tap (a press lets a latched
one go); K1..K4 the last one touched (EDIT held: the stream's POS SIZE DENS PITCH):
FREEZE; REPEAT (rate 1/4 .. 1/64, length, pitch steps a repeat, spray); BACK (speed); TAPE (time, depth, wow, spin-up
when let go); OCT +; OCT -; CHAOS (pitch range, on the scale if one is set; spray, backwards, more); SWARM (dense,
small, detune, width); CRUSH (bits, rate, drive, mix); GATE (rate, duty, depth, smooth); THROW (into the delay: time,
feedback, tone, send); SPACE (the room's lines at a quarter of the rate, a dark hall: decay, dark, mix, low cut).
Their knobs are saved. The sound on the cloud page swells and trembles where the grains hit it.

On the catch page: K1 LO (8 bit 32 kHz, ~9.2 s) or HI (16 bit 44.1 kHz, ~3.3 s), K2 hear the cable.

A save from 0.1 or 0.2 loads into 0.3 (its sound and settings; the new ones start at their defaults).

## Build

`python3 tools/build.py --bta` (see BUILDING.md for the toolchain). Host simulator: `host/nu_sim.c`.
