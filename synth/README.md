# EMPTY-32 in JS7800 (test fork)

[EMPTY-32](https://github.com/msaarna/empty32) by Mike Saarna as a cart sound device.
GPL-2.0-only, see LICENSE and LICENSING.md.
`src`, `tables` and `bank` are unmodified copies (commit f44b55d).

The game can send MIDI bytes itself:

| Address | Access | What it does |
|---|---|---|
| `$0410` | write | Sends one MIDI byte to the synth |
| `$0411` | read | Bit 7: 1 = buffer full, wait. Bits 0-6: always `$32` (synth is present) |

Or hand over a whole MIDI file, which the chip plays by itself:

| Address | Access | What it does |
|---|---|---|
| `$0412` | write | Command: 0 stop, 1 play once, 2 play looped, 3 pause, 4 resume, 5 new song (the file follows on `$0413`), 6 the same, packed (see `bupboop/empty32_glue.c`), `$10`-`$1F` pick meter channel, `$80`-`$FF` music volume, 7 new sound bank (follows on `$0413`; format in `bupboop/empty32_sounds.h`), `$20`-`$23` play a sound on voice 0-3 (the next command byte is its number), `$28`-`$2B` stop voice 0-3 |
| `$0412` | read | Bit 7: playing, bit 6: paused, bits 0-3: voices sounding |
| `$0413` | write | The MIDI file, byte by byte, no waiting (128K at most) |
| `$0413` | read | Meter level of the picked channel, 0-255 |

A CC 111 in the file marks the loop point; without one the song loops to its start.

Enabled by bit 1 of .a78 header byte 63. The addresses and the bit are placeholders.
Bytes sent to `$0410` go through a 256-byte buffer to the synth at MIDI speed (31250 baud, about 52 bytes a frame).

- Build the wasm (BupChip + EMPTY-32): see `bupboop/build.sh`
- Build the ROM: `node synth/demo/build.js`; add `.mid` files in `demo/tunes.json`
- Build a cart that uploads one MIDI file: `node synth/demo/build-upload.js song.mid "TITLE" "COMPOSER" out.a78`
- Run: `npx http-server site/deploy -p 8123`, then http://localhost:8123/?cart=roms/empty32.a78

The Doom song is not in the repo: get `midi/e1m1.mid` from the shareware WAD with
`node wad2mid.js doom1.wad D_E1M1 midi/e1m1.mid`, or take it out of `tunes.json`.
The other tunes are public-domain editions from mutopiaproject.org. The font is font8x8 (public domain).

`getthem.a78` plays a song from [wolfmidi](https://github.com/ericvids/wolfmidi) (music by Bobby Prince).
