/* 32-band graphic EQ panel: state, presets, persistence and the native link.
 * ES5 only (Tizen 3.0). Rendering touches the DOM only for changed bands and
 * redraws the response curve at most once per animation frame. */
(function (global) {
  'use strict';
  var BANDS = 32, STEP = 5, LIMIT = 120, KEY = 'airtizen.eq', RATE = 44100;
  var PX_PER_DB = 11, MID = 150, BAND_W = 38, CURVE_W = 1216, CURVE_H = 300;
  var PRESETS = [
    ['Flat', []],
    ['Bass Boost', [[20, 6], [60, 6], [150, 3], [300, 0], [20000, 0]]],
    ['Warm', [[20, 3], [100, 3], [400, 1], [2000, 0], [8000, -2], [20000, -3]]],
    ['Vocal', [[20, -2], [150, -2], [400, 0], [1500, 3], [3500, 3], [8000, 0], [20000, -1]]],
    ['Bright', [[20, 0], [2000, 0], [6000, 3], [12000, 4], [20000, 4]]],
    ['Loudness', [[20, 7], [80, 5], [300, 0], [2000, -1], [6000, 2], [12000, 4], [20000, 3]]],
    ['Classical', [[20, 3], [80, 2], [300, 0], [2000, -1], [6000, 1], [12000, 3], [20000, 3]]],
    ['Electronic', [[20, 6], [60, 5], [200, 1], [800, -1], [2500, 1], [8000, 4], [20000, 4]]],
    ['Late Night', [[20, -4], [60, -2], [200, 0], [2000, 1], [6000, 0], [20000, -2]]]
  ];
  var state = { enabled: false, gains: [], preset: 'Flat', headroom: true, loudness: true, gapless: false, boost: 0, custom: null }; /* custom: the user's own curve, kept when a preset is chosen */
  var dragging = false, selected = 15, bandEls = [], ctx, drawPending = false, sendTimer, lastSent = '', inFlight = false, queued = false;
  var i;
  for (i = 0; i < BANDS; i++) state.gains.push(0);

  function $(id) { return document.getElementById(id); }
  function freq(band) { return 20 * Math.pow(1000, band / (BANDS - 1)); }
  function label(band) {
    var f = freq(band);
    if (f < 1000) return String(f < 100 ? Math.round(f) : Math.round(f / 5) * 5);
    f = f / 1000;
    return (f < 10 ? (Math.round(f * 10) / 10) : Math.round(f)) + 'k';
  }
  function db(tenths) { return (tenths > 0 ? '+' : '') + (tenths / 10).toFixed(1) + ' dB'; }
  function clamp(v) { v = Math.round(Number(v) || 0); return v > LIMIT ? LIMIT : v < -LIMIT ? -LIMIT : v; }
  /* Level match (the receiver keeps the EQ'd loudness equal to the input and
   * a limiter guards the peaks) replaces a fixed preamp; off sends none. */
  function preamp() { return 0; }
  function csv() { return [state.enabled ? 1 : 0, preamp()].concat(state.gains, [state.headroom ? 1 : 0, state.loudness ? (state.gapless ? 2 : 1) : 0, state.boost]).join(','); }

  function load() {
    var saved, k;
    try { saved = JSON.parse(global.localStorage.getItem(KEY) || 'null'); } catch (ignore) { saved = null; }
    if (!saved || !(saved.gains instanceof Array) || saved.gains.length !== BANDS) return;
    for (k = 0; k < BANDS; k++) state.gains[k] = clamp(saved.gains[k]);
    state.enabled = !!saved.enabled; state.headroom = saved.headroom !== false; state.loudness = saved.loudness !== false; state.gapless = !!saved.gapless;
    state.boost = saved.boost === 60 || saved.boost === 100 ? saved.boost : 0; /* off unless chosen: no boost into the limiter by default */
    state.preset = typeof saved.preset === 'string' ? saved.preset.slice(0, 24) : 'Custom';
    if (saved.custom instanceof Array && saved.custom.length === BANDS) { state.custom = []; for (k = 0; k < BANDS; k++) state.custom.push(clamp(saved.custom[k])); }
    else if (state.preset === 'Custom') state.custom = state.gains.slice();
  }
  function save() {
    try { global.localStorage.setItem(KEY, JSON.stringify(state)); } catch (ignore) {}
  }

  /* Native link: coalesce rapid key repeats; always deliver the latest state. */
  function send(force) {
    var value = csv();
    if (!global.AirTizenBridge || !global.AirTizenBridge.eq) return;
    if (!force && value === lastSent) return;
    if (inFlight) { queued = true; return; }
    inFlight = true;
    global.AirTizenBridge.eq(value, function (res) {
      inFlight = false;
      if (res && res.ok) lastSent = value; else lastSent = '';
      if (queued) { queued = false; send(false); }
    });
  }
  function schedule() { clearTimeout(sendTimer); sendTimer = setTimeout(function () { send(false); }, 120); }
  function changed() { if (state.preset === 'Custom') state.custom = state.gains.slice(); save(); schedule(); render(); }

  function presetGains(points) {
    var out = [], k, j, f, lf, a, b, t;
    for (k = 0; k < BANDS; k++) {
      f = freq(k); out.push(0);
      if (!points.length) continue;
      for (j = 0; j < points.length - 1 && points[j + 1][0] < f; j++) {}
      a = points[j]; b = points[Math.min(j + 1, points.length - 1)];
      if (a === b || f <= a[0]) { out[k] = a[1] * 10; continue; }
      lf = Math.log(f); t = (lf - Math.log(a[0])) / (Math.log(b[0]) - Math.log(a[0]));
      out[k] = Math.round((a[1] + (b[1] - a[1]) * Math.max(0, Math.min(1, t))) * 2) * 5;
    }
    return out;
  }

  /* Same filters and gain correction as the native EQ, for the curve. */
  function peak(fc, gain, q) {
    var A = Math.pow(10, gain / 40), w, al, cw, a0;
    fc = Math.min(fc, RATE * 0.45);
    w = 2 * Math.PI * fc / RATE; cw = Math.cos(w); al = Math.sin(w) / (2 * q); a0 = 1 + al / A;
    return [(1 + al * A) / a0, -2 * cw / a0, (1 - al * A) / a0, -2 * cw / a0, (1 - al / A) / a0];
  }
  function magnitude(c, f) {
    var w = 2 * Math.PI * f / RATE, c1 = Math.cos(w), s1 = Math.sin(w), c2 = Math.cos(2 * w), s2 = Math.sin(2 * w);
    var nr = c[0] + c[1] * c1 + c[2] * c2, ni = -(c[1] * s1 + c[2] * s2);
    var dr = 1 + c[3] * c1 + c[4] * c2, di = -(c[3] * s1 + c[4] * s2);
    return 10 * Math.log((nr * nr + ni * ni) / (dr * dr + di * di)) / Math.LN10;
  }
  var solvedKey = '', solvedList = [];
  function coefficients() {
    var oct = Math.log(1000) / Math.LN2 / (BANDS - 1), q = Math.sqrt(Math.pow(2, oct)) / (Math.pow(2, oct) - 1);
    var key = state.gains.join(','), g = [], centre = [], sum, k, j, pass, any = false, c;
    if (key === solvedKey) return solvedList;
    for (k = 0; k < BANDS; k++) { g.push(state.gains[k] / 10); centre.push(Math.min(freq(k), RATE * 0.45)); if (g[k]) any = true; }
    solvedList = [];
    for (pass = 0; any && pass < 8; pass++) {
      sum = [];
      for (j = 0; j < BANDS; j++) sum.push(0);
      for (k = 0; k < BANDS; k++) {
        if (!g[k]) continue;
        c = peak(freq(k), g[k], q);
        for (j = 0; j < BANDS; j++) sum[j] += magnitude(c, centre[j]);
      }
      for (k = 0; k < BANDS; k++) g[k] = Math.max(-24, Math.min(24, g[k] + state.gains[k] / 10 - sum[k]));
    }
    for (k = 0; any && k < BANDS; k++) if (Math.abs(g[k]) >= 0.005) solvedList.push(peak(freq(k), g[k], q));
    solvedKey = key;
    return solvedList;
  }
  function response(list, f) {
    var total = 0, k;
    for (k = 0; k < list.length; k++) total += magnitude(list[k], f);
    return total;
  }
  function y(dbValue) { var v = MID - dbValue * PX_PER_DB; return v < 2 ? 2 : v > CURVE_H - 2 ? CURVE_H - 2 : v; }
  function draw() {
    var list, x, f, gradient, points = [], k;
    drawPending = false;
    if (!ctx) return;
    ctx.clearRect(0, 0, CURVE_W, CURVE_H);
    ctx.strokeStyle = 'rgba(255,255,255,0.12)'; ctx.lineWidth = 1;
    for (k = -12; k <= 12; k += 6) { ctx.beginPath(); ctx.moveTo(0, y(k) + 0.5); ctx.lineTo(CURVE_W, y(k) + 0.5); ctx.stroke(); }
    list = coefficients();
    for (x = 0; x <= CURVE_W; x += 4) {
      f = 20 * Math.pow(1000, (x - BAND_W / 2) / (BAND_W * (BANDS - 1)));
      points.push(y(response(list, Math.max(10, Math.min(f, RATE * 0.49)))));
    }
    gradient = ctx.createLinearGradient(0, 0, 0, CURVE_H);
    gradient.addColorStop(0, 'rgba(156,196,255,0.38)'); gradient.addColorStop(1, 'rgba(185,147,255,0.04)');
    ctx.beginPath(); ctx.moveTo(0, MID);
    for (k = 0; k < points.length; k++) ctx.lineTo(k * 4, points[k]);
    ctx.lineTo(CURVE_W, MID); ctx.closePath(); ctx.fillStyle = gradient; ctx.fill();
    ctx.beginPath();
    for (k = 0; k < points.length; k++) { if (k) ctx.lineTo(k * 4, points[k]); else ctx.moveTo(0, points[0]); }
    ctx.strokeStyle = 'rgba(255,255,255,0.92)'; ctx.lineWidth = 3; ctx.stroke();
  }
  function requestDraw() {
    if (drawPending) return; drawPending = true;
    (global.requestAnimationFrame || function (cb) { return setTimeout(cb, 16); })(draw);
  }

  /* Transform-only band drawing: knob and fills glide on the compositor when a
   * preset or key repeat changes the value (no layout per frame). */
  function renderBand(k) {
    var el = bandEls[k], v = state.gains[k] / 10, scale = Math.min(1, Math.abs(v) / 12);
    if (!el) return;
    el.knob.style.webkitTransform = el.knob.style.transform = 'translateY(' + (MID - v * PX_PER_DB).toFixed(1) + 'px)';
    el.up.style.webkitTransform = el.up.style.transform = 'scaleY(' + (v > 0 ? scale : 0).toFixed(4) + ')';
    el.down.style.webkitTransform = el.down.style.transform = 'scaleY(' + (v < 0 ? scale : 0).toFixed(4) + ')';
    var cls = 'band' + (k === selected ? ' sel' : '');
    if (el.root.className !== cls) el.root.className = cls;
  }
  function render() {
    var k, panel = $('eq-panel');
    if (!panel) return;
    for (k = 0; k < BANDS; k++) renderBand(k);
    panel.className = panel.className.replace(/\s*\beq-off\b/g, '') + (state.enabled ? '' : ' eq-off');
    $('eq-toggle').textContent = 'EQ: ' + (state.enabled ? 'On' : 'Off');
    $('eq-toggle').setAttribute('aria-pressed', state.enabled ? 'true' : 'false');
    $('eq-preset').textContent = 'Preset: ' + state.preset;
    $('eq-headroom').textContent = 'Level match: ' + (state.headroom ? 'On' : 'Off');
    $('eq-loudness').textContent = 'Loudness: ' + (state.loudness ? 'Auto' : 'Off');
    $('eq-gapless').textContent = 'Gapless: ' + (state.gapless ? 'On' : 'Off');
    $('eq-gapless').setAttribute('aria-pressed', state.gapless ? 'true' : 'false');
    $('eq-boost').textContent = 'Volume boost: ' + (state.boost ? '+' + state.boost / 10 + ' dB' : 'Off');
    $('eq-band-label').textContent = label(selected) + (freq(selected) < 1000 ? ' Hz' : 'Hz');
    $('eq-band-value').textContent = db(state.gains[selected]);
    $('eq-preamp').textContent = state.headroom ? 'Output level matched · limiter −1 dBFS' : 'Limiter −1 dBFS';
    $('eq-bands').setAttribute('aria-valuenow', String(state.gains[selected] / 10));
    $('eq-bands').setAttribute('aria-valuetext', label(selected) + ' ' + db(state.gains[selected]));
    requestDraw();
    if (global.AirTizenEq.onChange) global.AirTizenEq.onChange();
  }
  function build() {
    var host = $('eq-bands'), canvas = $('eq-curve'), k, root, freqEl;
    if (!host || bandEls.length) return;
    for (k = 0; k < BANDS; k++) {
      root = document.createElement('div'); root.style.left = (k * BAND_W) + 'px';
      root.setAttribute('data-band', String(k));
      root.innerHTML = '<div class="track"></div><div class="fill up"></div><div class="fill down"></div><div class="knob"></div><div class="freq"></div>';
      freqEl = root.lastChild; freqEl.textContent = label(k);
      host.appendChild(root);
      bandEls.push({ root: root, up: root.childNodes[1], down: root.childNodes[2], knob: root.childNodes[3] });
    }
    /* Pointer (rare on these TVs): hover selects a band, press/drag sets its gain. */
    function pointer(e) {
      var box = host.getBoundingClientRect(), x = e.clientX - box.left, yPos = e.clientY - box.top;
      var band = Math.max(0, Math.min(BANDS - 1, Math.floor(x / BAND_W)));
      return { band: band, tenths: clamp(Math.round((MID - yPos) / PX_PER_DB * 2) * 5) };
    }
    function setFromPointer(e) {
      var at = pointer(e);
      selected = at.band;
      if (at.tenths !== state.gains[selected]) {
        state.gains[selected] = at.tenths; state.preset = 'Custom'; state.enabled = true; changed();
      } else render();
    }
    host.addEventListener('mousedown', function (e) { dragging = true; host.focus(); setFromPointer(e); e.preventDefault(); }, false);
    host.addEventListener('mousemove', function (e) {
      if (dragging) { setFromPointer(e); return; }
      var band = pointer(e).band;
      if (band !== selected) { selected = band; render(); }
    }, false);
    document.addEventListener('mouseup', function () { dragging = false; }, false);
    host.addEventListener('wheel', function (e) { selected = pointer(e).band; adjust(e.deltaY < 0 ? STEP : -STEP); e.preventDefault(); }, false);
    try { ctx = canvas.getContext('2d'); } catch (ignore) { ctx = null; }
  }
  function adjust(delta) {
    var v = clamp(state.gains[selected] + delta);
    if (v === state.gains[selected]) return;
    state.gains[selected] = v; state.preset = 'Custom';
    if (!state.enabled) state.enabled = true;
    changed();
  }

  global.AirTizenEq = {
    bands: BANDS,
    init: function () { load(); build(); render(); },
    state: function () { return state; },
    active: function () {
      var k; if (!state.enabled) return false;
      for (k = 0; k < BANDS; k++) if (state.gains[k]) return true;
      return false;
    },
    summary: function () { return state.enabled ? 'EQ · ' + state.preset : ''; },
    /* Remote keys while the band strip has focus. Returns true when consumed. */
    key: function (code) {
      if (code === 37) { if (selected === 0) return false; selected--; render(); return true; }
      if (code === 39) { if (selected < BANDS - 1) selected++; render(); return true; }
      if (code === 38) { adjust(STEP); return true; }
      if (code === 40) { adjust(-STEP); return true; }
      if (code === 13) { adjust(-state.gains[selected]); return true; } /* OK: band back to 0 dB */
      return false;
    },
    toggle: function () { state.enabled = !state.enabled; changed(); },
    /* One band from the phone remote, in tenths of a dB (0.5 dB steps). */
    setBand: function (band, tenths) {
      if (!(band >= 0 && band < BANDS)) return;
      selected = band; tenths = clamp(Math.round(tenths / STEP) * STEP);
      if (tenths === state.gains[band] && state.enabled) { render(); return; }
      state.gains[band] = tenths; state.preset = 'Custom'; state.enabled = true; changed();
    },
    /* Flat, the presets, then the user's own curve (if any) again. */
    nextPreset: function () {
      var index = 0, k, count = PRESETS.length + (state.custom ? 1 : 0);
      for (k = 0; k < PRESETS.length; k++) if (PRESETS[k][0] === state.preset) index = k + 1;
      if (state.preset === 'Custom') index = PRESETS.length + 1;
      index = index % count;
      if (index === PRESETS.length) { state.preset = 'Custom'; state.gains = state.custom.slice(); state.enabled = true; }
      else { state.preset = PRESETS[index][0]; state.gains = presetGains(PRESETS[index][1]); state.enabled = index !== 0 || state.enabled; }
      changed();
    },
    toggleHeadroom: function () { state.headroom = !state.headroom; changed(); },
    toggleGapless: function () { state.gapless = !state.gapless; changed(); },
    toggleLoudness: function () { state.loudness = !state.loudness; changed(); },
    nextBoost: function () { state.boost = state.boost === 0 ? 60 : state.boost === 60 ? 100 : 0; changed(); },
    reset: function () { var k; for (k = 0; k < BANDS; k++) state.gains[k] = 0; state.preset = 'Flat'; changed(); },
    /* Receiver (re)started: native state may be fresh, so always resend. */
    resend: function () { lastSent = ''; send(true); },
    csv: csv,
    onChange: null
  };
})(window);
