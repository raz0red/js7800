// Builds empty32.a78 from tunes.json.  node build.js [path to dasm]
// Add any .mid file to tunes.json to put it in the ROM (512K at most).
const fs = require('fs'), cp = require('child_process');
process.chdir(__dirname);
const DASM = process.argv[2] || 'F:/work/wii/chip7800/tools/dasm.exe';
const GM = ('Grand Piano,Bright Piano,Elec Grand,Honky-Tonk,E.Piano 1,E.Piano 2,Harpsichord,Clavinet,' +
  'Celesta,Glockenspiel,Music Box,Vibraphone,Marimba,Xylophone,Tubular Bell,Dulcimer,' +
  'Drawbar Organ,Perc Organ,Rock Organ,Church Organ,Reed Organ,Accordion,Harmonica,Bandoneon,' +
  'Nylon Guitar,Steel Guitar,Jazz Guitar,Clean Guitar,Muted Guitar,Drive Guitar,Dist Guitar,Harmonics,' +
  'Acoustic Bass,Finger Bass,Pick Bass,Fretless Bass,Slap Bass 1,Slap Bass 2,Synth Bass 1,Synth Bass 2,' +
  'Violin,Viola,Cello,Contrabass,Tremolo Str,Pizzicato,Harp,Timpani,' +
  'Strings 1,Strings 2,Syn Strings 1,Syn Strings 2,Choir Aahs,Voice Oohs,Synth Voice,Orch Hit,' +
  'Trumpet,Trombone,Tuba,Mute Trumpet,French Horn,Brass,Synth Brass 1,Synth Brass 2,' +
  'Soprano Sax,Alto Sax,Tenor Sax,Baritone Sax,Oboe,English Horn,Bassoon,Clarinet,' +
  'Piccolo,Flute,Recorder,Pan Flute,Bottle,Shakuhachi,Whistle,Ocarina').split(',');
const MAX_PER_FRAME = 48;       // the wire carries about 52

function readMidi(file) {
  const b = fs.readFileSync(file);
  if (b.toString('latin1', 0, 4) != 'MThd') throw file + ' is not a MIDI file';
  const div = b.readUInt16BE(12);
  if (div & 0x8000) throw file + ': SMPTE time is not supported';
  let pos = 8 + b.readUInt32BE(4), seq = 0;
  const ev = [];
  while (pos + 8 <= b.length) {
    const id = b.toString('latin1', pos, pos + 4), end = pos + 8 + b.readUInt32BE(pos + 4);
    pos += 8;
    if (id != 'MTrk') { pos = end; continue; }
    let t = 0, run = 0;
    const vl = () => { let v = 0, c; do { c = b[pos++]; v = v * 128 + (c & 127); } while (c & 128); return v; };
    while (pos < end) {
      t += vl();
      let s = b[pos];
      if (s & 0x80) pos++; else s = run;
      if (s == 0xFF) {
        const type = b[pos++], n = vl();
        if (type == 0x51) ev.push({ t, seq: seq++, tempo: b.readUIntBE(pos, 3) });
        pos += n;
      } else if (s == 0xF0 || s == 0xF7) {
        const n = vl();
        ev.push({ t, seq: seq++, msg: (s == 0xF0 ? [0xF0] : []).concat([...b.slice(pos, pos + n)]) });
        pos += n;
      } else {
        run = s;
        const n = (s & 0xE0) == 0xC0 ? 1 : 2;
        ev.push({ t, seq: seq++, msg: [s, ...b.slice(pos, pos + n)] });
        pos += n;
      }
    }
    pos = end;
  }
  ev.sort((x, y) => x.t - y.t || x.seq - y.seq);
  let us = 0, last = 0, tempo = 500000;
  for (const e of ev) {
    us += (e.t - last) * tempo / div; last = e.t;
    if (e.tempo) tempo = e.tempo;
    e.frame = Math.round(us * 60 / 1e6);
  }
  return ev.filter(e => e.msg);
}

const text = (s, n, center) => {
  s = s.slice(0, n);
  if (center) s = ' '.repeat((n - s.length) >> 1) + s;
  return [...s.padEnd(n)].map(c => { const v = c.charCodeAt(0) - 32; return v >= 0 && v < 96 ? v : 0; });
};

