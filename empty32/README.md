# EMPTY-32 in JS7800 (test fork)

[EMPTY-32](https://github.com/msaarna/empty32) by Mike Saarna as a cart sound device.
GPL-2.0-only, see LICENSE and LICENSING.md.
`src`, `tables` and `bank` are unmodified copies (commit f44b55d).

| Address | |
|---|---|
| `$0410` write | MIDI byte |
| `$0411` read | bit 7 = buffer full, bits 0-6 = `$32` |

Enabled by bit 1 of .a78 header byte 63. The addresses and the bit are placeholders.
Bytes go through a 256-byte buffer to the synth at MIDI speed (31250 baud, about 52 bytes a frame).

- Build the wasm (BupChip + EMPTY-32): see `bupboop/build.sh`
- Build the ROM: `node empty32/demo/build.js`; add `.mid` files in `demo/tunes.json`
- Run: `npx http-server site/deploy -p 8123`, then http://localhost:8123/?cart=roms/empty32.a78

The Doom song is not in the repo: get `midi/e1m1.mid` from the shareware WAD with
`node wad2mid.js doom1.wad D_E1M1 midi/e1m1.mid`, or take it out of `tunes.json`.
The other tunes are public-domain editions from mutopiaproject.org. The font is font8x8 (public domain).
