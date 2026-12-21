import * as Sound from "../prosystem/Sound.js"
import * as Events from "../events.js"
import * as Empty32 from "../prosystem/Empty32.js"

var SOUNDBUFSIZE = 8192 << 1;
var DEFAULT_SAMPLE_RATE = 31440; // match default rate to NTSC
// The emulator is paced by its own timer, the sound card by its clock: any
// difference lets the queue grow until it holds the whole ring (~0.5s late,
// then garbled when the head laps the tail). Cap the queued samples.
var NODE_SIZE = 4096;    // (85 ms a block: a slow frame on the main thread, e.g. a new wave with the cart's ARM busy, no longer leaves the card with nothing to play; was 2048)
var MAX_QUEUED = NODE_SIZE * 4;    // (room for a catch-up burst after slow frames: dropping it was the "tiny stutter"; was 3)
var TRIM_TO = NODE_SIZE * 3;

/** The audio context */
var audioCtx = null;
/** The audio node */
var audioNode = null;

var mixbuffer = new Array(SOUNDBUFSIZE);
var mixbufferR = new Array(SOUNDBUFSIZE);

// EMPTY-32 level against the TIA
var EMPTY32_GAIN = 1.0;
var mixhead = 0;
var mixtail = 0;
var lastSample = 0;
var lastSampleR = 0;
// when the emulator last gave sound (the EMPTY-32 stops with it: pause, hidden tab, mute)
var lastStore = 0;

function storeSound(sample, ym, length, stereo) {
  lastStore = Date.now();
  // The EMPTY-32 is made with the frames, in the game's time, as the TIA is: a game sends its songs to it a frame at a
  // time (a chip driver's register writes, the synth's MIDI), so on the sound card's own clock the tempo wandered with
  // the emulator's pacing (it was on that clock for songs held in the chip; those keep the game's time now too)
  if (Empty32.IsEnabled()) stereo = Empty32.Render(length, audioCtx ? audioCtx.sampleRate : DEFAULT_SAMPLE_RATE);
  for (var i = 0; i < length; i++) {

    var mono = ym ? (((sample[i]/255) + (ym[i]/128)) / 2) : (sample[i]/255);
    if (stereo) {
      mixbuffer[mixhead] = mono + stereo[i << 1] * EMPTY32_GAIN;
      mixbufferR[mixhead++] = mono + stereo[(i << 1) + 1] * EMPTY32_GAIN;
    } else {
      mixbufferR[mixhead] = mono;
      mixbuffer[mixhead++] = mono;
    }
    if (mixhead == SOUNDBUFSIZE)
      mixhead = 0;
  }
  var queued = (mixhead - mixtail + SOUNDBUFSIZE) % SOUNDBUFSIZE;
  if (queued > MAX_QUEUED) {
    mixtail = (mixhead - TRIM_TO + SOUNDBUFSIZE) % SOUNDBUFSIZE;
  }
}

function init() {
  Sound.SetStoreSoundCallback(storeSound);
  if (audioCtx && (window.AudioContext || window.webkitAudioContext)) {
    audioCtx.close();
    audioCtx=null;
    audioNode=null;
  }

  if (!audioCtx && (window.AudioContext || window.webkitAudioContext)) {
    console.log('init audio');
    var sampleRate = DEFAULT_SAMPLE_RATE;
    audioCtx = window.AudioContext ?
      new window.AudioContext({ sampleRate: sampleRate }) :
      new window.webkitAudioContext();      
    if (audioCtx.sampleRate) {
      sampleRate = audioCtx.sampleRate;
    }
    Sound.SetSampleRate(sampleRate);
    audioNode = audioCtx.createScriptProcessor(NODE_SIZE, 0, 2);
    audioNode.onaudioprocess = function (e) {
      var dst = e.outputBuffer.getChannelData(0);
      var dstR = e.outputBuffer.getChannelData(1);
      var done = 0;
      var len = dst.length;
      while ((mixtail != mixhead) && (done < len)) {
        dstR[done] = mixbufferR[mixtail];
        dst[done++] = mixbuffer[mixtail++];
        if (mixtail == SOUNDBUFSIZE)
          mixtail = 0;
      }
      // Underrun: hold the last level (silence is not 0: a drop to 0 pops)
      var last = done > 0 ? dst[done - 1] : lastSample;
      var lastR = done > 0 ? dstR[done - 1] : lastSampleR;
      while (done < len) {
        dstR[done] = lastR;
        dst[done++] = last;
      }
      lastSample = dst[len - 1];
      lastSampleR = dstR[len - 1];
    }
    audioNode.connect(audioCtx.destination);
    var resumeFunc =    
      function () { if (audioCtx.state !== 'running') audioCtx.resume(); }
    var docElement = document.documentElement;
    docElement.addEventListener("keydown", resumeFunc);
    docElement.addEventListener("click", resumeFunc);
    docElement.addEventListener("drop", resumeFunc);
    docElement.addEventListener("dragdrop", resumeFunc);
    window.addEventListener("gamepadconnected", resumeFunc);
    // (for the site: a cart from the link waits for this; a gamepad alone cannot start sound in a browser)
    window.js7800AudioRunning = function () { return audioCtx.state === "running"; };
  }
}

function audio_reinit(rate)
{
  DEFAULT_SAMPLE_RATE = rate;
  init();
}

Events.addListener(new Events.Listener("init", init));

export { 
  audio_reinit as reinit
}

