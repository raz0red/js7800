// Takes a song out of a Doom WAD (MUS format) and writes a MIDI file.
// node wad2mid.js doom1.wad D_E1M1 midi/e1m1.mid
const fs = require('fs');
const [wad, name, out] = process.argv.slice(2);
const w = fs.readFileSync(wad);
let mus = null;
for (let i = 0, d = w.readUInt32LE(8); i < w.readUInt32LE(4); i++, d += 16) {
  if (w.toString('latin1', d + 8, d + 16).replace(/\0.*/, '') == name) {
    mus = w.slice(w.readUInt32LE(d), w.readUInt32LE(d) + w.readUInt32LE(d + 4));
  }
}
if (!mus || mus.toString('latin1', 0, 3) != 'MUS') throw name + ' not found';

const CTRL = [null, 0, 1, 7, 10, 11, 91, 93, 64, 67, 120, 123, 126, 127, 121];
const body = [], vol = new Array(16).fill(100);
const vlq = n => { const r = [n & 127]; while (n >>= 7) r.unshift((n & 127) | 128); return r; };
let p = mus.readUInt16LE(6), wait = 0;
const emit = (...b) => { body.push(...vlq(wait), ...b); wait = 0; };
for (let done = false; !done;) {
  const e = mus[p++], mc = e & 15, ch = mc == 15 ? 9 : mc >= 9 ? mc + 1 : mc;  // drums are 15 in MUS, 10 in MIDI
  switch ((e >> 4) & 7) {
    case 0: emit(0x80 | ch, mus[p++] & 127, 64); break;
    case 1: {
      const n = mus[p++];
      if (n & 128) vol[ch] = mus[p++] & 127;
      emit(0x90 | ch, n & 127, vol[ch]);
      break;
    }
    case 2: { const b = mus[p++] << 6; emit(0xE0 | ch, b & 127, b >> 7); break; }
    case 3: emit(0xB0 | ch, CTRL[mus[p++]], 0); break;
    case 4: {
      const c = mus[p++], v = Math.min(mus[p++], 127);
      if (c == 0) emit(0xC0 | ch, v); else emit(0xB0 | ch, CTRL[c], v);
      break;
    }
    case 6: done = true; break;
    default: throw 'bad event at ' + p;
  }
  if (!done && (e & 128)) {
    let t = 0, b;
    do { b = mus[p++]; t = t * 128 + (b & 127); } while (b & 128);
    wait += t;
  }
}
emit(0xFF, 0x2F, 0);
// MUS runs at 140 ticks a second: 70 ticks a beat at 120 beats a minute
const head = Buffer.from([0x4D, 0x54, 0x68, 0x64, 0, 0, 0, 6, 0, 0, 0, 1, 0, 70, 0x4D, 0x54, 0x72, 0x6B, 0, 0, 0, 0]);
head.writeUInt32BE(body.length, 18);
fs.writeFileSync(out, Buffer.concat([head, Buffer.from(body)]));
console.log(`${out}: ${body.length} bytes`);