function convert(t) {
  const ev = readMidi(t.file), prog = {}, used = new Set();
  for (const e of ev) {
    const ch = e.msg[0] & 15, k = e.msg[0] & 0xF0;
    if (k == 0xC0) {
      if (t.programs && ch in t.programs) e.msg[1] = t.programs[ch];
      if (!(ch in prog)) prog[ch] = e.msg[1];
    }
    if (k == 0x90 && e.msg[2] == 0) e.msg = [0x80 | ch, e.msg[1], 64];
    else if (k == 0x90) used.add(ch);
  }
  // "programs" also covers channels with no program change of their own
  for (const c in t.programs || {}) if (!(c in prog)) {
    prog[c] = t.programs[c];
    ev.unshift({ frame: 0, msg: [0xC0 | c, prog[c]] });
  }
  const out = [...text(t.title, 32, true), ...text(t.by, 32, true)];
  for (let c = 0; c < 16; c++) {
    const name = !used.has(c) ? '-' : c == 9 ? 'Drums' : GM[prog[c] || 0] || 'Program ' + (prog[c] + 1);
    out.push(...text(String(c + 1).padStart(2, '0') + ' ' + name, 16));
  }
  // GM System On, then let the synth settle
  const on = [0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7];
  out.push(on.length, ...on, 0xFD, 5);
  let frame = 0, i = 0, late = 0, idle = 0;
  // $FD n takes n + 1 frames
  const flush = () => {
    while (idle) {
      const n = Math.min(idle, 250);
      if (n == 1) out.push(0); else out.push(0xFD, n - 1);
      idle -= n;
    }
  };
  while (i < ev.length) {
    const now = [];
    while (i < ev.length && ev[i].frame <= frame &&
           (now.length == 0 || now.length + ev[i].msg.length <= MAX_PER_FRAME)) {
      late = Math.max(late, frame - ev[i].frame);
      now.push(...ev[i++].msg);
    }
    if (now.length > 250) throw t.file + ': a SysEx is too long';
    if (now.length) { flush(); out.push(now.length, ...now); } else idle++;
    frame++;
  }
  idle += 120; flush(); out.push(0xFE);
  console.log(`${t.title}: ${(frame / 60).toFixed(0)} s, ${out.length} bytes, ${used.size} channels, latest event ${late} frames late`);
  return out;
}

fs.mkdirSync('build', { recursive: true });
const tunes = JSON.parse(fs.readFileSync('tunes.json', 'utf8'));
let data = [];
const at = [];
for (const t of tunes) { at.push(data.length); data = data.concat(convert(t)); }

let banks = 8;
while ((banks - 1) * 16384 < data.length) banks *= 2;
if (banks > 32) throw 'The tunes do not fit in 512K';

const row = s => ' .byte ' + text(s, 32, true).join(',');
fs.writeFileSync('build/data.inc', `NTUNES = ${tunes.length}
tunebnk .byte ${at.map(a => a >> 14)}
tunelo .byte ${at.map(a => a & 255)}
tunehi .byte ${at.map(a => 0x80 + ((a >> 8) & 63))}
txthead${row('EMPTY-32 ON THE ATARI 7800')}
txtfoot${row('LEFT/RIGHT: CHANGE TUNE')}
txtnone${row('NO EMPTY-32 FOUND')}
`);

// One page per line, bottom line first (MARIA counts down)
const glyphs = fs.readFileSync('font8x8_basic.h', 'utf8').split('\n')
  .filter(l => /^\s*\{\s*0x/.test(l)).map(l => l.match(/0x[0-9A-Fa-f]{2}/g).slice(0, 8).map(Number));
if (glyphs.length != 128) throw 'font: ' + glyphs.length;
const rev = v => parseInt(v.toString(2).padStart(8, '0').split('').reverse().join(''), 2);
let inc = '';
for (let l = 7; l >= 0; l--) {
  for (let c = 0; c < 256; c += 32) {
    const r = [];
    for (let k = c; k < c + 32; k++) r.push(k < 96 ? rev(glyphs[k + 32][l]) : k == 96 && l < 6 ? 0xFC : 0);
    inc += ' .byte ' + r.join(',') + '\n';
  }
}
fs.writeFileSync('build/font.inc', inc);

const r = cp.spawnSync(DASM, ['player.asm', '-f3', '-obuild/player.bin', '-sbuild/player.sym'], { encoding: 'utf8' });
if (r.error) throw r.error;
const code = fs.existsSync('build/player.bin') ? fs.readFileSync('build/player.bin') : [];
if (r.status || code.length != 16384) { console.log(r.stdout); throw 'code size ' + code.length; }

const rom = Buffer.alloc(banks * 16384, 0xFF);
Buffer.from(data).copy(rom, 0);
code.copy(rom, rom.length - 16384);

const h = Buffer.alloc(128);
h[0] = 1;
h.write('ATARI7800', 1, 'latin1');
h.write('EMPTY-32 Test', 17, 'latin1');
h.writeUInt32BE(rom.length, 49);
h[54] = 0x02;           // SuperGame bank switching
h[55] = h[56] = 1;      // joysticks
{ const at = rom.indexOf(Buffer.alloc(256, 0xFF)); if (at < 0 || at >= rom.length - 0x4000) throw new Error('no room for the label'); rom.write('EMPTY32\0', at + 128, 'latin1'); } // the label emulators look for (no header value)
h.write('ACTUAL CART DATA STARTS HERE', 100, 'latin1');
fs.writeFileSync('empty32.a78', Buffer.concat([h, rom]));
console.log(`empty32.a78: ${rom.length / 1024}K`);
