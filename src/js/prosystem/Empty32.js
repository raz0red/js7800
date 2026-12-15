// EMPTY-32 (MT-32 / GM synth by Mike Saarna) as a cart sound device. TEST ONLY.
// The addresses and the header bit are placeholders, not an agreed standard.
//
//   $0410 (W) MIDI data byte
//   $0411 (R) status: bit 7 = buffer full, bits 0-6 = $32 (id)
//
// Enabled by bit 1 of .a78 header byte 63 (bit 0 is the XM).
// The engine is in the same wasm as the BupChip (bupboop/empty32_glue.c).

import * as Cartridge from "./Cartridge.js"
import * as Events from "../events.js"

var DATA = 0x0410;
var STATUS = 0x0411;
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
  return address == STATUS ?
    (ID | (window.Module._empty32_IsFull() ? 0x80 : 0)) : 0;
}

function Write(address, data) {
  if (address == DATA) {
    window.Module._empty32_Write(data);
  }
}

// Interleaved stereo floats (-1..1)
function Render(length, rate) {
  var ptr = window.Module._empty32_Render(length, rate);
  return new Float32Array(window.Module.HEAPU8.buffer, ptr, length << 1);
}

// Another cart without the device must not keep the old one's sound
Events.addListener(new Events.Listener("onCartridgeLoaded", Reset));

export { Reset, IsEnabled, Read, Write, Render }
