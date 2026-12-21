// Pantheon start-up (test build): what the cart's firmware does at power-on, in the emulator.
//
// The handshake: a game says it is a Pantheon game by a signature in its ROM:
//   "PANTHEON" at the start of any 16K bank, then a version byte, then flags:
//      bit 0 uses Janus, bit 1 uses Orpheus, bit 7 no intro (for test builds)
//   (games with only the older labels, "ARM7800" 0 at the start of a bank or "EMPTY32" 0 anywhere, count too)
// Then the intro (the firmware's BOOT section; here firmware/pantheon_boot.a78) runs first. At its end, or when fire
// skips it, the intro writes $7B to $0415 (Janus: "hand over"), and the game starts from power-on: Janus and Orpheus
// reset, the 6502 at the game's reset vector.

import * as Events from "./events.js"

var bootRom = null;

function load(url) {
  if (typeof fetch === "undefined") return;
  fetch(url).then(function (r) { return r.ok ? r.arrayBuffer() : null; }).then(function (b) {
    if (b) { bootRom = new Uint8Array(b); console.log("Pantheon intro: " + bootRom.length + " bytes"); }
  }).catch(function () {});
}

function at(cart, off, s, nul) {
  for (var i = 0; i < s.length; i++) if (cart[off + i] !== s.charCodeAt(i)) return false;
  return !nul || cart[off + s.length] === 0;
}

// Is this a Pantheon game, and does it want the intro?   -> null (not Pantheon), or { intro: bool }
function check(cart) {
  var base = at(cart, 1, "ATARI7800", false) ? 128 : 0, n = cart.length, i;
  for (i = base; i + 10 <= n; i += 16384) {
    if (at(cart, i, "PANTHEON", false)) return { intro: !(cart[i + 9] & 0x80) };
  }
  for (i = base; i + 8 <= n; i += 16384) if (at(cart, i, "ARM7800", true)) return { intro: true };
  for (i = base; i + 8 <= n; i++) if (cart[i] === 0x45 && at(cart, i, "EMPTY32", true)) return { intro: true };
  return null;
}

// The cart to start now: the intro (and the game is kept for the hand-over), or the game itself.
var pending = null, inBoot = false, handed = null;
function choose(cart) {
  if (cart === handed) { handed = null; console.log("Pantheon: hand-over, the game starts"); return cart; }   // (the hand-over itself: the game, no intro again)
  if (inBoot && cart === pending) return bootRom;          // (restarted during the intro: the intro again)
  if (!bootRom) console.log("Pantheon: the intro (firmware/pantheon_boot.a78) did not load");
  if (inBoot || !bootRom || cart === bootRom) return cart;
  var p = check(cart);
  if (!p || !p.intro) { console.log("Pantheon: not a Pantheon game, or no intro: the game"); return cart; }
  if (typeof location !== "undefined" && /[?&]nointro=1/.test(location.search)) { console.log("Pantheon: nointro=1: the game"); return cart; }
  pending = cart; inBoot = true; console.log("Pantheon: the intro first, then the game");
  return bootRom;
}
function game() { return pending; }
function isBooting() { return inBoot; }

// The intro's hand-over: start the game it was shown for
var onHandover = null;
function setHandover(cb) { onHandover = cb; }
Events.addListener(new Events.Listener("pantheonHandover", function () {
  if (!inBoot) return;
  inBoot = false;
  var g = pending; handed = g;
  if (onHandover && g) setTimeout(function () { onHandover(g); }, 0);
}));

load("firmware/pantheon_boot.a78");

export { choose, game, isBooting, setHandover, check }
