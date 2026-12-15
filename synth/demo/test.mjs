// Headless test: runs the ROM in the real JS7800 code with the real wasm.
// node test.mjs <src copy with "type":"module"> <bupboop.js> <rom> <out dir> <frames> [frame:R ...]
// Writes out.wav and screenshots (PPM), and reports levels and speed.
import fs from 'fs'; import path from 'path'; import { pathToFileURL } from 'url'; import { createRequire } from 'module';
const [src, bup, rom, out, nframes, ...keys] = process.argv.slice(2);
const noop = () => {};
const el = () => new Proxy(function () {}, { get: (t, k) => (k === Symbol.toPrimitive ? () => 0 : el()), apply: () => el() });
const G = globalThis;
G.window = G; G.addEventListener = noop; G.removeEventListener = noop; G.AudioContext = undefined;
G.document = { createElement: el, createTextNode: el, addEventListener: noop, removeEventListener: noop, getElementById: () => null, body: el(), documentElement: el() };
G.getComputedStyle = () => ({}); G.localStorage = { getItem: () => null, setItem: noop }; G.requestAnimationFrame = noop;
delete G.fetch;
const M = createRequire(import.meta.url)(path.resolve(bup));
await new Promise(r => { if (M.calledRun) r(); else M.onRuntimeInitialized = r; });
G.Module = M;
const imp = p => import(pathToFileURL(path.resolve(src, p)).href);
const [P, Cart, Maria, Riot, Region, Events, Sound, E32] = await Promise.all(['prosystem/ProSystem.js', 'prosystem/Cartridge.js',
  'prosystem/Maria.js', 'prosystem/Riot.js', 'prosystem/Region.js', 'events.js', 'prosystem/Sound.js', 'prosystem/Empty32.js'].map(imp));
Events.fireEvent('init', { canvas: el(), mainContainer: el(), innerContainer: el(), controlsDiv: el(), keyboardData: new Array(32).fill(0), Region, debug: false });
Events.fireEvent('highScoreCallbackChanged', { getRom: () => null, loadSram: cb => cb([]), write: noop });
const cart = new Uint8Array(fs.readFileSync(rom));
Cart.Load(cart, cart.length);
Events.fireEvent('onCartridgeLoaded', Cart);
const area = Maria.displayArea, width = area.GetLength(), height = area.bottom - area.top + 1;
const surface = new Uint8Array(width * (height + 8));
Maria.SetSurface(surface);
const pal = Region.getNtscPalette(), RATE = 48000;
P.Reset(noop);
await new Promise(r => setTimeout(r, 50));
Sound.SetSampleRate(RATE);
const pcm = []; let peak = 0, clipped = 0, sum = 0, synth = 0, worst = 0, tia = 0;
Sound.SetStoreSoundCallback((s, ym, n, st) => {
  for (let i = 0; i < n; i++) for (let c = 0; c < 2; c++) {
    const v = st ? st[i * 2 + c] : 0; pcm.push(v); tia = Math.max(tia, s[i]);
    peak = Math.max(peak, Math.abs(v)); if (Math.abs(v) >= 0.999) clipped++; sum += v * v;
  }
});
const R0 = M._empty32_Render;
M._empty32_Render = (n, r) => { const t = performance.now(); const p = R0(n, r); const d = performance.now() - t; synth += d; worst = Math.max(worst, d); return p; };
fs.mkdirSync(out, { recursive: true });
const right = new Set(keys.map(Number)), shots = new Set([120, 600, ...keys.map(k => +k + 400)]);
const t0 = performance.now();
for (let f = 0; f < +nframes; f++) {
  const inp = new Array(17).fill(0);
  for (const k of right) if (f >= k && f < k + 5) inp[0] = 1;
  Riot.SetInput(inp);
  P.ExecuteFrame(inp);
  Sound.Store();
  if (shots.has(f)) {
    const rgb = Buffer.alloc(width * height * 3);
    for (let i = 0; i < width * height; i++) for (let c = 0; c < 3; c++) rgb[i * 3 + c] = pal[surface[i] * 3 + c];
    fs.writeFileSync(path.join(out, `f${f}.ppm`), Buffer.concat([Buffer.from(`P6 ${width} ${height} 255\n`), rgb]));
  }
}
const total = performance.now() - t0;
const w = Buffer.alloc(44 + pcm.length * 2);
w.write('RIFF', 0); w.writeUInt32LE(36 + pcm.length * 2, 4); w.write('WAVEfmt ', 8); w.writeUInt32LE(16, 16); w.writeUInt16LE(1, 20); w.writeUInt16LE(2, 22);
w.writeUInt32LE(RATE, 24); w.writeUInt32LE(RATE * 4, 28); w.writeUInt16LE(4, 32); w.writeUInt16LE(16, 34); w.write('data', 36); w.writeUInt32LE(pcm.length * 2, 40);
pcm.forEach((v, i) => w.writeInt16LE(Math.max(-32768, Math.min(32767, Math.round(v * 32767))), 44 + i * 2));
fs.writeFileSync(path.join(out, 'out.wav'), w);
console.log(`RESULT on=${E32.IsEnabled()} mode=${M._empty32_GetMode()} dropped=${M._empty32_GetDropped()} peak=${peak.toFixed(3)} rms=${Math.sqrt(sum / pcm.length).toFixed(4)} clipped=${clipped} tiaMax=${tia}`);
console.log(`RESULT ms/frame: all ${(total / nframes).toFixed(2)}, synth ${(synth / nframes).toFixed(2)}, synth worst ${worst.toFixed(2)}`);
