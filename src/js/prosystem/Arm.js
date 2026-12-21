// An ARM in the cart that runs the game's own code. TEST ONLY; see bupboop/arm7800.c.
//
//   $0414 (W) a parameter byte                              (R) the next result byte
//   $0415 (W) call the cart's ARM program with this command   (R) bit 7: still running
//   (commands $80-$FF leave the parameters and results alone: for interrupts)
//
// Enabled by the program itself: "ARM7800" 0 at the start of a 16K bank (no header value). On the real cart this chip would hold the ROM and the cart RAM itself; here
// it gets a copy before each call, and what it changed in that RAM is copied back. The call runs at once, but reads
// as "running" for as long as it would take the real chip.

import * as Cartridge from "./Cartridge.js"
import * as Memory from "./Memory.js"
import * as ProSystem from "./ProSystem.js"
import * as Events from "../events.js"

var CLOCK = 150000000;
var LINES = 262 * 60;                   // a second, in scanlines
var enabled = false, win = 0, winAt = 0, winEnd = 0, start = 0, length = 0, stats = { calls: 0, cycles: 0, insns: 0, worst: 0 };

function Reset() {
  var M = window.Module;
  enabled = false;
  win = length = 0;
  if (!Cartridge.IsArm() || !M || !M._arm_Rom) return;
  var rom = Cartridge.Buffer, size = Cartridge.GetSize(), p = M._arm_Rom(size);
  for (var i = 0; i < size; i++) M.HEAPU8[p + i] = rom[i];
  enabled = M._arm_Start() == 1;
  console.log("Cart ARM: " + (enabled ? "on" : "no program"));
}

function now() { return ProSystem.GetFrame() * 262 + ProSystem.GetMariaScanline() + ProSystem.GetCycles() / 454; }
function busy() {
  if (length && (now() - start + LINES) % LINES >= length) length = 0;
  return length > 0;
}

function call(cmd) {
  var M = window.Module, h = M.HEAPU8, c = M._arm_CpuRam(), m = M._arm_MariaRam(), ram = Memory.ram, maria = Memory.mariaRam, i;
  for (i = 0; i < 16384; i++) {
    h[c + i] = ram[0x4000 + i];
    h[m + i] = maria[0x4000 + i];
  }
  var cycles = M._arm_Call(cmd) >>> 0;
  for (i = 0; i < 16384; i++) {
    if (h[m + i] !== maria[0x4000 + i]) maria[0x4000 + i] = h[m + i];
    if (h[c + i] !== ram[0x4000 + i]) ram[0x4000 + i] = h[c + i];
  }
  if (cmd < 0x80) {
    stats.calls++;
    stats.cycles += cycles;
    stats.insns += M._arm_Insns();
    stats.worst = Math.max(stats.worst, cycles);
  }
  win = M._arm_Window();
  winAt = M._arm_WindowAt();
  winEnd = winAt + M._arm_WindowLen();
  // an interrupt's call ($80 up) while the main one runs: that one takes longer
  if (cmd >= 0x80 && busy()) length += cycles * LINES / CLOCK;
  else {
    start = now();
    length = cycles * LINES / CLOCK;
  }
}

function IsEnabled() { return enabled; }
function IsWindow(address) { return win !== 0 && address >= winAt && address < winEnd; }
function ReadWindow(address) { return window.Module.HEAPU8[win + address - winAt]; }
function Read(address) { return address == 0x0414 ? window.Module._arm_Result() : busy() ? 0x80 : 0; }
function Write(address, data) {
  if (address == 0x0414) window.Module._arm_Param(data);
  else if (data == 0x7B) Events.fireEvent("pantheonHandover", null);   // (the intro's end: start the game; pantheon.js)
  else call(data);
}

Events.addListener(new Events.Listener("onCartridgeLoaded", Reset));

export { Reset, IsEnabled, IsWindow, ReadWindow, Read, Write, stats }
