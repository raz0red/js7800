// EMPTY-32 (MT-32 / GM synth by Mike Saarna) as a cart sound device. TEST ONLY.
// The addresses are placeholders, not an agreed standard.
//
//   $0410 (W) MIDI data byte
//   $0411 (R) status: bit 7 = buffer full, bits 0-6 = $32 (id)
//
// Player: the chip keeps a whole MIDI file and plays it by itself
//   $0412 (W) command: 0 stop, 1 play once, 2 play looped, 3 pause, 4 resume,
//             5 new song (the file follows on $0413), 6 the same, packed, $10-$1F meter channel,
//             $80-$FF music volume
//             7 new sound bank (follows on $0413), $20 play a sound, $21 stop it,
//             $22 stop all, $23 watch it ($20, $21, $23: its number is the next byte)
//   $0412 (R) bit 7 = song playing, bit 6 = paused, bit 0 = the watched sound plays
//   $0413 (W) the MIDI file, byte by byte, no waiting
//   $0413 (R) level of the meter channel, 0-255
//
// Enabled by a label in the ROM: "EMPTY32" 0, anywhere (no header value).
// The engine is in the same wasm as the BupChip (bupboop/empty32_glue.c).

import * as Cartridge from "./Cartridge.js"
import * as Events from "../events.js"
import * as ProSystem from "./ProSystem.js"

var DATA = 0x0410;
var STATUS = 0x0411;
var COMMAND = 0x0412;
var SONG = 0x0413;
var ID = 0x32;

var enabled = false;

function Reset() {
  enabled = false;
  if (Cartridge.IsEmpty32()) {
    if (window.Module && window.Module._empty32_Reset) {
      enabled = window.Module._empty32_Reset() == 1;
    }
    console.log("EMPTY-32: " + (enabled ? "on" : "FAILED to start"));
  }
}

function IsEnabled() {
  return enabled;
}

function Read(address) {
  switch (address) {
    case STATUS: return ID | (window.Module._empty32_IsFull() ? 0x80 : 0);
    case COMMAND: return window.Module._empty32_PlayerStatus();
    case SONG: return window.Module._empty32_Meter();
  }
  return 0;
}

function Write(address, data) {
  switch (address) {
    case DATA: catchUp(); window.Module._empty32_Write(data); break;   // (the synth gets it at this moment of the frame)
    case COMMAND: window.Module._empty32_Command(data); break;
    case SONG: window.Module._empty32_Data(data); break;
  }
}

// Once a frame: the driver's commands keep the game's timing (empty32_glue.c)
function Frame() {
  if (enabled && window.Module._empty32_Frame) window.Module._empty32_Frame();
}

// The synth's sound is made once a frame (Render, from Sound.Store at the frame's end). A MIDI byte the game writes
// mid-frame must reach it at that moment, not at the next Render: so before it goes in, the sound up to the current
// line is made (catchUp) and kept, and Render makes only the rest. Without this, a frame's bytes written across the
// frame's end (the 6502 streams in the vertical blank) were split a whole frame apart: chords came out strummed.
var made = null, madeN = 0, lastLen = 0, lastRate = 0;
function piece(n) {
  var ptr = window.Module._empty32_Render(n, lastRate);
  return new Float32Array(window.Module.HEAPU8.buffer, ptr, n << 1).slice(0);
}
function catchUp() {
  if (!enabled || !lastLen || !lastRate) return;
  var lines = Cartridge.GetRegion() == 1 ? 312 : 262;
  var target = Math.floor(lastLen * (ProSystem.GetMariaScanline() - 1) / lines);
  if (target > lastLen) target = lastLen;
  if (target <= madeN) return;
  var p = piece(target - madeN);
  if (!made) made = new Float32Array(lastLen << 1);
  made.set(p, madeN << 1); madeN = target;
}
// Interleaved stereo floats (-1..1)
function Render(length, rate) {
  lastRate = rate;
  if (!madeN) {
    lastLen = length;
    var ptr = window.Module._empty32_Render(length, rate);
    return new Float32Array(window.Module.HEAPU8.buffer, ptr, length << 1);
  }
  var n = madeN < length ? madeN : length, out = new Float32Array(length << 1);
  out.set(made.subarray(0, n << 1));
  if (n < length) out.set(piece(length - n), n << 1);
  made = null; madeN = 0; lastLen = length;
  return out;
}

// Another cart without the device must not keep the old one's sound
Events.addListener(new Events.Listener("onCartridgeLoaded", Reset));

export { Reset, IsEnabled, Read, Write, Render, Frame }
