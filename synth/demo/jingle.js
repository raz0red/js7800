// Writes midi/jingle.mid: Jingle Bells (James Pierpont, 1857, public domain),
// arranged for the EMPTY-32 demo.  node jingle.js
const fs = require('fs');
const Q = 96, BAR = Q * 4;
const ev = [];
const add = (t, ...msg) => ev.push({ t: Math.round(t), seq: ev.length, msg });
const note = (ch, t, n, len, vel) => {
  add(t, 0x90 | ch, n, vel);
  add(t + len, 0x80 | ch, n, 64);
};

const BELL = 0, BRASS = 1, CLAR = 2, STR = 3, TUBA = 4, CHOIR = 5, PIZZ = 6, DRUM = 9;
// channel: program, volume, pan, reverb
const SETUP = { [BELL]: [9, 124, 80, 70], [BRASS]: [61, 124, 54, 50], [CLAR]: [71, 122, 48, 50], [STR]: [48, 102, 74, 70],
  [TUBA]: [58, 118, 64, 30], [CHOIR]: [52, 96, 64, 80], [PIZZ]: [45, 118, 84, 50], [DRUM]: [0, 120, 64, 40] };
for (const c in SETUP) {
  const [p, vol, pan, rev] = SETUP[c];
  add(0, 0xC0 | c, p); add(0, 0xB0 | c, 7, vol); add(0, 0xB0 | c, 10, pan); add(0, 0xB0 | c, 91, rev);
}

const N = { C: 0, D: 2, E: 4, F: 5, 'F#': 6, G: 7, A: 9, B: 11 };
const pitch = s => N[s.slice(0, -1)] + 12 * (+s.slice(-1) + 1);
// "note:quarters" words
const parse = s => s.trim().split(/\s+/).map(w => { const [n, l] = w.split(':'); return [n, +(l || 1)]; });

const VERSE = parse(`D4 B4 A4 G4  D4:3 D4:.5 D4:.5  D4 B4 A4 G4  E4:4
  E4 C5 B4 A4  F#4:4  D5 D5 C5 A4  B4:4
  D4 B4 A4 G4  D4:4  D4 B4 A4 G4  E4:3 E4
  E4 C5 B4 A4  D5 D5 D5 D5  E5 D5 C5 A4  G4:2 D5:2`);
const CHORUS = parse(`B4 B4 B4:2  B4 B4 B4:2  B4 D5 G4:1.5 A4:.5  B4:4
  C5 C5 C5:1.5 C5:.5  C5 B4 B4 B4:.5 B4:.5  B4 A4 A4 B4  A4:2 D5:2
  B4 B4 B4:2  B4 B4 B4:2  B4 D5 G4:1.5 A4:.5  B4:4
  C5 C5 C5:1.5 C5:.5  C5 B4 B4 B4:.5 B4:.5  D5 D5 C5 A4  G4:4`);
const VCH = 'G G G C Am D D G G G G C Am D D G'.split(' ');
const CCH = 'G G G G C G A D G G G G C G D G'.split(' ');
// bass root and fifth, then three chord notes
const CHORD = { G: [43, 38, 59, 62, 67], C: [36, 43, 60, 64, 67], Am: [45, 40, 60, 64, 69], D: [38, 45, 60, 62, 66], A: [45, 40, 61, 64, 67] };

function melody(tune, ch, t, up, vel, short) {
  for (const [n, l] of tune) {
    note(ch, t, pitch(n) + up, l * Q * (short || 0.9), vel - (l < 1 ? 8 : 0));
    t += l * Q;
  }
}

function backing(chords, t, up, full) {
  chords.forEach((c, b) => {
    const at = t + b * BAR, [root, fifth, ...tri] = CHORD[c];
    note(TUBA, at, root + up, Q * 0.8, 100);
    note(TUBA, at + 2 * Q, fifth + up, Q * 0.8, 88);
    for (const n of tri) {
      note(PIZZ, at + Q, n + up, Q * 0.5, 78);
      note(PIZZ, at + 3 * Q, n + up, Q * 0.5, 74);
      if (full) { note(STR, at, n + up, BAR * 0.97, 76); note(CHOIR, at, n + up, BAR * 0.97, 70); }
    }
  });
}

