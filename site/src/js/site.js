import { unzip } from "./zip-site.js"
import { RomList } from "./romlist.js"
import * as Message from "./message.js"
import * as Util from "./util.js"
import * as Events from "./events.js"
import * as Buttons from "./buttons.js"
import * as Drop from "./drop.js"
import * as Storage from "./storage.js"
import * as HighScore from "./highscore.js"
import { SettingsDialog } from "./settings-dialog.js"
import { HelpDialog } from "./help-dialog.js"

import css from '../css/site.css'
import messageCss from '../css/common/message-common.css'

var showMessage = Message.showMessage;
var hideMessage = Message.hideMessage;
var showErrorMessage = Message.showErrorMessage;
var getRequestParameter = Util.getRequestParameter;
var getRequestParameterToEnd = Util.getRequestParameterToEnd;
var highScoreCartEnabled = false;
var debug = false;

var js7800 = null;
var romList = null;

var errorHandler = function (error, logToConsole) {
  if (logToConsole == undefined) {
    logToConsole = true;
  }
  if (logToConsole) {
    console.error(error);
  }
  showErrorMessage(error);
}

function startEmulation(blob, fromSelect) {
  unzip(blob,
    function (file) {
      var reader = new FileReader();
      reader.readAsBinaryString(file);
      reader.onloadend = function () {
        var result = reader.result;
        var len = result.length;
        var cart = new Array(len);
        for (var i = 0; i < len; i++) {
          cart[i] = result.charCodeAt(i);
        }
        if (!fromSelect) {
          romList.resetSelection();
        }
        js7800.Main.startEmulation(cart);
      }
    },
    errorHandler
  );
}

var loadingMessageId = null;
var loadMessageTimeout = 750;
var onEmulationStartedCb = null;

// A cart from this site: always asked again (GitHub Pages lets a browser keep a file 10 minutes: a new build would not show)
function noStale(xhr, u) {
  if (u.indexOf("://") === -1 || u.indexOf(window.location.origin + "/") === 0) xhr.setRequestHeader("Cache-Control", "no-cache");
}

function loadFromUrl(url, fromSelect) {
  var urlLower = url.toLowerCase();
  var forceList = (
    urlLower.endsWith(".json") || (urlLower.indexOf(".json?") != -1));

  loadingMessageId = showMessage('Loading...')

  if (!onEmulationStartedCb) {
    onEmulationStartedCb = new Events.Listener("onEmulationStarted",
      function () { hideMessage(loadingMessageId, loadMessageTimeout); });
    Events.addListener(onEmulationStartedCb);
  }

  const tryPrefix2 = function(url) {
    var url2 = Util.addRomUrlPrefix2(url);
    if (!url2) {
      throw xhr.status + ": " + xhr.statusText;
    } else {
      var xhr = new XMLHttpRequest();
      xhr.open('GET', url2);
      noStale(xhr, url2);
      xhr.responseType = 'blob';
      xhr.onload = function () {
        try {
          if (xhr.status >= 300 || xhr.stats < 200) {
            throw xhr.status + ": " + xhr.statusText;
          } else if (romList.loadListFromFile(xhr.response) || forceList) {
            hideMessage(loadingMessageId, loadMessageTimeout);
          } else {
            startEmulation(xhr.response, fromSelect);
          }
        } catch (e) {
          errorHandler(url + " (" + e + ")");
        }
      }
      xhr.onerror = function () {
        errorHandler(
          'An error occurred during the load attempt.<br>(see console log for details)',
          false
        )
      };
      xhr.send();
    }
  }

  var xhr = new XMLHttpRequest();
  var url1 = Util.addRomUrlPrefix(url);
  xhr.open('GET', url1);
  noStale(xhr, url1);
  xhr.responseType = 'blob';
  xhr.onload = function () {
    try {
      if (xhr.status >= 300 || xhr.stats < 200) {
        tryPrefix2(url);
      } else if (romList.loadListFromFile(xhr.response) || forceList) {
        hideMessage(loadingMessageId, loadMessageTimeout);
      } else {
        startEmulation(xhr.response, fromSelect);
      }
    } catch (e) {
      errorHandler(url + " (" + e + ")");
    }
  }
  xhr.onerror = function () {
    tryPrefix2(url);
  };
  xhr.send();
}

function createFullscreenSelect() {
  var cbar = js7800.ControlsBar;

  // Create full screen cartridge select
  var fsSelect = document.createElement("div");
  var fsSelectSel = document.createElement("select");
  fsSelect.appendChild(fsSelectSel);

  // Create the component in the command bar
  var fsSelectComp = new cbar.Component();
  Util.addProps(fsSelectComp, {
    getClass: function () { return "fsselect"; },
    doCreateElement: function () { return fsSelect; }
  });
  cbar.getGroup(1).addChildAtIndex(2, fsSelectComp);

  return fsSelectSel;
}

// Request parameters (cart must be the last one: its value runs to the end of the URL)
//   twinstick=1  force twin stick (dual analog) mode, as the "Force twin stick" setting
// The header: the page's build and the sound chip's (UTC, YYMMDD.hhmm), so which build a machine runs is plain to see
function showBuild() {
  var el = document.querySelector('.header__label');
  if (!el) return;
  var chip = '', n = window.Module && window.Module._empty32_Build ? (window.Module._empty32_Build() >>> 0) : 0;
  if (n) { var t = String(n); chip = ' · chip ' + t.slice(0, 6) + '.' + t.slice(6); }
  el.textContent = 'JS7800 by raz0red · page ' + __SITE_BUILD__ + chip;
}

