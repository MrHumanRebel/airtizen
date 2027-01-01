/* AirTizen TV shell: home, now playing, sidebar menu and panels. ES5 only. */
(function () {
  'use strict';
  var developer = false, running = false, wasRunning = false, busy = false;
  var failedPolls = 0, menuOpen = false, panel = '', zone = 'home', timer, tickTimer, lastResult, pendingControl = null;
  var artwork = -1, ambientFront = 'ambient-a', hideTimer, nowVisible = false;
  var progress = { pos: 0, dur: 0, at: 0, playing: false, visible: false, key: '' };
  var LOGO = 'assets/no-cover.svg';
  var style = 'elegant', theme = 'dark', STYLES = ['elegant', 'dual', 'expand', 'bars', 'vinyl', 'vu', 'lyrics'];

  function $(id) { return document.getElementById(id); }
  /* Weak TV CPUs: never touch the DOM when nothing changed. */
  function text(id, value) { var el = $(id), next = value == null ? '' : String(value); if (el && el.textContent !== next) el.textContent = next; }
  function hasClass(el, name) { return (' ' + el.className + ' ').indexOf(' ' + name + ' ') !== -1; }
  function setClass(el, name, on) {
    if (!el) return;
    var cleaned = (' ' + el.className + ' ').replace(' ' + name + ' ', ' ').replace(/^\s+|\s+$/g, '');
    var next = on ? (cleaned ? cleaned + ' ' : '') + name : cleaned;
    if (el.className !== next) el.className = next;
  }
  function visible(el, show) { setClass(el, 'hidden', !show); }

  /* ---------- Focus zones ---------- */
  function listButtons(root) {
    var all = root.querySelectorAll('button, input, #eq-bands'), result = [], i;
    for (i = 0; i < all.length; i++) {
      var el = all[i], node = el, hidden = false;
      if (el.disabled) continue;
      while (node && node !== document.body) { if (hasClass(node, 'hidden')) { hidden = true; break; } node = node.parentNode; }
      if (!hidden) result.push(el);
    }
    return result;
  }
  function focusables() {
    if (zone === 'panel' && panel) return listButtons($(panel));
    if (zone === 'nav') return listButtons($('sidebar'));
    return [$('menu-button')];
  }
  function focusAt(index) {
    var list = focusables();
    if (!list.length) return;
    index = (index + list.length) % list.length;
    list[index].focus();
  }
  function currentIndex() {
    var list = focusables(), i;
    for (i = 0; i < list.length; i++) if (document.activeElement === list[i]) return i;
    return -1;
  }

  /* ---------- Sidebar and panels ---------- */
  function openMenu() {
    var sidebar = $('sidebar');
    clearTimeout(hideTimer);
    sidebar.style.visibility = 'visible';
    visible($('scrim'), true);
    void sidebar.offsetWidth; /* commit start position so the slide animates */
    setClass(sidebar, 'open', true);
    sidebar.setAttribute('aria-hidden', 'false');
    $('menu-button').setAttribute('aria-expanded', 'true');
    menuOpen = true; zone = 'nav';
    setClass(document.body, 'menu-open', true); vizShow();
    if (window.AirTizenVideo && window.AirTizenVideo.menu) window.AirTizenVideo.menu(true);
    var active = panel ? document.querySelector('#sidebar [data-panel="' + panel + '"]') : null;
    if (active && !hasClass(active, 'hidden')) active.focus(); else focusAt(0);
  }
  function closePanel() {
    if (panel) visible($(panel), false);
    setClass(document.body, 'panel-open', false);
    if (panel === 'codec-panel' && testSignal !== 'off') { testSignal = 'off'; sendTest(); } /* no noise left playing behind the menu */
    setDiagnostics(false);
    eachLight(function (L) { L.panel(false); });
    var navs = document.querySelectorAll('#sidebar .nav'), i;
    for (i = 0; i < navs.length; i++) setClass(navs[i], 'active', false);
    panel = '';
  }
  function closeMenu() {
    var sidebar = $('sidebar');
    closePanel();
    setClass(sidebar, 'open', false);
    sidebar.setAttribute('aria-hidden', 'true');
    $('menu-button').setAttribute('aria-expanded', 'false');
    visible($('scrim'), false);
    menuOpen = false; zone = 'home';
    setClass(document.body, 'menu-open', false); vizShow();
    if (window.AirTizenVideo && window.AirTizenVideo.menu) window.AirTizenVideo.menu(false);
    hideTimer = setTimeout(function () { if (!menuOpen) sidebar.style.visibility = 'hidden'; }, 420);
    $('menu-button').focus();
  }
  function setDiagnostics(open) {
    var bridge = window.AirTizenBridge;
    if (!bridge || bridge.wantLogs === open) return;
    bridge.wantLogs = open;
    /* Opening diagnostics fetches the full log at once instead of waiting a poll. */
    if (open) { bridge.fresh = true; clearTimeout(timer); timer = setTimeout(refresh, 0); }
  }
  function showPanel(id) {
    if (!menuOpen) openMenu();
    if (panel !== id) {
      closePanel();
      panel = id; visible($(id), true); setClass(document.body, 'panel-open', true); setDiagnostics(id === 'log-overlay');
      eachLight(function (L) { L.panel(id === 'lights-panel'); });
      var nav = document.querySelector('#sidebar [data-panel="' + id + '"]');
      if (nav) setClass(nav, 'active', true);
    }
    zone = 'panel';
    if (lastResult) render(lastResult);
    focusAt(0);
  }
  function backFromPanel() {
    var nav = document.querySelector('#sidebar [data-panel="' + panel + '"]');
    zone = 'nav';
    if (nav && !hasClass(nav, 'hidden')) nav.focus(); else focusAt(0);
  }

  /* ---------- Settings ---------- */
  function setDeveloper(value) {
    developer = value;
    try { localStorage.setItem('airtizen.developer', value ? '1' : '0'); } catch (ignore) {}
    text('developer-toggle', 'Developer mode: ' + (value ? 'On' : 'Off'));
    $('developer-toggle').setAttribute('aria-pressed', value ? 'true' : 'false');
    if (window.AirTizenBridge && window.AirTizenBridge.logging) window.AirTizenBridge.logging(value);
    visible($('diagnostics-action'), value); visible($('open-diagnostics'), value);
    visible($('discovery-toggle'), value); visible($('discovery-note'), value);
    if (!value && panel === 'log-overlay') backFromPanel();
  }

  /* ---------- Style and appearance ---------- */
  function pressed(attr, value) {
    var all = document.querySelectorAll('[' + attr + ']'), i;
    for (i = 0; i < all.length; i++) all[i].setAttribute('aria-pressed', all[i].getAttribute(attr) === value ? 'true' : 'false');
  }
  function setStyle(value) {
    if (STYLES.indexOf(value) === -1) value = 'elegant';
    setClass(document.body, 'style-' + style, false); style = value; setClass(document.body, 'style-' + style, true);
    try { localStorage.setItem('airtizen.style', value); } catch (ignore) {}
    pressed('data-style', value);
    /* Vinyl Expand has no visualizer: the wave progress stays. */
    if (window.AirTizenViz) window.AirTizenViz.setStyle(value === 'expand' || value === 'lyrics' ? 'elegant' : value);
    if (window.AirTizenViz && (style === 'vinyl' || style === 'expand')) window.AirTizenViz.disc(style === 'vinyl' ? 640 : 540);
    vizShow();
    lyricsUpdate();
    planBar(); /* a bar hidden mid-glide jumped to its end */
  }
  /* Screen fit for mirroring from an iPad in landscape. */
  var FITS = ['zoom', 'stretch', 'original'], FIT_NAMES = { zoom: 'Fill (crop)', stretch: 'Stretch', original: 'Original' }, fit = 'zoom', fitTimer;
  function setFit(value, announce) {
    if (FITS.indexOf(value) === -1) value = 'zoom';
    fit = value;
    try { localStorage.setItem('airtizen.fit', value); } catch (ignore) {}
    pressed('data-fit', value);
    if (window.AirTizenVideo && window.AirTizenVideo.setFit) window.AirTizenVideo.setFit(value);
    if (!announce) return;
    text('fit-hud', 'iPad fit: ' + FIT_NAMES[value]); visible($('fit-hud'), true);
    clearTimeout(fitTimer); fitTimer = setTimeout(function () { visible($('fit-hud'), false); }, 1800);
  }
  /* Mirroring: the picture can wait for a later sound, and another player can show it. */
  var mirrorDelay = 0, mirrorPlayer = 'direct';
  function setMirrorDelay(ms) {
    mirrorDelay = ms >= 0 && ms <= 1000 ? Math.round(ms / 50) * 50 : 0;
    try { localStorage.setItem('airtizen.mirror-delay', String(mirrorDelay)); } catch (ignore) {}
    text('mirror-value', 'Picture delay: ' + mirrorDelay + ' ms');
    $('mirror-down').disabled = mirrorDelay === 0; $('mirror-up').disabled = mirrorDelay === 1000;
    if (window.AirTizenVideo && window.AirTizenVideo.setDelay) window.AirTizenVideo.setDelay(mirrorDelay);
  }
  function setMirrorPlayer(value) {
    mirrorPlayer = value === 'compatible' ? value : 'direct';
    try { localStorage.setItem('airtizen.mirror-player', mirrorPlayer); } catch (ignore) {}
    text('mirror-player', 'Mirroring player: ' + (mirrorPlayer === 'direct' ? 'Direct' : 'Compatible'));
    if (window.AirTizenVideo && window.AirTizenVideo.setCompatible) window.AirTizenVideo.setCompatible(mirrorPlayer === 'compatible');
  }
  /* Destructive buttons act on the second OK within 4 s. */
  /* Audio codec: music as PCM (default) or as a Dolby Digital/DTS bitstream
   * for a decoder on the TV's optical/HDMI output. A bitstream through the TV
   * speakers is loud noise, so turning one on takes a second OK. */
  var CODEC_NAMES = { pcm: 'PCM', ac3: 'Dolby Digital', dts: 'DTS' }, codec = 'pcm', channels = '2.1', outputTimer;
  /* 4.1 rear delay in microseconds (set in 1 ms or 0.1 m steps, sound at
   * 343 m/s) and the subwoofer crossover in Hz. */
  var rearDelay = 12000, crossover = 120, delayUnit = 'ms', frontDelay = 0, subDelay = 0, rearInvert = false, subInvert = false;
  /* Speaker levels in tenths of a dB: front pair, rear pair, subwoofer. */
  var levels = { front: 0, rear: 0, sub: 0 }, slope = '24'; /* crossover, dB per octave */
  var UNIT_NAMES = { ms: 'Step: 1 ms', m: 'Step: 0.1 m', fine: 'Step: 0.1 ms' };
  function outputName() { return codec === 'pcm' ? 'pcm' : codec + '-' + channels; }
  function sendOutput() {
    if (window.AirTizenBridge && window.AirTizenBridge.output)
      window.AirTizenBridge.output(outputName() + '/' + rearDelay + '/' + crossover + '/' + frontDelay + '/' + subDelay + '/' + ((rearInvert ? 1 : 0) + (subInvert ? 2 : 0)) + '/' + levels.front + '/' + levels.rear + '/' + levels.sub + '/' + slope);
  }
  function saveTuning() {
    try { localStorage.setItem('airtizen.output-tuning', [rearDelay, crossover, delayUnit, frontDelay, subDelay, rearInvert ? 1 : 0, subInvert ? 1 : 0, levels.front, levels.rear, levels.sub, slope].join(',')); } catch (ignore) {}
    renderCodec(); clearTimeout(outputTimer); outputTimer = setTimeout(sendOutput, 150);
  }
  /* One step of a delay in microseconds: 1 ms, 0.1 ms, or 0.1 m of distance at 343 m/s. */
  function stepUs(us, sign, max) {
    if (delayUnit === 'm') us = Math.round((Math.round(us * 0.343 / 100) + sign) * 100 / 0.343);
    else if (delayUnit === 'fine') us = (Math.round(us / 100) + sign) * 100;
    else us = (Math.round(us / 1000) + sign) * 1000;
    return Math.max(0, Math.min(max, us));
  }
  function stepDelay(sign) { rearDelay = stepUs(rearDelay, sign, 40000); saveTuning(); }
  function delayText(name, us) {
    var ms = (us / 1000).toFixed(1), m = (us * 0.000343).toFixed(2);
    return name + ': ' + (delayUnit === 'm' ? m + ' m · ' + ms + ' ms' : ms + ' ms · ' + m + ' m');
  }
  function setCrossover(hz) { crossover = Math.max(60, Math.min(120, Math.round(hz / 10) * 10)); }
  function clampLevel(tenths) { return Math.max(-120, Math.min(60, tenths)); }
  function levelText(name, tenths) { return name + ' level: ' + (tenths > 0 ? '+' : tenths < 0 ? '−' : '') + (Math.abs(tenths) / 10).toFixed(1) + ' dB'; }
  function renderCodec() {
    pressed('data-codec', codec); pressed('data-channels', channels); pressed('data-slope', slope);
    var all = document.querySelectorAll('[data-channels]'), i;
    for (i = 0; i < all.length; i++) all[i].disabled = codec === 'pcm';
    all = document.querySelectorAll('[data-tune="delay"], [data-tune="rear-level"], #rear-polarity');
    for (i = 0; i < all.length; i++) all[i].disabled = codec === 'pcm' || channels !== '4.1';
    all = document.querySelectorAll('[data-tune="crossover"], [data-tune="front"], [data-tune="sub"], [data-tune="front-level"], [data-tune="sub-level"], [data-slope], #sub-polarity');
    for (i = 0; i < all.length; i++) all[i].disabled = codec === 'pcm';
    text('delay-value', delayText('Rear delay', rearDelay) + (frontDelay ? ' (' + ((frontDelay + rearDelay) / 1000).toFixed(1) + ' ms in all)' : ''));
    text('front-value', delayText('Front delay', frontDelay));
    text('sub-value', delayText('Sub delay', subDelay));
    text('delay-unit', UNIT_NAMES[delayUnit]);
    text('rear-polarity', 'Rear polarity: ' + (rearInvert ? 'Inverted' : 'Normal')); $('rear-polarity').setAttribute('aria-pressed', rearInvert ? 'true' : 'false');
    text('sub-polarity', 'Sub polarity: ' + (subInvert ? 'Inverted' : 'Normal')); $('sub-polarity').setAttribute('aria-pressed', subInvert ? 'true' : 'false');
    text('crossover-value', 'Crossover: ' + crossover + ' Hz');
    text('front-level-value', levelText('Front', levels.front)); text('rear-level-value', levelText('Rear', levels.rear)); text('sub-level-value', levelText('Sub', levels.sub));
    renderTest();
    var stream = window.AirTizenAudioStream;
    text('codec-state', codec === 'pcm' ? 'Output: PCM stereo, as the TV plays it.' : 'Output: ' + CODEC_NAMES[codec] + ' ' + channels + ' (music only)' +
      (stream && !stream.supported(codec) ? '. This TV\'s media player does not report ' + CODEC_NAMES[codec] + ' support, so music may stay silent.' : '.'));
    if (stream) { if (codec === 'pcm') stream.stop(); else stream.start(); }
  }
  function setCodec(value, layout, el) {
    if (!CODEC_NAMES[value]) value = 'pcm';
    if (layout !== '2.1' && layout !== '4.1') layout = channels;
    if (el && value !== 'pcm' && value !== codec) {
      if (el.getAttribute('data-armed') !== '1') {
        el.setAttribute('data-armed', '1'); el.textContent = 'Decoder connected? Press OK again';
        setTimeout(function () { el.removeAttribute('data-armed'); el.textContent = CODEC_NAMES[value]; }, 4000);
        return;
      }
      el.removeAttribute('data-armed'); el.textContent = CODEC_NAMES[value];
    }
    codec = value; channels = layout;
    try { localStorage.setItem('airtizen.output', outputName()); } catch (ignore) {}
    renderCodec(); sendOutput();
    if (testSignal !== 'off') sendTest(); /* the speakers there are changed */
  }
  window.AirTizenTuning = {
    sweep: function (on) {
      if (codec === 'pcm' || !window.AirTizenBridge) return;
      testSignal = 'off'; renderTest();
      window.AirTizenBridge.testSignal(on ? 'sweep' : 'off', testHz, testSpeakers());
    },
    set: function (front, rear, sub, flags) {
      frontDelay = Math.min(20000, front); rearDelay = Math.min(40000, rear); subDelay = Math.min(20000, sub);
      rearInvert = !!(flags & 1); subInvert = !!(flags & 2); saveTuning();
    },
    /* The phone's measurement, shown at once; Audio output opens it again. */
    plot: function (data) {
      if (!data.phase || !data.level || !data.phase.front || !data.level.front) return;
      visible($('show-align'), true); showPanel('align-panel');
      window.AirTizenPlot($('align-phase'), data, 'phase', -1); window.AirTizenPlot($('align-level'), data, 'level', -1);
      text('align-summary', String(data.summary || ''));
    }
  };
  /* Test signals for setting up the speakers (receiver-generated, -20 dBFS RMS,
   * no EQ): one speaker or any together, through the time alignment. */
  var TEST_HZ = [20, 25, 32, 40, 50, 63, 80, 100, 125, 160, 200, 250, 315, 400, 500, 630, 800, 1000, 1250, 1600, 2000, 2500, 3150, 4000, 5000, 6300, 8000, 10000, 12500, 16000, 20000];
  var testSignal = 'off', testHz = 100, testChannels = 3, testSentAt = 0;
  function testSpeakers() { return codec === 'pcm' ? 3 : channels === '4.1' ? 31 : 7; }
  function sendTest() {
    var on = testChannels & testSpeakers();
    testSentAt = Date.now();
    if (window.AirTizenBridge && window.AirTizenBridge.testSignal) window.AirTizenBridge.testSignal(testSignal !== 'off' && on ? testSignal : 'off', testHz, on || 1);
    renderTest();
  }
  function renderTest() {
    var all = document.querySelectorAll('[data-test-channel]'), i, bit, can = testSpeakers();
    pressed('data-test', testSignal);
    for (i = 0; i < all.length; i++) {
      bit = Number(all[i].getAttribute('data-test-channel'));
      all[i].disabled = !(can & bit); all[i].setAttribute('aria-pressed', can & bit & testChannels ? 'true' : 'false');
    }
    text('test-fl', codec === 'pcm' ? 'Left' : 'Front left'); text('test-fr', codec === 'pcm' ? 'Right' : 'Front right');
    text('test-hz-value', 'Frequency: ' + (testHz < 1000 ? testHz + ' Hz' : testHz / 1000 + ' kHz'));
    $('test-hz-down').disabled = testSignal !== 'sine' || testHz <= TEST_HZ[0];
    $('test-hz-up').disabled = testSignal !== 'sine' || testHz >= TEST_HZ[TEST_HZ.length - 1];
    $('test-hz-value').disabled = testSignal !== 'sine';
  }
  function stepTestHz(sign) {
    var k = TEST_HZ.indexOf(testHz) + sign;
    testHz = TEST_HZ[Math.max(0, Math.min(TEST_HZ.length - 1, k))]; sendTest();
  }
  function confirmTwice(el, name) {
    var label = name === 'reset-settings' ? 'Reset all settings' : 'Clear and delete all logs', k, key, keys = [];
    if (el.getAttribute('data-armed') !== '1') {
      el.setAttribute('data-armed', '1'); el.textContent = 'Press OK again to confirm';
      setTimeout(function () { el.removeAttribute('data-armed'); el.textContent = label; }, 4000);
      return;
    }
    el.removeAttribute('data-armed'); el.textContent = label;
    if (name === 'clear-logs') {
      if (window.AirTizenBridge && window.AirTizenBridge.deleteLogs) window.AirTizenBridge.deleteLogs();
      text('full-log', 'All logs deleted.');
      return;
    }
    /* Every saved preference; the receiver's identity and AirPlay name stay. */
    try {
      for (k = 0; k < localStorage.length; k++) { key = localStorage.key(k); if (key && key.indexOf('airtizen.') === 0 && key !== 'airtizen.receiverId' && key !== 'airtizen.receiverName') keys.push(key); }
      for (k = 0; k < keys.length; k++) localStorage.removeItem(keys[k]);
    } catch (ignore) {}
    location.reload();
  }
  /* OLED burn-in protection (off by default; LCD/IPS panels do not need it):
   * the menus and Now Playing shift a few pixels each minute, and after three
   * minutes without music or a key press they dim. Video, mirroring and photos
   * are separate layers and stay untouched. */
  var ORBIT = [[0, 0], [4, 2], [6, -3], [2, -6], [-3, -4], [-6, 1], [-4, 5], [1, 6], [5, 4], [-1, -2]];
  var burn = { on: false, step: 0, idle: 0 };
  function setBurn(on) {
    burn.on = on; burn.idle = 0;
    try { localStorage.setItem('airtizen.burnin', on ? '1' : '0'); } catch (ignore) {}
    text('burnin-toggle', 'Burn-in protection: ' + (on ? 'On' : 'Off'));
    $('burnin-toggle').setAttribute('aria-pressed', on ? 'true' : 'false');
    if (!on) $('shell').style.webkitTransform = $('shell').style.transform = '';
    setClass(document.body, 'burn-dim', false);
  }
  function burnTick() {
    var p;
    if (!burn.on) return;
    p = ORBIT[++burn.step % ORBIT.length];
    $('shell').style.webkitTransform = $('shell').style.transform = 'translate(' + p[0] + 'px,' + p[1] + 'px)';
    burn.idle += 60;
    setClass(document.body, 'burn-dim', burn.idle >= 180);
  }
  function burnWake() { burn.idle = 0; if (hasClass(document.body, 'burn-dim')) setClass(document.body, 'burn-dim', false); }
  window.AirTizenBurnTick = burnTick; /* for the tests: one minute */
  /* Update check: the latest GitHub release, at start and twice a day. A TV
   * app cannot install packages itself, so this only tells you to update. */
  var UPDATES = 'https://api.github.com/repos/MrHumanRebel/airtizen/releases/latest', updateOn = true;
  function newer(a, b) {
    var x = String(a).replace(/^v/, '').split('.'), y = String(b).replace(/^v/, '').split('.'), k;
    for (k = 0; k < 3; k++) if ((parseInt(x[k], 10) || 0) !== (parseInt(y[k], 10) || 0)) return (parseInt(x[k], 10) || 0) > (parseInt(y[k], 10) || 0);
    return false;
  }
  function checkUpdate() {
    var xhr;
    if (!updateOn) return;
    xhr = new XMLHttpRequest();
    xhr.open('GET', UPDATES, true); xhr.timeout = 10000;
    xhr.onreadystatechange = function () {
      var tag, current = $('about-version').textContent, data;
      if (xhr.readyState !== 4 || xhr.status !== 200) return;
      try { data = JSON.parse(xhr.responseText); tag = String(data.tag_name || ''); } catch (ignore) { return; }
      if (!/^v?\d+\.\d+\.\d+$/.test(tag)) return;
      text('about-latest', tag.replace(/^v/, '') + (newer(tag, current) ? ' · update available' : ' · up to date'));
      text('update-note', 'AirTizen ' + tag.replace(/^v/, '') + ' is available. Install it from a computer, as the first time (see the README).');
      visible($('update-note'), updateOn && newer(tag, current));
    };
    xhr.send(null);
  }
  function setUpdateCheck(on) {
    updateOn = on;
    try { localStorage.setItem('airtizen.updates', on ? '1' : '0'); } catch (ignore) {}
    text('update-toggle', 'Update check: ' + (on ? 'On' : 'Off'));
    $('update-toggle').setAttribute('aria-pressed', on ? 'true' : 'false');
    if (on) checkUpdate(); else { visible($('update-note'), false); text('about-latest', '—'); }
  }
  /* Track change: Off; Gapless (a FLUSH lets queued audio play out; the
   * Dolby/DTS stream is not restarted); Fade (Gapless, with the old track
   * fading out and the next fading in). The receiver may restart: sent again with each status. */
  var TRANSITIONS = ['off', 'gapless', 'fade'], TRANSITION_NAMES = { off: 'Off', gapless: 'Gapless', fade: 'Fade' };
  var transition = 'off', transitionSent = null;
  function setTransition(mode) {
    transition = TRANSITION_NAMES[mode] ? mode : 'off';
    try { localStorage.setItem('airtizen.transition', transition); } catch (ignore) {}
    text('transition-toggle', 'Track change: ' + TRANSITION_NAMES[transition]);
    sendTransition(null);
  }
  function sendTransition(reported) {
    if (reported === transition || !window.AirTizenBridge || !window.AirTizenBridge.transition) return;
    if (reported === null && transitionSent === transition) return;
    transitionSent = transition; window.AirTizenBridge.transition(transition, null);
  }
  function setMeter(on) {
    setClass(document.body, 'meter-on', on);
    try { localStorage.setItem('airtizen.meter', on ? '1' : '0'); } catch (ignore) {}
    $('meter-toggle').setAttribute('aria-pressed', on ? 'true' : 'false');
    if (window.AirTizenViz) window.AirTizenViz.setMeter(on);
    vizShow();
  }
  function setTheme(value) {
    theme = value === 'light' ? 'light' : 'dark';
    setClass(document.body, 'light', theme === 'light');
    try { localStorage.setItem('airtizen.theme', theme); } catch (ignore) {}
    pressed('data-theme', theme);
    if (window.AirTizenEq) window.AirTizenEq.redraw();
  }
  /* Levels flow only while a visualizer is actually on screen. */
  function vizShow() {
    if (window.AirTizenViz) window.AirTizenViz.show(nowVisible && !menuOpen && !hasClass(document.body, 'fx-paused'));
  }

  /* ---------- Artwork and ambient gradient ---------- */
  /* Artwork reduced to 4×4 colours, then bilinearly widened to 48×27; the
   * compositor stretches that to full screen. One cheap draw per new cover. */
  /* Artwork colours: downscale in halving steps (true averages, no aliased
   * pixels), then upscale in doubling steps (each bilinear pass smooths the
   * previous one, so no diamond pattern or blotches). One-time work per cover;
   * the compositor stretches the 96x54 result. */
  var ambientWork = [];
  function work(index, w, h) {
    var c = ambientWork[index];
    if (!c) { c = ambientWork[index] = document.createElement('canvas'); }
    if (c.width !== w) c.width = w;
    if (c.height !== h) c.height = h;
    return c;
  }
  function step(source, target) {
    var ctx = target.getContext('2d');
    ctx.imageSmoothingEnabled = true;
    ctx.clearRect(0, 0, target.width, target.height);
    ctx.drawImage(source, 0, 0, source.width || source.naturalWidth, source.height || source.naturalHeight, 0, 0, target.width, target.height);
    return target;
  }
  function paintAmbient(img) {
    var back = ambientFront === 'ambient-a' ? 'ambient-b' : 'ambient-a', canvas = $(back), c;
    try {
      c = step(img, work(0, 64, 64));
      c = step(c, work(1, 16, 16));
      c = step(c, work(2, 4, 4));
      c = step(c, work(3, 8, 6));
      c = step(c, work(4, 16, 10));
      c = step(c, work(5, 32, 18));
      c = step(c, work(6, 48, 27));
      step(c, canvas);
    } catch (ignore) { return; }
    setClass(canvas, 'on', true); setClass($(ambientFront), 'on', false);
    setClass($('backdrop'), 'has-art', true);
    ambientFront = back;
  }
  /* Two vivid artwork colours for the visualizers. The artwork is another
   * origin, so it is read through XHR as a same-origin blob (an <img> of it
   * would taint the canvas). */
  /* Neutral white and grey: a grey cover (or none) never turns blue and pink. */
  var DEFAULT_COLORS = ['hsl(0,0%,94%)', 'hsl(0,0%,64%)'];
  function hueGap(a, b) { var d = Math.abs(a - b) % 360; return d > 180 ? 360 - d : d; }
  function tone(c, light) { return 'hsl(' + Math.round(c.h) + ',' + Math.round(Math.min(85, c.s * 160)) + '%,' + light + '%)'; }
  /* The light code (lights.js: Govee and WLED) is loaded only once one of them
   * is turned on: with both off, nothing of it runs or even parses. */
  var coverImg = null, lightsLoading = false;
  function eachLight(fn) { if (window.AirTizenLights) { fn(window.AirTizenLights); fn(window.AirTizenWled); } }
  function loadLights(enable) {
    var s;
    if (window.AirTizenLights || lightsLoading) return;
    lightsLoading = true; s = document.createElement('script'); s.src = 'js/lights.js';
    s.onload = function () {
      eachLight(function (L) { L.init(); });
      if (enable) { var L = enable === 'wled' ? window.AirTizenWled : window.AirTizenLights; if (!L.isOn()) L.toggle(); }
      eachLight(function (L) { L.panel(zone === 'panel' && panel === 'lights-panel'); if (coverImg) L.cover(coverImg); });
    };
    document.body.appendChild(s);
  }
  function pickColors(img) {
    var d, list = [], i, r, g, b, max, min, l, sat, h, best, second, k;
    /* Own canvases: the ambient ones are tainted by the cross-origin cover for good. */
    try { d = step(step(img, work(7, 64, 64)), work(8, 8, 8)).getContext('2d').getImageData(0, 0, 8, 8).data; } catch (ignore) { return; }
    for (i = 0; i < d.length; i += 4) {
      r = d[i] / 255; g = d[i + 1] / 255; b = d[i + 2] / 255; max = Math.max(r, g, b); min = Math.min(r, g, b); l = (max + min) / 2;
      sat = max === min ? 0 : (max - min) / (1 - Math.abs(2 * l - 1));
      h = max === min ? 0 : max === r ? ((g - b) / (max - min) + 6) % 6 : max === g ? (b - r) / (max - min) + 2 : (r - g) / (max - min) + 4;
      list.push({ h: h * 60, s: sat, w: max - min }); /* chroma: dark or pale noise scores low */
    }
    list.sort(function (x, y) { return y.w - x.w; });
    best = list[0];
    if (best.w < 0.12) { window.AirTizenViz.setColors(DEFAULT_COLORS[0], DEFAULT_COLORS[1]); return; }
    for (k = 1; k < list.length && !second; k++) if (list[k].w > 0.12 && hueGap(list[k].h, best.h) > 50) second = list[k];
    /* Saturation follows the cover (a muted cover stays muted); a cover with
     * one hue gets a lighter shade of it, never an invented complement. */
    window.AirTizenViz.setColors(tone(best, 62), second ? tone(second, 66) : tone(best, 80));
  }
  function artColors(id) {
    var xhr;
    if (!window.AirTizenViz) return;
    window.AirTizenViz.setColors(DEFAULT_COLORS[0], DEFAULT_COLORS[1]);
    if (!id || !window.URL || !URL.createObjectURL) return;
    xhr = new XMLHttpRequest();
    xhr.open('GET', 'http://127.0.0.1:45110/artwork/' + id, true);
    xhr.responseType = 'blob';
    if (window.AirTizenControl) window.AirTizenControl.authorize(xhr);
    xhr.onload = function () {
      var url, img;
      if (artwork !== id || xhr.status !== 200 || !xhr.response) return;
      url = URL.createObjectURL(xhr.response); img = new Image();
      img.onload = function () { URL.revokeObjectURL(url); if (artwork === id) { pickColors(img); coverImg = img; eachLight(function (L) { L.cover(img); }); } };
      img.onerror = function () { URL.revokeObjectURL(url); };
      img.src = url;
    };
    try { xhr.send(); } catch (ignore) {}
  }
  /* Fine grain over the stretched gradient breaks 8-bit banding on TV panels. */
  function grain() {
    var c = document.createElement('canvas'), ctx, data, i, v;
    try {
      c.width = c.height = 96; ctx = c.getContext('2d'); data = ctx.createImageData(96, 96);
      /* Alpha baked into the tile (~3.5%) and layered on the shade's own
       * background: no extra full-screen layer for the compositor. */
      for (i = 0; i < data.data.length; i += 4) { v = Math.random() * 255 | 0; data.data[i] = data.data[i + 1] = data.data[i + 2] = v; data.data[i + 3] = 9; }
      ctx.putImageData(data, 0, 0);
      var shade = $('ambient-shade');
      shade.style.backgroundImage = 'url(' + c.toDataURL('image/png') + '), ' + window.getComputedStyle(shade).backgroundImage;
    } catch (ignore) {}
  }
  function clearAmbient() { setClass($('ambient-a'), 'on', false); setClass($('ambient-b'), 'on', false); setClass($('backdrop'), 'has-art', false); }
  function setArtwork(id) {
    var url, img;
    if (id === artwork) return;
    artwork = id;
    artColors(id);
    if (!id) { $('cover-art').src = $('vinyl-label').src = LOGO; clearAmbient(); return; }
    url = 'http://127.0.0.1:45110/artwork/' + id;
    if (window.AirTizenControl) url = window.AirTizenControl.url(url);
    img = new Image();
    img.onload = function () {
      var cover = $('cover-art'), prev = $('cover-prev');
      if (artwork !== id) return;
      /* Crossfade: the old cover sits on top and fades out over the new one. */
      if (cover.getAttribute('src') && cover.getAttribute('src') !== LOGO) {
        prev.src = cover.src; setClass(prev, 'show', true); void prev.offsetWidth;
      }
      cover.src = $('vinyl-label').src = url; paintAmbient(img);
      setTimeout(function () { setClass(prev, 'show', false); }, 30);
    };
    img.onerror = function () { if (artwork === id) { $('cover-art').src = $('vinyl-label').src = LOGO; clearAmbient(); } };
    img.src = url;
  }

  /* ---------- Progress (interpolated between status polls) ---------- */
  function clock(seconds) {
    seconds = Math.max(0, Math.floor(seconds));
    var m = Math.floor(seconds / 60), s = seconds % 60;
    return m + ':' + (s < 10 ? '0' : '') + s;
  }
  /* The bar is one compositor transition from "now" to the end of the track:
   * perfectly smooth, no per-frame JavaScript. It is re-planned only when the
   * play state changes or the sender's position differs by more than 1.5 s
   * (seek or new track); small status jitter never moves it. */
  function elapsedNow() {
    var t = progress.pos + (progress.playing ? (Date.now() - progress.at) / 1000 : 0);
    return Math.max(0, Math.min(t, progress.dur));
  }
  var BAR = 820;
  function move(el, x, seconds) {
    var value = 'translateX(' + x.toFixed(2) + 'px)';
    el.style.webkitTransition = el.style.transition = 'none';
    el.style.webkitTransform = el.style.transform = value;
    return el;
  }
  /* 30 steps per second, each about a tenth of a pixel: looks continuous (5
   * did not on the TV), and the compositor still rests every other frame. */
  function glide(el, x, seconds) {
    var timing = ' ' + seconds.toFixed(3) + 's steps(' + Math.max(1, Math.ceil(seconds * 30)) + ', end)';
    el.style.webkitTransition = '-webkit-transform' + timing;
    el.style.transition = 'transform' + timing;
    el.style.webkitTransform = el.style.transform = 'translateX(' + x.toFixed(2) + 'px)';
  }
  /* Played window (wave) and remaining window (line) slide in opposite
   * directions; their contents counter-slide so the wave and line stay put. */
  function setBar(fraction, seconds) {
    var p = fraction * BAR, parts = [
      [$('progress-fill'), p - BAR, 0], [$('wave-hold'), BAR - p, 0],
      [$('rest-clip'), p, BAR], [$('rest-hold'), -p, -BAR], [$('progress-knob'), p, BAR]
    ], i;
    for (i = 0; i < parts.length; i++) move(parts[i][0], parts[i][1]);
    if (seconds > 0) {
      void $('progress').offsetWidth; /* commit start positions before animating */
      for (i = 0; i < parts.length; i++) glide(parts[i][0], parts[i][2], seconds);
    }
  }
  function planBar() {
    var elapsed = elapsedNow();
    if (!nowVisible || !progress.dur) { setBar(0, 0); return; }
    setBar(elapsed / progress.dur, progress.playing ? progress.dur - elapsed : 0);
  }
  function tick() {
    var elapsed;
    clearTimeout(tickTimer);
    if (!nowVisible) return;
    if (!progress.dur) { text('time-elapsed', ''); text('time-remaining', ''); return; }
    elapsed = elapsedNow();
    text('time-elapsed', clock(elapsed));
    text('time-remaining', '-' + clock(progress.dur - Math.floor(elapsed)));
    /* Next update exactly when the displayed second changes. */
    if (progress.playing) tickTimer = setTimeout(tick, Math.max(50, (1 - (elapsed % 1)) * 1000 + 20));
  }
  /* Re-run the copy's entrance animation (track change). */
  var trackKey = '';
  function replayCopy() {
    var items = document.querySelectorAll('#now .music-copy > *'), i;
    for (i = 0; i < items.length; i++) items[i].style.webkitAnimation = items[i].style.animation = 'none';
    void document.body.offsetWidth;
    for (i = 0; i < items.length; i++) items[i].style.webkitAnimation = items[i].style.animation = '';
  }
  function updateProgress(track, s, playing) {
    var rate = Number(s.rate) > 0 ? Number(s.rate) : 44100;
    var dur = (track.durationSamples || 0) / rate, pos = (track.positionSamples || 0) / rate;
    var key = (track.positionSamples || 0) + '/' + (track.durationSamples || 0), replan = false;
    if (key !== progress.key) {
      progress.key = key;
      if (Math.abs(dur - progress.dur) > 0.5 || Math.abs(pos - elapsedNow()) > 1.5) {
        progress.pos = pos; progress.dur = dur; progress.at = Date.now(); replan = true;
      }
    }
    setClass($('progress'), 'playing-now', playing && nowVisible);
    if (playing !== progress.playing) {
      progress.pos = elapsedNow(); progress.at = Date.now(); progress.playing = playing; replan = true;
    }
    if (nowVisible !== progress.visible) { progress.visible = nowVisible; replan = true; }
    if (replan) { planBar(); tick(); lyricsUpdate(); }
  }
  /* Lyrics style: the song's synced lyrics beside the cover. Nothing is
   * looked up in any other style, or while nothing plays. */
  var lyricsTrack = null;
  function lyricsUpdate() {
    var L = window.AirTizenLyrics;
    if (!L) return;
    if (style !== 'lyrics' || !nowVisible || !lyricsTrack) { L.stop(); setClass(document.body, 'lyrics-on', false); return; }
    L.track(lyricsTrack.artist || '', lyricsTrack.title || '', lyricsTrack.album || '', progress.dur);
    L.sync(progress.playing);
  }
  function quality(s) {
    var codec = s.codec || '', rate = Number(s.rate) || 0, parts = [];
    if (!codec || codec === '—') return '';
    parts.push(codec === 'ALAC' || /^Snapcast/.test(codec) ? codec : 'AAC');
    if (rate) parts.push((rate / 1000).toFixed(rate % 1000 ? 1 : 0) + ' kHz');
    parts.push('16-bit');
    if (codec === 'ALAC' || /^Snapcast/.test(codec)) parts.push('Lossless');
    if (s.output && s.output !== 'pcm') parts.push(CODEC_NAMES[s.output.split('-')[0]] + ' ' + s.output.split('-')[1]);
    return parts.join(' · ');
  }

  /* ---------- Volume indicator ---------- */
  var volumeVersion = -1, volumeTimer;
  function showVolume(audio) {
    var version = audio.volumeVersion, db = Number(audio.volumeDb), level, hud = $('volume-hud');
    if (version == null) return;
    if (volumeVersion === -1 || version === volumeVersion) { volumeVersion = version; return; } /* not on first sight */
    volumeVersion = version;
    level = db <= -144 ? 0 : Math.max(0, Math.min(1, (db + 30) / 30));
    $('volume-fill').style.webkitTransform = $('volume-fill').style.transform = 'scaleX(' + level.toFixed(3) + ')';
    setClass(hud, 'muted', level === 0); setClass(hud, 'low', level > 0 && level < 0.5);
    setClass(hud, 'show', true);
    clearTimeout(volumeTimer);
    volumeTimer = setTimeout(function () { setClass(hud, 'show', false); }, 1600);
  }

  /* ---------- Screen saver: stay on while something plays ---------- */
  var awake = null;
  function keepAwake(on) {
    if (on === awake) return;
    awake = on;
    try {
      var common = window.webapis && window.webapis.appcommon;
      if (common && common.setScreenSaver) common.setScreenSaver(on ? common.AppCommonScreenSaverState.SCREEN_SAVER_OFF : common.AppCommonScreenSaverState.SCREEN_SAVER_ON);
    } catch (ignore) {}
  }

  /* ---------- Remote control of the sender (DACP) ---------- */
  var remoteAvailable = false, optimisticUntil = 0, renameEdited = false;
  function remote(command) {
    if (!remoteAvailable || !window.AirTizenBridge) return;
    if (command === 'playpause') { /* flip at once; the sender's state confirms */
      setClass($('np-play'), 'is-playing', !hasClass($('np-play'), 'is-playing')); optimisticUntil = Date.now() + 2500;
    }
    window.AirTizenBridge.remote(command);
  }
  /* ---------- MQTT (Home Assistant) ---------- */
  var mqttOn = false, mqttPolled = 0, mqttSent = false; /* false: the fields need a correction, and the hint stays */
  var MQTT_STATES = { off: 'Off', connecting: 'Connecting…', connected: 'Connected', error: 'Error' };
  function mqttRender(res) {
    if (!mqttSent) return;
    if (!res || !res.ok) { text('mqtt-state', 'Not available'); return; }
    if (res.state === 'off' && mqttOn) { mqttSend(); return; } /* the receiver restarted */
    text('mqtt-state', (MQTT_STATES[res.state] || res.state) + (res.state === 'connected' ? ' to ' + res.broker + ' · topic ' + res.base : '') + (res.error ? ': ' + res.error : ''));
  }
  function mqttSend() {
    var broker = ($('mqtt-broker').value || '').replace(/\s+/g, ''), m = /^(\d{1,3}(?:\.\d{1,3}){3})(?::(\d{1,5}))?$/.exec(broker),
      topic = ($('mqtt-topic').value || '').replace(/\s+/g, ''), user = $('mqtt-user').value || '', pass = $('mqtt-pass').value || '', saved;
    mqttSent = false;
    text('mqtt-toggle', 'MQTT: ' + (mqttOn ? 'On' : 'Off'));
    $('mqtt-toggle').setAttribute('aria-pressed', mqttOn ? 'true' : 'false');
    visible($('mqtt-fields'), mqttOn);
    if (mqttOn && !m) { text('mqtt-state', 'Broker: an IPv4 address, for example 192.168.1.10 or 192.168.1.10:1883'); return; }
    if (topic && !/^[A-Za-z0-9_-]+(\/[A-Za-z0-9_-]+)*$/.test(topic)) { text('mqtt-state', 'Topic: letters, digits, _ - and /'); return; }
    if (/[^\x20-\x7e]/.test(user + pass)) { text('mqtt-state', 'User and password: plain ASCII characters'); return; }
    saved = { on: mqttOn, broker: broker, topic: topic, user: user, pass: pass };
    try { localStorage.setItem('airtizen.mqtt', JSON.stringify(saved)); } catch (ignore) {}
    mqttPolled = new Date().getTime(); mqttSent = true;
    if (window.AirTizenBridge && window.AirTizenBridge.mqtt)
      window.AirTizenBridge.mqtt([mqttOn ? '1' : '0', m ? m[1] : '', m && m[2] ? m[2] : '', user, pass, topic].join('\n'), mqttRender);
  }
  function mqttPoll() {
    var now = new Date().getTime();
    if (!mqttOn || !mqttSent || !window.AirTizenBridge || !window.AirTizenBridge.mqtt || now - mqttPolled < (panel === 'protocols-panel' ? 1500 : 10000)) return;
    mqttPolled = now; window.AirTizenBridge.mqtt(null, mqttRender);
  }

  /* ---------- Snapcast multiroom ---------- */
  var dlnaOn = true;
  function dlnaSend() {
    try { localStorage.setItem('airtizen.dlna', dlnaOn ? '1' : '0'); } catch (ignore) {}
    text('dlna-toggle', 'DLNA / UPnP: ' + (dlnaOn ? 'On' : 'Off'));
    $('dlna-toggle').setAttribute('aria-pressed', dlnaOn ? 'true' : 'false');
    if (window.AirTizenBridge && window.AirTizenBridge.dlna) window.AirTizenBridge.dlna(dlnaOn);
  }
  var snapcastOn = false, snapcastPolled = 0;
  var SNAP_STATES = { off: 'Off', searching: 'Looking for a server…', none: 'No server found', connecting: 'Connecting…', ready: 'Connected · waiting for music', playing: 'Playing', error: 'Error' };
  function snapcastRender(res) {
    if (!res || !res.ok) return;
    /* The receiver restarted without the setting: send it again. */
    if (res.state === 'off' && snapcastOn) { snapcastSend(); return; }
    var line = SNAP_STATES[res.state] || res.state;
    if (res.server && /^(connecting|ready|playing)$/.test(res.state)) line += ' · ' + res.server;
    if (res.state === 'error' && res.error) line += ': ' + res.error;
    text('snapcast-state', line);
  }
  function snapcastSend() {
    var host = ($('snapcast-host').value || '').replace(/\s+/g, ''), setting = (snapcastOn ? '1' : '0') + (host ? ',' + host : '');
    if (host && !/^\d{1,3}(\.\d{1,3}){3}(:\d{1,5})?$/.test(host)) { text('snapcast-state', 'Server address: 192.168.1.10 or 192.168.1.10:1704, or empty'); return; }
    try { localStorage.setItem('airtizen.snapcast', setting); } catch (ignore) {}
    text('snapcast-toggle', 'Snapcast multiroom: ' + (snapcastOn ? 'On' : 'Off'));
    $('snapcast-toggle').setAttribute('aria-pressed', snapcastOn ? 'true' : 'false');
    snapcastPolled = new Date().getTime();
    if (window.AirTizenBridge) window.AirTizenBridge.snapcast(setting, snapcastRender);
  }
  function snapcastPoll() {
    var now = new Date().getTime();
    if (!snapcastOn || !window.AirTizenBridge || now - snapcastPolled < (panel === 'protocols-panel' ? 1500 : 5000)) return;
    snapcastPolled = now; window.AirTizenBridge.snapcast(null, snapcastRender);
  }

  function rename() {
    var input = $('receiver-name-input'), name = input.value.replace(/^\s+|\s+$/g, '');
    if (!window.AirTizenValidName || !window.AirTizenValidName(name)) { text('rename-note', 'Use 1–48 letters, numbers, spaces or symbols, without dots.'); return; }
    text('rename-note', 'Saving…');
    window.AirTizenBridge.rename(name, function (res) {
      renameEdited = false;
      text('rename-note', res.ok ? 'Saved. Choose “' + name + '” in AirPlay.' : 'The name could not be saved.');
      if (res.ok) render(res);
    });
  }

  /* ---------- Render ---------- */
  /* A mirroring sender connects seconds before its first picture. Now playing
   * waits for it, and comes for music (mirroring sound is AAC-ELD), when the
   * video fails, or when no picture arrives. Once up, it stays through pauses. */
  var waitingSince = 0, waitingTimer = 0;
  function audioOnly(res) {
    var s = res.status || {}, v = res.video || {}, d = window.AirTizenVideo && window.AirTizenVideo.debugSnapshot ? window.AirTizenVideo.debugSnapshot() : {}, left;
    clearTimeout(waitingTimer);
    if (d.fallback || (d.metrics || {}).state === 'error') return true;
    if (!v.mime && (s.audio === 'playing' || s.audio === 'paused') && s.codec !== 'AAC-ELD') return true;
    if (!waitingSince) waitingSince = Date.now();
    left = (v.mime ? 12000 : 5000) - (Date.now() - waitingSince);
    if (left <= 0) return true;
    waitingTimer = setTimeout(function () { if (lastResult) render(lastResult); }, left + 50);
    return false;
  }
  function render(res) {
    updateClock();
    var s = res.status || {}, caps = res.capabilities || {}, track = res.nowPlaying || {};
    var video = window.AirTizenVideo && window.AirTizenVideo.isActive && window.AirTizenVideo.isActive();
    var playing = s.audio === 'playing' || s.audio === 'host_stub', name = res.receiverName || 'AirTizen TV';
    if (playing) burnWake();
    if (res.audio && typeof res.audio.transition === 'string' && res.audio.transition !== transition) { transitionSent = null; sendTransition(null); }
    /* Stopped by the receiver (AirPlay took the output, or 10 minutes passed). */
    if (res.audio && res.audio.test && res.audio.test.signal === 'off' && testSignal !== 'off' && Date.now() - testSentAt > 2000) { testSignal = 'off'; renderTest(); }
    running = res.ok && res.service === 'running';
    lastResult = res;
    if (running && !wasRunning && window.AirTizenEq) window.AirTizenEq.resend();
    if (running && !wasRunning) sendOutput(); /* a fresh receiver starts with PCM */
    if (running && !wasRunning && !dlnaOn) dlnaSend(); /* a fresh receiver starts with DLNA on */
    if (running && !wasRunning && developer && window.AirTizenBridge.logging) window.AirTizenBridge.logging(true); /* a fresh receiver starts with logging off */
    wasRunning = running;

    text('discovery-toggle', 'Discovery profile: ' + (res.discovery && res.discovery.experimental ? 'UxPlay test' : 'Native'));
    text('receiver-name', name); text('receiver-name-step', name); text('info-name', name);
    text('hero-status', !res.ok ? 'Receiver unavailable' : res.service === 'failed' ? 'Receiver startup failed' : s.connected ? 'You’re connected' : running ? (caps.audioOutput === 'host_stub' ? 'Receiver test mode' : 'Ready for AirPlay') : 'Receiver stopped');
    text('hero-detail', !res.ok ? 'The receiver is starting. Open Diagnostics in the menu if this persists.' : running ? 'Stream music, mirror your screen or share photos and videos.' : res.service === 'failed' ? (s.detail || 'Open Diagnostics in the menu.') : 'Start the receiver from the menu to accept AirPlay.');
    text('receiver-action', running ? 'Stop receiver' : 'Start receiver');
    $('receiver-action').setAttribute('data-action', running ? 'stop' : 'start');
    var chipText = !res.ok ? 'Service unavailable' : s.connected ? 'Connected' : running ? 'Ready' : 'Stopped';
    text('connection-state', chipText); text('side-state', chipText + (s.connected && s.device ? ' · ' + s.device : ''));
    var chipClass = !res.ok ? 'off' : s.connected ? 'live' : running ? 'online' : '';
    if ($('status-chip').className !== chipClass) $('status-chip').className = chipClass;
    text('proto-airplay', running ? 'On' : 'Stopped');
    text('info-service', !res.ok ? 'Unavailable' : running ? 'Running' : res.service === 'failed' ? 'Failed' : 'Stopped');
    text('info-device', s.connected ? (s.device || 'AirPlay device') : 'None');
    text('info-audio', s.connected ? (quality(s) || s.audio) : '—');
    snapcastPoll(); mqttPoll();
    text('capability-note', !res.ok ? 'Waiting for the receiver…' : caps.mirroring ? (caps.photos ? 'Music · Screen mirroring · Video · Photos' : 'Screen mirroring and audio') : 'Audio receiver');
    if (caps.audioOutput === 'host_stub') text('capability-note', 'Host test mode · Audio output is silent; video uses the browser decoder.');

    /* Now playing takes the whole screen while a sender streams audio. */
    if (!s.connected || video) waitingSince = 0;
    nowVisible = !!s.connected && !video && (nowVisible || audioOnly(res));
    visible($('now'), nowVisible); visible($('home'), !nowVisible);
    if ($('shell').className !== (nowVisible ? 'mode-now' : 'mode-home')) $('shell').className = nowVisible ? 'mode-now' : 'mode-home';
    setClass(document.body, 'now-mode', nowVisible);
    text('device-name', s.device || 'AirPlay device');
    text('track-title', track.title || 'AirPlay audio');
    text('track-artist', track.artist || '');
    text('track-album', track.album || '');
    text('quality-badge', quality(s));
    text('duration-badge', track.durationSamples ? clock(track.durationSamples / (Number(s.rate) > 0 ? Number(s.rate) : 44100)) : '');
    text('media-state', s.audio === 'playing' ? 'Playing' : s.audio === 'host_stub' ? 'Test output' : 'Paused');
    setClass($('media-state-badge'), 'playing', playing);
    setClass($('now'), 'playing', playing);
    var key = [track.title, track.artist, track.album].join('|');
    if (nowVisible && progress.visible && key !== trackKey && trackKey) replayCopy();
    /* TV remote drives the sender when it published its remote-control identity. */
    remoteAvailable = !!(res.remote && res.remote.available);
    visible($('np-controls'), nowVisible && remoteAvailable);
    if (!optimisticUntil || Date.now() > optimisticUntil) setClass($('np-play'), 'is-playing', playing);
    if (!nowVisible && document.activeElement && hasClass(document.activeElement, 'tbtn')) $('menu-button').focus();
    showVolume(res.audio || {});
    keepAwake(!!s.connected || video || !!(window.AirTizenShare && window.AirTizenShare.isActive()));
    if (panel === 'receiver-panel' && document.activeElement !== $('receiver-name-input') && !renameEdited) $('receiver-name-input').value = res.receiverName || 'AirTizen TV';
    trackKey = key;
    var share = window.AirTizenShare && window.AirTizenShare.isActive && window.AirTizenShare.isActive();
    setClass(document.body, 'fx-paused', !!(video || share || !hasClass($('photo-overlay'), 'hidden')));
    eachLight(function (L) { L.update(playing && nowVisible && !share && hasClass($('photo-overlay'), 'hidden'), nowVisible && !share, nowVisible); });
    vizShow();
    text('eq-badge', window.AirTizenEq ? window.AirTizenEq.summary() : '');
    visible($('eq-badge'), !!(window.AirTizenEq && window.AirTizenEq.state().enabled));
    setArtwork(nowVisible ? (track.artwork || 0) : 0);
    lyricsTrack = track;
    updateProgress(track, s, playing && nowVisible);
    lyricsUpdate();

    var platform = window.AirTizenPlatform || {}, embedded = window.AirTizenEmbedded || {};
    if (!res.ok && embedded.error) text('hero-detail', embedded.error);
    text('about-platform', 'Tizen ' + (platform.version || 'unknown'));
    /* Diagnostics text is built only while its panel is visible, as one string
     * (one DOM write, skipped when unchanged). */
    if (panel === 'log-overlay') {
      var details = 'Embedded receiver: ' + (embedded.phase || 'not loaded') + '\n' + 'Platform: ' + (platform.version || 'unknown') + '   WebAssembly: ' + !!platform.webAssembly + '   MediaSource: ' + !!platform.mediaSource + '\n' + (platform.userAgent || '') + '\n' + 'mDNS: ' + s.mdns + '   RAOP: ' + s.raop + '   Pairing: ' + s.pair + '\nAudio: ' + s.audio + '   Codec: ' + s.codec + '   Rate: ' + s.rate + (res.audio && res.audio.gaps ? '   Gaps: ' + res.audio.gaps.underruns + ' underruns · ' + res.audio.gaps.lost + ' lost · ' + res.audio.gaps.overflows + ' overflows' : '') + '\nEQ: ' + (window.AirTizenEq ? window.AirTizenEq.csv() : 'n/a') + '   Loudness: ' + (res.audio && typeof res.audio.loudnessDb === 'number' ? res.audio.loudnessDb.toFixed(1) + ' dB' : 'n/a') + '\nLast error: ' + (s.lastError || 'none');
      if (res.discovery) details += '\nDiscovery: ' + res.discovery.profile + '   Model: ' + res.discovery.model + '\nAdvertised: ' + res.discovery.features + '   Implemented: ' + res.discovery.implementedFeatures;
      if (codec !== 'pcm' && window.AirTizenAudioStream) details += '\nBitstream player: ' + window.AirTizenAudioStream.debugSnapshot().detail;
      if (window.AirTizenVideo && window.AirTizenVideo.debugSnapshot) {
        var presentation = window.AirTizenVideo.debugSnapshot(), metrics = presentation.metrics || {};
        details += '\nVideo: ' + presentation.mode + '   State: ' + (metrics.state || 'idle') + (metrics.code != null ? '   Code: ' + metrics.code : '') +
          (presentation.mode !== 'samsung-esplayer' && presentation.esFallbackCode != null ? '   ESPlayer fallback: code ' + presentation.esFallbackCode : '');
        if (metrics.frames != null) {
          if (presentation.mode === 'samsung-esplayer') {
            details += '\nAppended: ' + metrics.frames + '   Queued: ' + metrics.queuedFrames + '   Dropped: ' + metrics.droppedPictures + '\nESPlayer buffer average: ' + metrics.averageMs + ' ms   Last: ' + metrics.lastMs + ' ms';
          } else {
            details += '\nPresented: ' + metrics.frames + '   Queued: ' + metrics.queuedFrames + '   Dropped pictures: ' + metrics.droppedPictures + '\nTV presentation average: ' + metrics.averageMs + ' ms   Last: ' + metrics.lastMs + ' ms (excludes sender/network/panel)';
          }
        }
      }
      text('runtime-details', details);
      var logText = res.log || (developer ? 'No recent log entries.' : 'Logging is off. Turn on Developer mode to record logs.'), logEl = $('full-log');
      if (logEl.textContent !== logText) { logEl.textContent = logText; logEl.scrollTop = logEl.scrollHeight; }
    }
  }

  /* ---------- Receiver control ---------- */
  /* The receiver pushes changes; polling is only a safety net then. */
  function pushAlive() { var b = window.AirTizenBridge; return !!(b && b.pushAt && Date.now() - b.pushAt < 3500); }
  function refresh() {
    if (busy) { timer = setTimeout(refresh, pushAlive() ? 4000 : 1200); return; }
    busy = true;
    window.AirTizenBridge.status(function (res) {
      busy = false;
      /* A single slow poll (busy TV CPU) must not flash the UI back to Home:
       * keep the last good state until three polls in a row fail. */
      if (res && res.ok) { failedPolls = 0; render(res); }
      else if (++failedPolls >= 3 || !lastResult || !lastResult.ok) render(res);
      timer = setTimeout(refresh, pushAlive() ? 4000 : 1200);
      if (pendingControl) { var command = pendingControl; pendingControl = null; control(command); }
    });
  }
  function control(name) {
    if (busy) { pendingControl = name; return; }
    busy = true; clearTimeout(timer); $('receiver-action').disabled = true;
    var complete = function (res) {
      busy = false; $('receiver-action').disabled = false; render(res);
      if (zone === 'panel' && panel === 'receiver-panel' && document.activeElement === document.body) $('receiver-action').focus();
      timer = setTimeout(refresh, pushAlive() ? 4000 : 1200);
    };
    if (name === 'discovery') window.AirTizenBridge.discovery(lastResult && lastResult.discovery && lastResult.discovery.experimental ? 'native' : 'uxplay-test', complete);
    else window.AirTizenBridge[name](complete);
  }
  function action(name, el) {
    var part;
    var eq = window.AirTizenEq;
    if (el && el.tagName === 'BUTTON') {
      setClass(el, 'pressed', false); void el.offsetWidth; setClass(el, 'pressed', true);
      setTimeout(function () { setClass(el, 'pressed', false); }, 260);
    }
    if (name === 'menu') { if (menuOpen) closeMenu(); else openMenu(); }
    else if (name === 'home') closeMenu();
    else if (name === 'panel') showPanel(el.getAttribute('data-panel'));
    else if (name === 'start' || name === 'stop') control(name);
    else if (name === 'developer') setDeveloper(!developer);
    else if (name === 'discovery' && developer) control('discovery');
    else if (name === 'reset-settings' || name === 'clear-logs') confirmTwice(el, name);
    else if (name === 'clear') { window.AirTizenBridge.clearLog(); text('full-log', 'Local log cleared. Service logs are retained.'); }
    else if (name === 'eq-toggle' && eq) eq.toggle();
    else if (name === 'eq-preset' && eq) eq.nextPreset();
    else if (name === 'eq-mode' && eq) eq.toggleMode();
    else if (/^peq-/.test(name) && eq) eq.peq(name);
    else if (name === 'eq-headroom' && eq) eq.toggleHeadroom();
    else if (name === 'eq-loudness' && eq) eq.toggleLoudness();
    else if (name === 'eq-boost' && eq) eq.nextBoost();
    else if (name === 'eq-reset' && eq) eq.reset();
    else if (name === 'remote') remote(el.getAttribute('data-command'));
    else if (name === 'rename') rename();
    else if (name === 'style') setStyle(el.getAttribute('data-style'));
    else if (name === 'meter') setMeter(!hasClass(document.body, 'meter-on'));
    else if (name === 'burnin') setBurn(!burn.on);
    else if (name === 'transition') setTransition(TRANSITIONS[(TRANSITIONS.indexOf(transition) + 1) % TRANSITIONS.length]);
    else if (name === 'update-check') setUpdateCheck(!updateOn);
    else if (name === 'lights') { if (window.AirTizenLights) window.AirTizenLights.toggle(); else loadLights('govee'); }
    else if (name === 'lights-brightness' && window.AirTizenLights) window.AirTizenLights.nextBrightness();
    else if (name === 'lights-pick' && window.AirTizenLights) window.AirTizenLights.nextLight();
    else if (name === 'wled') { if (window.AirTizenWled) window.AirTizenWled.toggle(); else loadLights('wled'); }
    else if (name === 'wled-brightness' && window.AirTizenWled) window.AirTizenWled.nextBrightness();
    else if (name === 'wled-pick' && window.AirTizenWled) window.AirTizenWled.nextLight();
    else if (name === 'phone' && window.AirTizenPhone) window.AirTizenPhone.toggle();
    else if (name === 'phone-new' && window.AirTizenPhone) window.AirTizenPhone.renew();
    else if (name === 'dlna') { dlnaOn = !dlnaOn; dlnaSend(); }
    else if (name === 'snapcast') { snapcastOn = !snapcastOn; snapcastSend(); }
    else if (name === 'snapcast-save') snapcastSend();
    else if (name === 'mqtt') { mqttOn = !mqttOn; mqttSend(); }
    else if (name === 'mqtt-save') mqttSend();
    else if (name === 'mirror-down') setMirrorDelay(mirrorDelay - 50);
    else if (name === 'mirror-up') setMirrorDelay(mirrorDelay + 50);
    else if (name === 'mirror-reset') setMirrorDelay(0);
    else if (name === 'mirror-player') setMirrorPlayer(mirrorPlayer === 'direct' ? 'compatible' : 'direct');
    else if (name === 'fit') setFit(el.getAttribute('data-fit'));
    else if (name === 'codec') setCodec(el.getAttribute('data-codec'), channels, el);
    else if (name === 'channels') setCodec(codec, el.getAttribute('data-channels'));
    else if (name === 'test-signal') { testSignal = el.getAttribute('data-test'); sendTest(); }
    else if (name === 'test-hz-down' || name === 'test-hz-up') stepTestHz(name === 'test-hz-up' ? 1 : -1);
    else if (/^test-(fl|fr|sub|rl|rr)$/.test(name)) { testChannels ^= Number(el.getAttribute('data-test-channel')); sendTest(); }
    else if (name === 'test-all') { testChannels = testSpeakers(); sendTest(); }
    else if (name === 'delay-down' || name === 'delay-up') stepDelay(name === 'delay-up' ? 1 : -1);
    else if (name === 'delay-unit') { delayUnit = delayUnit === 'ms' ? 'm' : delayUnit === 'm' ? 'fine' : 'ms'; saveTuning(); }
    else if (name === 'front-down' || name === 'front-up') { frontDelay = stepUs(frontDelay, name === 'front-up' ? 1 : -1, 20000); saveTuning(); }
    else if (name === 'sub-down' || name === 'sub-up') { subDelay = stepUs(subDelay, name === 'sub-up' ? 1 : -1, 20000); saveTuning(); }
    else if (name === 'rear-polarity') { rearInvert = !rearInvert; saveTuning(); }
    else if (name === 'slope') { slope = el.getAttribute('data-slope'); saveTuning(); }
    else if (name === 'sub-polarity') { subInvert = !subInvert; saveTuning(); }
    else if (name === 'crossover-down' || name === 'crossover-up') { setCrossover(crossover + (name === 'crossover-up' ? 10 : -10)); saveTuning(); }
    else if ((part = /^(front|rear|sub)-level-(up|down)$/.exec(name))) { levels[part[1]] = clampLevel(levels[part[1]] + (part[2] === 'up' ? 5 : -5)); saveTuning(); }
    else if (name === 'theme') setTheme(el.getAttribute('data-theme'));
  }
  function back() {
    var active = document.activeElement;
    if (active && active.id === 'eq-bands') { focusAt(currentIndex() - 1); return; }
    if (zone === 'panel') { backFromPanel(); return; }
    if (menuOpen) { closeMenu(); return; }
    if (window.AirTizenVideo && window.AirTizenVideo.isActive()) { control('stop'); return; }
    eachLight(function (L) { L.release(); }); /* the lights get their own colours back */
    setTimeout(function () { try { window.tizen.application.getCurrentApplication().exit(); } catch (ignore) {} }, window.AirTizenLights ? 400 : 0);
  }
  var MEDIA = { 10252: 'playpause', 415: 'playpause', 19: 'playpause', 10233: 'nextitem', 417: 'nextitem', 10232: 'previtem', 412: 'previtem' };
  /* Home zone while Now Playing shows the transport: menu button, prev, play, next. */
  function nowKey(code, active) {
    var order = ['np-prev', 'np-play', 'np-next'], i = active ? order.indexOf(active.id) : -1;
    if (i >= 0) {
      if (code === 37) { if (i > 0) $(order[i - 1]).focus(); else $('menu-button').focus(); }
      else if (code === 39) { if (i < 2) $(order[i + 1]).focus(); }
      else if (code === 38) $('menu-button').focus();
      return true;
    }
    if (code === 39 || code === 40) { $('np-play').focus(); return true; }
    return false;
  }
  function key(e) {
    var code = e.keyCode || e.which, active = document.activeElement, index = currentIndex();
    /* Text field: the TV keyboard and caret keys belong to the field. */
    if (active && active.tagName === 'INPUT' && (code === 13 || code === 37 || code === 39 || (code >= 48 && code <= 90) || code === 8 || code === 32)) { renameEdited = true; return; }
    if (MEDIA[code] && remoteAvailable && nowVisible) { remote(MEDIA[code]); e.preventDefault(); return; }
    if (code === 10009 || code === 27) back();
    else if (active && active.id === 'eq-bands' && window.AirTizenEq && window.AirTizenEq.key(code)) { /* band strip consumed it */ }
    else if (active && active.id === 'eq-bands' && code === 37) focusAt(index - 1);
    else if ((code === 37 || code === 38 || code === 39 || code === 40) && zone !== 'home' && index === -1) focusAt(0); /* focus was lost: recover first */
    else if (code === 37 || code === 38 || code === 39 || code === 40) {
      if (zone === 'home' && nowVisible && remoteAvailable && nowKey(code, active)) { /* transport */ }
      else if (zone === 'home') { if (code === 37 || index === -1) openMenu(); else $('menu-button').focus(); }
      else if (zone === 'nav') { if (code === 39) { if (active && active.getAttribute('data-panel')) showPanel(active.getAttribute('data-panel')); } else if (code === 37) closeMenu(); else focusAt(index + (code === 38 ? -1 : 1)); }
      else if ((code === 37 || code === 38) && index <= 0) backFromPanel();
      else focusAt(index + (code === 37 || code === 38 ? -1 : 1));
    }
    else if (code === 13) {
      if (zone === 'home' && window.AirTizenShare && window.AirTizenShare.isActive()) { window.AirTizenShare.play(); e.preventDefault(); return; }
      if (zone === 'home' && (!active || active === document.body)) { openMenu(); e.preventDefault(); return; }
      if (active && active.tagName === 'BUTTON') action(active.getAttribute('data-action'), active);
    }
    else if (code === 406 && developer) showPanel('log-overlay');
    else if (code === 404) setFit(FITS[(FITS.indexOf(fit) + 1) % FITS.length], true); /* green */
    else if (code === 403) { if (menuOpen) closeMenu(); else openMenu(); }
    else return;
    e.preventDefault();
  }
  /* TV local time (the TV's own clock and time zone when available), re-armed
   * for the next minute boundary; render() also refreshes it, so a timer the
   * TV suspended can never leave a stale time on screen. */
  var clockTimer;
  function updateClock() {
    var h, m, now;
    clearTimeout(clockTimer);
    try { now = window.tizen.time.getCurrentDateTime(); h = now.getHours(); m = now.getMinutes(); }
    catch (ignore) { now = new Date(); h = now.getHours(); m = now.getMinutes(); }
    text('clock', (h < 10 ? '0' : '') + h + ':' + (m < 10 ? '0' : '') + m);
    clockTimer = setTimeout(updateClock, (60 - new Date().getSeconds()) * 1000 + 50);
  }

  window.onload = function () {
    try { developer = localStorage.getItem('airtizen.developer') === '1'; } catch (ignore) {}
    $('cover-art').onerror = function () { if (this.getAttribute('src') !== LOGO) this.src = LOGO; };
    $('sidebar').style.visibility = 'hidden';
    text('about-version', $('app-version').textContent);
    if (window.AirTizenEq) {
      window.AirTizenEq.init();
      window.AirTizenEq.onChange = function () {
        text('eq-badge', window.AirTizenEq.summary());
        visible($('eq-badge'), window.AirTizenEq.state().enabled);
      };
    }
    grain();
    /* Focus on a control near the edge scrolls the clipped shell and shifts the whole screen: it never scrolls. */
    $('shell').addEventListener('scroll', function () { this.scrollLeft = 0; this.scrollTop = 0; });
    setDeveloper(developer); updateClock();
    try { if ((localStorage.getItem('airtizen.lights') || '').charAt(0) === '1' || (localStorage.getItem('airtizen.wled') || '').charAt(0) === '1') loadLights(false); } catch (ignore6) {}
    if (window.AirTizenPhone) window.AirTizenPhone.start(function (state) {
      text('phone-toggle', 'Phone remote: ' + (state.on ? 'On' : 'Off'));
      $('phone-toggle').setAttribute('aria-pressed', state.on ? 'true' : 'false');
      text('proto-phone', 'Phone remote: ' + (state.on ? 'On' : 'Off'));
      $('proto-phone').setAttribute('aria-pressed', state.on ? 'true' : 'false');
      setClass($('phone-pair'), 'off', !state.url);
      text('phone-url', state.url ? state.base : state.on ? 'Starting…' : '');
      text('phone-ca', state.ca ? state.ca.replace(/^http:\/\//, '') : '');
      visible($('phone-trust'), !!state.ca);
      text('phone-code', state.code ? state.code.slice(0, 3) + ' ' + state.code.slice(3) : '');
      visible($('phone-login'), !!(state.url && state.code));
      text('phone-step', state.error || (state.url ? (state.lan ? 'Scan with the phone camera, or open this address:' : 'The network port for phones could not be opened.') :
        'Control AirTizen from an iPhone or Android phone on the same network: equalizer, output, lighting, receiver and settings.'));
      if (state.url && window.AirTizenQR) window.AirTizenQR.draw($('phone-qr'), state.url);
    });
    try { if (localStorage.getItem('airtizen.dlna') === '0') { dlnaOn = false; dlnaSend(); } } catch (ignore9) {}
    try {
      var mq = JSON.parse(localStorage.getItem('airtizen.mqtt') || 'null');
      if (mq) { $('mqtt-broker').value = mq.broker || ''; $('mqtt-topic').value = mq.topic || ''; $('mqtt-user').value = mq.user || ''; $('mqtt-pass').value = mq.pass || ''; if (mq.on) { mqttOn = true; mqttSend(); } }
    } catch (ignore10) {}
    try { var snap = /^([01])(?:,([\d.:]{7,21}))?$/.exec(localStorage.getItem('airtizen.snapcast') || ''); if (snap) { $('snapcast-host').value = snap[2] || ''; if (snap[1] === '1') { snapcastOn = true; snapcastSend(); } } } catch (ignore8) {}
    try { setFit(localStorage.getItem('airtizen.fit')); } catch (ignore5) { setFit('zoom'); }
    try { setMirrorDelay(Number(localStorage.getItem('airtizen.mirror-delay'))); setMirrorPlayer(localStorage.getItem('airtizen.mirror-player')); } catch (ignore10) { setMirrorDelay(0); setMirrorPlayer('direct'); }
    visible($('mirror-compatible'), !!(window.AirTizenVideo && window.AirTizenVideo.hasCompatible));
    try { var out = /^(ac3|dts)-([24]\.1)$/.exec(localStorage.getItem('airtizen.output') || ''); if (out) { codec = out[1]; channels = out[2]; } out = /^(\d{1,5}),(\d{2,3}),(ms|m|fine)(?:,(\d{1,5}),(\d{1,5}),([01]),([01])(?:,(-?\d{1,3}),(-?\d{1,3}),(-?\d{1,3})(?:,(12|24|48))?)?)?$/.exec(localStorage.getItem('airtizen.output-tuning') || ''); if (out) { rearDelay = Math.min(40000, Number(out[1])); setCrossover(Number(out[2])); delayUnit = out[3]; if (out[4]) { frontDelay = Math.min(20000, Number(out[4])); subDelay = Math.min(20000, Number(out[5])); rearInvert = out[6] === '1'; subInvert = out[7] === '1'; } if (out[8]) levels = { front: clampLevel(Number(out[8])), rear: clampLevel(Number(out[9])), sub: clampLevel(Number(out[10])) }; slope = out[11] || '24'; } } catch (ignore7) {}
    renderCodec();
    try { setStyle(localStorage.getItem('airtizen.style') || 'elegant'); setTheme(localStorage.getItem('airtizen.theme')); setMeter(localStorage.getItem('airtizen.meter') === '1'); } catch (ignore4) { setStyle('elegant'); setTheme('dark'); setMeter(false); }
    if (window.AirTizenViz) window.AirTizenViz.progress = function () { return progress.dur ? elapsedNow() / progress.dur : 0; };
    if (window.AirTizenLyrics) {
      var lyricClock = function () { return elapsedNow(); };
      lyricClock.ratio = function () { return progress.dur ? elapsedNow() / progress.dur : 0; };
      window.AirTizenLyrics.start(lyricClock, function (state) {
        setClass(document.body, 'lyrics-on', state === 'synced' || state === 'plain');
        text('lyrics-note', state === 'loading' ? 'Looking for lyrics…' : state === 'none' ? 'No lyrics found for this song' : '');
      });
    }
    document.addEventListener('keydown', burnWake, true);
    document.addEventListener('keydown', key, false);
    try { setBurn(localStorage.getItem('airtizen.burnin') === '1'); } catch (ignore7) { setBurn(false); }
    setInterval(burnTick, 60000);
    try { setTransition(localStorage.getItem('airtizen.transition')); } catch (ignore9) { setTransition('off'); }
    try { setUpdateCheck(localStorage.getItem('airtizen.updates') !== '0'); } catch (ignore8) { setUpdateCheck(true); }
    setInterval(checkUpdate, 12 * 3600 * 1000);
    /* Mouse/pointer remotes: hovering moves the same focus the arrow keys move,
     * so there is one highlight and keys continue from where the pointer was. */
    /* Only a real pointer movement may move focus: animations sliding
     * elements under a resting pointer fire mouseover (and sometimes a
     * synthetic mousemove at the same position), and must never steal the
     * remote's focus. */
    var lastX = -1, lastY = -1;
    document.addEventListener('mousemove', function (e) {
      if (e.clientX === lastX && e.clientY === lastY) return;
      lastX = e.clientX; lastY = e.clientY;
      var target = e.target, inPanel = null, inSidebar = false, node;
      while (target && target !== document.body && target.tagName !== 'BUTTON' && target.id !== 'eq-bands') target = target.parentNode;
      if (!target || target === document.body || target.disabled || target === document.activeElement) return;
      for (node = target; node && node !== document.body; node = node.parentNode) {
        if (node.id === 'sidebar') inSidebar = true;
        if (hasClass(node, 'panel')) inPanel = node;
      }
      if (inSidebar && menuOpen) zone = 'nav';
      else if (inPanel && inPanel.id === panel) zone = 'panel';
      else if (target.id !== 'menu-button' || menuOpen) return;
      target.focus();
    }, false);
    document.addEventListener('click', function (e) {
      var target = e.target;
      while (target && target !== document.body && target.tagName !== 'BUTTON') target = target.parentNode;
      if (e.target && e.target.id === 'scrim') { closeMenu(); return; }
      if (target && target.tagName === 'BUTTON') action(target.getAttribute('data-action'), target);
    }, false);
    try { window.tizen.tvinputdevice.registerKey('ColorF3Blue'); window.tizen.tvinputdevice.registerKey('ColorF0Red'); window.tizen.tvinputdevice.registerKey('ColorF1Green'); } catch (ignore2) {}
    var mediaKeys = ['MediaPlayPause', 'MediaPlay', 'MediaPause', 'MediaTrackNext', 'MediaTrackPrevious', 'MediaFastForward', 'MediaRewind'], m;
    for (m = 0; m < mediaKeys.length; m++) { try { window.tizen.tvinputdevice.registerKey(mediaKeys[m]); } catch (ignore3) {} }
    /* Status pushed by the receiver: render at once (volume, track, state). */
    if (window.AirTizenBridge) window.AirTizenBridge.onPush = function (res) { if (!busy) render(res); };
    $('receiver-name-input').addEventListener('input', function () { renameEdited = true; }, false);
    $('menu-button').focus(); refresh();
    if (window.AirTizenVideo) window.AirTizenVideo.start();
  };
  window.onunload = function () { clearTimeout(timer); clearTimeout(tickTimer); if (window.AirTizenVideo) window.AirTizenVideo.stop(); };
})();