function drums(bars, t, level) {
  for (let b = 0; b < bars; b++) {
    const at = t + b * BAR;
    for (let i = 0; i < 8; i++) {           // sleigh bells
      note(DRUM, at + i * Q / 2, 83, Q / 4, i % 2 ? 58 : 92);
      if (level) note(DRUM, at + i * Q / 2, 54, Q / 4, i % 2 ? 34 : 58);
    }
    if (level < 1) continue;
    note(DRUM, at, 36, Q / 4, 96); note(DRUM, at + 2 * Q, 36, Q / 4, 88);
    if (level > 1) { note(DRUM, at + Q, 38, Q / 4, 78); note(DRUM, at + 3 * Q, 38, Q / 4, 82); }
    if (level > 1 && b == bars - 1) for (let i = 0; i < 4; i++) note(DRUM, at + 3 * Q + i * Q / 4, 38, Q / 8, 60 + i * 12);
    if (level > 1 && b % 8 == 0) note(DRUM, at, 49, Q, 84);
  }
}

let t = Q / 2;
drums(4, t, 0);                                                // intro: sleigh bells, then the last line
melody(CHORUS.slice(-9), BELL, t + 2 * BAR, 12, 88, 0.95);
t += 4 * BAR;
for (const [up, last] of [[0, false], [2, true]]) {            // twice, the second time a tone higher
  melody(VERSE, CLAR, t, up, 96);
  if (last) melody(VERSE, BELL, t, up + 12, 72, 0.5);
  backing(VCH, t, up, last); drums(16, t, 1);
  t += 16 * BAR;
  melody(CHORUS, BRASS, t, up, 100, 0.8);
  melody(CHORUS, BELL, t, up + 12, 92, 0.9);
  backing(CCH, t, up, true); drums(16, t, 2);
  t += 16 * BAR;
}
for (const n of [45, 57, 61, 64, 69]) note(n < 50 ? TUBA : BRASS, t, n, Q * 0.6, 112);   // final A chord
note(BELL, t, 93, BAR, 104); note(DRUM, t, 49, BAR, 108); note(DRUM, t, 36, Q, 108);
for (let i = 0; i < 8; i++) note(DRUM, t + i * Q / 4, 83, Q / 8, 100 - i * 8);

ev.sort((a, b) => a.t - b.t || (a.msg[0] >> 4 == 8 ? 0 : 1) - (b.msg[0] >> 4 == 8 ? 0 : 1) || a.seq - b.seq);
const vlq = n => { const r = [n & 127]; while (n >>= 7) r.unshift((n & 127) | 128); return r; };
const us = Math.round(60e6 / 200);                              // 200 beats a minute
const body = [0, 0xFF, 0x51, 3, us >> 16, (us >> 8) & 255, us & 255];
let last = 0;
for (const e of ev) { body.push(...vlq(e.t - last), ...e.msg); last = e.t; }
body.push(0, 0xFF, 0x2F, 0);
const head = Buffer.from([0x4D, 0x54, 0x68, 0x64, 0, 0, 0, 6, 0, 0, 0, 1, 0, Q, 0x4D, 0x54, 0x72, 0x6B, 0, 0, 0, 0]);
head.writeUInt32BE(body.length, 18);
for (const [name, tune] of [['verse', VERSE], ['chorus', CHORUS]]) {
  const beats = tune.reduce((s, x) => s + x[1], 0);
  if (beats != 64) throw name + ' has ' + beats + ' beats, not 64';
}
fs.writeFileSync(__dirname + '/midi/jingle.mid', Buffer.concat([head, Buffer.from(body)]));
console.log('midi/jingle.mid: ' + body.length + ' bytes');
