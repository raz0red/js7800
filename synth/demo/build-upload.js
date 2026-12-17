// Builds a cart that hands one whole, unmodified MIDI file to the sound chip.
// node build-upload.js song.mid "TITLE" "COMPOSER" out.a78 [path to dasm]
// Run build.js once first (it makes build/font.inc).
const fs = require('fs'), path = require('path'), cp = require('child_process');
const [mid, title, by, out, dasm] = process.argv.slice(2);
const song = fs.readFileSync(path.resolve(mid)), outFile = path.resolve(out);
process.chdir(__dirname);
if (song.toString('latin1', 0, 4) != 'MThd') throw mid + ' is not a MIDI file';
if (song.length > 65535) throw 'the song is over 64K';

// The channels' first instruments, for the names on the screen
const src = fs.readFileSync('build.js', 'utf8');
const { GM, readMidi } = new Function('fs', src.slice(src.indexOf('const GM ='), src.indexOf('const MAX_PER_FRAME')) +
  src.slice(src.indexOf('function readMidi'), src.indexOf('const text =')) + ';return { GM, readMidi }')(fs);
fs.writeFileSync('build/song.mid', song);
const prog = {}, used = new Set();
for (const { msg } of readMidi('build/song.mid')) {
  const c = msg[0] & 15, k = msg[0] & 0xF0;
  if (k == 0xC0 && !(c in prog)) prog[c] = msg[1];
  if (k == 0x90 && msg[2]) used.add(c);
}
const text = (s, n, center) => {
  s = s.slice(0, n);
  if (center) s = ' '.repeat((n - s.length) >> 1) + s;
  return [...s.padEnd(n)].map(c => { const v = c.charCodeAt(0) - 32; return v >= 0 && v < 96 ? v : 0; });
};
const row = s => ' .byte ' + text(s, 32, true).join(',');
let names = '';
for (let c = 0; c < 16; c++) {
  const n = !used.has(c) ? '-' : c == 9 ? 'Drums' : GM[prog[c] || 0] || 'Program ' + (prog[c] + 1);
  names += ' .byte ' + text(String(c + 1).padStart(2, '0') + ' ' + n, 16).join(',') + '\n';
}
fs.writeFileSync('build/udata.inc', `SONGLEN = ${song.length}
txthead${row('THE CHIP IS PLAYING THIS')}
txttitle${row(title)}
txtby${row(by)}
txtfoot${row('FIRE: PAUSE')}
txtnone${row('NO EMPTY-32 FOUND')}
txtnames
${names}`);

const r = cp.spawnSync(dasm || 'F:/work/wii/chip7800/tools/dasm.exe', ['upload.asm', '-f3', '-obuild/upload.bin'], { encoding: 'utf8' });
if (r.error) throw r.error;
const code = fs.readFileSync('build/upload.bin');
if (r.status || code.length != 16384) { console.log(r.stdout); throw 'code size ' + code.length; }
const rom = Buffer.alloc(8 * 16384, 0xFF);
song.copy(rom, 0);
code.copy(rom, rom.length - 16384);
const h = Buffer.alloc(128);
h[0] = 1;
h.write('ATARI7800', 1, 'latin1');
h.write('EMPTY-32 Player Test', 17, 'latin1');
h.writeUInt32BE(rom.length, 49);
h[54] = 0x02;           // SuperGame bank switching
h[55] = h[56] = 1;      // joysticks
{ const at = rom.indexOf(Buffer.alloc(256, 0xFF)); if (at < 0 || at >= rom.length - 0x4000) throw new Error('no room for the label'); rom.write('EMPTY32\0', at + 128, 'latin1'); } // the label emulators look for (no header value)
h.write('ACTUAL CART DATA STARTS HERE', 100, 'latin1');
fs.writeFileSync(outFile, Buffer.concat([h, rom]));
console.log(`${outFile}: ${rom.length / 1024}K, song ${song.length} bytes`);