function handleRequestParameters() {
  var tb = 0, wb = function () { if (window.Module && window.Module.calledRun) showBuild(); else if (++tb < 200) setTimeout(wb, 50); };
  wb();
  var main = js7800.Main;

  var twin = (getRequestParameter("twinstick") || "").toLowerCase();
  if (twin === "1" || twin === "true") {
    js7800.Cartridge.SetForceDualAnalog(true);
  }

  // ROM list
  var rlist = getRequestParameter("cartlist");
  if (!rlist) {
    rlist = 'roms/romlist-homebrew.json';
  }
  romList.loadListFromUrl(rlist);

  // ROM (after bupboop.js has started: the cart's chips, the ARM and the EMPTY-32, are in it and are
  // looked for when the cart loads; up to 10 s)
  var rom = getRequestParameterToEnd("cart");
  if (rom) {
    // ... and once sound runs: a browser starts it only on a click or a key (not a gamepad), so a game that plays
    // sound at once (a jingle) would play it to nobody; until then a message asks for one
    var tries = 0, msg = null;
    var go = function () {
      if (!(window.Module && window.Module.calledRun) && ++tries <= 200) { setTimeout(go, 50); return; }
      if (window.js7800AudioRunning && !window.js7800AudioRunning()) {
        // shown again each half second: another message (the cart list loading) can take its place
        if (msg === null || (++tries % 10) == 0) msg = showMessage("Click or press a key to start");
        setTimeout(go, 50);
        return;
      }
      if (msg !== null) hideMessage(msg, 0);
      loadFromUrl(rom);
    };
    go();
  }
}

function checkDebugParam() {
  // Log FPS
  var debugParam = getRequestParameter("debug");
  if (debugParam) {
    debugParam = debugParam.toLowerCase();
    return (debugParam === "1" || debugParam == "true");
  }
  return false;
}

function init(in7800) {
  js7800 = in7800;
  var main = js7800.Main;
  var cbar = js7800.ControlsBar;
  Events.setParentEvents(js7800.Events);

  // Must be done prior to initializing js7800
  var fsSelect = createFullscreenSelect();

  // Check whether debug has been set
  debug = checkDebugParam();

  // Configure and init js7800 module
  main.setErrorHandler(errorHandler);
  main.init('js7800__target', { debug: debug });

  // Create the description
  var desc = main.descriptionDiv;
  desc.className = "instructs";
  desc.innerHTML =
    '<div>Click<img id="ins_settings_img" src="' + cbar.cogsImgSrc + '"></img><span id="ins_settings" class="ilink">Settings</span> to view current keyboard mappings.</div>';
  desc.innerHTML +=
    '<div class="ihelp">Click<img id="ins_help_img" src="' + cbar.infoImgSrc + '"></img><span id="ins_help" class="ilink">Help</span> for detailed usage instructions.</div>';
  desc.innerHTML +=
    '<div class="ihelp">Load a cartridge using the drop-down menu or buttons below (you can also drag and drop a local file or remote file link onto the emulator).</div>';

  // js7800 parent element
  var parent = document.getElementById('js7800__fullscreen-container');

  Events.addListener(
    new Events.Listener("onHighScoreCartLoaded",
      function (loaded) {
        highScoreCartEnabled = loaded;
      }
    ));

  // Set the leaderboard button
  var lbBUtton = cbar.leaderboardButton;
  lbBUtton.onClick = function () {
    var url = "leaderboard";
    if (highScoreCartEnabled) {
      url += "?d=" + HighScore.getDigest();
    }
    window.open(url, '_blank'/*,'noopener'*/);
  }

  // Listen for full screen change events
  Events.addListener(
    new Events.Listener("fullscreen",
      function (isFullscreen) {
        lbBUtton.getElement().style.display =
          isFullscreen ? "none" : "block";
        fsSelect.parentElement.style.display =
          isFullscreen ? "flex" : "none";
      }));

  // Create the settings dialog
  var settingsDialog = new SettingsDialog();
  cbar.settingsButton.onClick = function () { settingsDialog.show(); }

  // Create the help dialog
  var helpDialog = new HelpDialog();
  cbar.helpButton.onClick = function () { helpDialog.show(); }

  // Description buttons
  var fSettings = function () { settingsDialog.selectKeyboardTab(); cbar.settingsButton.onClick(); };
  var fHelp = function () { cbar.helpButton.onClick(); };
  document.getElementById('ins_settings').onclick = fSettings;
  document.getElementById('ins_settings_img').onclick = fSettings;
  document.getElementById('ins_help').onclick = fHelp;
  document.getElementById('ins_help_img').onclick = fHelp;

  // Rom list component
  romList = new RomList(
    [document.getElementById('cartselect__select'), fsSelect]);

  // Fire init event
  Events.fireEvent("siteInit", {
    js7800: js7800,
    romList: romList,
    loadFromUrl: loadFromUrl,
    startEmulation: startEmulation,
    errorHandler: errorHandler,
    debug: debug,
    HighScore: HighScore,
  });

  // Build the dialogs
  parent.appendChild(settingsDialog.createElement());
  parent.appendChild(helpDialog.createElement());

  // Show error event listener
  Events.addListener(new Events.Listener("showError",
    function (message) { errorHandler(message); }));

  // Cartridge list loaded listener
  Events.addListener(new Events.Listener("romlistLoaded", function () {
    var id = showMessage("Succesfully loaded cartridge list.");
    hideMessage(id, 1000);
  }));

  // Load preferences
  Storage.loadPrefs();

  // Handle request parameters
  handleRequestParameters();
}

export { init }
