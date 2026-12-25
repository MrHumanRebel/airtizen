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
  /* Parametric: the user's own points, [type, Hz, gain tenths, Q hundredths], 32 at most. */
  var GRID = [20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000];
  var TYPES = ['Peak', 'Low shelf', 'High shelf', 'Low pass', 'High pass'], POINTS = 32, point = 0, coarse = true;
  var state = { enabled: false, gains: [], preset: 'Flat', headroom: true, loudness: true, boost: 0, custom: null, mode: 'graphic', points: [] }; /* custom: the user's own curve, kept when a preset is chosen */
  var beforeImport = '', dragging = false, selected = 15, bandEls = [], ctx, drawPending = false, sendTimer, lastSent = '', inFlight = false, queued = false;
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
  function parametric() { return state.mode === 'parametric'; }
  function peqCsv() {
    var out = [parametric() ? 1 : 0, state.points.length], k;
    for (k = 0; k < state.points.length; k++) out = out.concat(state.points[k]);
    return out.join(',');
  }
  function validPoint(p) {
    return p instanceof Array && p.length === 4 && p[0] >= 0 && p[0] <= 4 && p[1] >= 10 && p[1] <= 22000 && p[2] >= -240 && p[2] <= 120 && p[3] >= 10 && p[3] <= 2000 &&
      p[0] % 1 === 0 && p[1] % 1 === 0 && p[2] % 1 === 0 && p[3] % 1 === 0;
  }
  function csv() { return [state.enabled ? 1 : 0, preamp()].concat(state.gains, [state.headroom ? 1 : 0, state.loudness ? 1 : 0, state.boost]).join(','); }

  function load() {
    var saved, k;
    try { saved = JSON.parse(global.localStorage.getItem(KEY) || 'null'); } catch (ignore) { saved = null; }
    if (!saved || !(saved.gains instanceof Array) || saved.gains.length !== BANDS) return;
    for (k = 0; k < BANDS; k++) state.gains[k] = clamp(saved.gains[k]);
    state.enabled = !!saved.enabled; state.headroom = saved.headroom !== false; state.loudness = saved.loudness !== false;
    state.boost = saved.boost === 60 || saved.boost === 100 ? saved.boost : 0; /* off unless chosen: no boost into the limiter by default */
    state.preset = typeof saved.preset === 'string' ? saved.preset.slice(0, 24) : 'Custom';
    if (saved.custom instanceof Array && saved.custom.length === BANDS) { state.custom = []; for (k = 0; k < BANDS; k++) state.custom.push(clamp(saved.custom[k])); }
    else if (state.preset === 'Custom') state.custom = state.gains.slice();
    state.mode = saved.mode === 'parametric' ? 'parametric' : 'graphic';
    state.points = [];
    if (saved.points instanceof Array) for (k = 0; k < saved.points.length && state.points.length < POINTS; k++) if (validPoint(saved.points[k])) state.points.push(saved.points[k].slice());
  }
  function save() {
    try { global.localStorage.setItem(KEY, JSON.stringify(state)); } catch (ignore) {}
  }

  /* Native link: coalesce rapid key repeats; always deliver the latest state. */
  function send(force) {
    var graphic = csv(), points = peqCsv(), value = graphic + '|' + points, bridge = global.AirTizenBridge;
    if (!bridge || !bridge.eq) return;
    if (!force && value === lastSent) return;
    if (inFlight) { queued = true; return; }
    inFlight = true;
    /* The points first: switching modes never plays the other curve for a moment. */
    (bridge.peq ? function (next) { bridge.peq(points, next); } : function (next) { next({ ok: true }); })(function (first) {
      bridge.eq(graphic, function (res) {
        inFlight = false;
        if (res && res.ok && first && first.ok) lastSent = value; else lastSent = '';
        if (queued) { queued = false; send(false); }
      });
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
  /* RBJ cookbook, as the receiver designs the parametric filters. */
  function design(type, fc, gain, q) {
    var A = Math.pow(10, gain / 40), w, cw, al, sa, b0, b1, b2, a0, a1, a2;
    fc = Math.min(fc, RATE * 0.45);
    w = 2 * Math.PI * fc / RATE; cw = Math.cos(w); al = Math.sin(w) / (2 * q); sa = 2 * Math.sqrt(A) * al;
    if (type === 1) { b0 = A * ((A + 1) - (A - 1) * cw + sa); b1 = 2 * A * ((A - 1) - (A + 1) * cw); b2 = A * ((A + 1) - (A - 1) * cw - sa); a0 = (A + 1) + (A - 1) * cw + sa; a1 = -2 * ((A - 1) + (A + 1) * cw); a2 = (A + 1) + (A - 1) * cw - sa; }
    else if (type === 2) { b0 = A * ((A + 1) + (A - 1) * cw + sa); b1 = -2 * A * ((A - 1) + (A + 1) * cw); b2 = A * ((A + 1) + (A - 1) * cw - sa); a0 = (A + 1) - (A - 1) * cw + sa; a1 = 2 * ((A - 1) - (A + 1) * cw); a2 = (A + 1) - (A - 1) * cw - sa; }
    else if (type === 3) { b0 = (1 - cw) / 2; b1 = 1 - cw; b2 = b0; a0 = 1 + al; a1 = -2 * cw; a2 = 1 - al; }
    else if (type === 4) { b0 = (1 + cw) / 2; b1 = -(1 + cw); b2 = b0; a0 = 1 + al; a1 = -2 * cw; a2 = 1 - al; }
    else { b0 = 1 + al * A; b1 = -2 * cw; b2 = 1 - al * A; a0 = 1 + al / A; a1 = -2 * cw; a2 = 1 - al / A; }
    return [b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0];
  }
  function flat(p) { return p[0] <= 2 && !p[2]; }
  function peqList() {
    var out = [], k;
    for (k = 0; k < state.points.length; k++) if (!flat(state.points[k])) out.push(design(state.points[k][0], state.points[k][1], state.points[k][2] / 10, state.points[k][3] / 100));
    return out;
  }
  function xOf(f) { return BAND_W / 2 + Math.log(f / 20) / Math.log(1000) * BAND_W * (BANDS - 1); }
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
    var list, x, f, gradient, points = [], k, ink = /(^| )light( |$)/.test(document.body.className) ? '29,29,31,' : '255,255,255,';
    drawPending = false;
    if (!ctx) return;
    ctx.clearRect(0, 0, CURVE_W, CURVE_H);
    for (k = -12; k <= 12; k += 6) { ctx.fillStyle = 'rgba(' + ink + (k ? '0.07)' : '0.22)'); ctx.fillRect(0, y(k), CURVE_W, 1); }
    if (parametric()) {
      ctx.font = '13px Helvetica, Arial, sans-serif'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
      for (k = 0; k < GRID.length; k++) {
        x = Math.round(xOf(GRID[k])); ctx.fillStyle = 'rgba(' + ink + '0.07)'; ctx.fillRect(x, 18, 1, 258);
        ctx.fillStyle = 'rgba(' + ink + '0.5)'; ctx.fillText(GRID[k] < 1000 ? GRID[k] : GRID[k] / 1000 + 'k', x, 290);
      }
    }
    list = parametric() ? peqList() : coefficients();
    for (x = 0; x <= CURVE_W; x += 4) {
      f = 20 * Math.pow(1000, (x - BAND_W / 2) / (BAND_W * (BANDS - 1)));
      points.push(y(response(list, Math.max(10, Math.min(f, RATE * 0.49)))));
    }
    gradient = ctx.createLinearGradient(0, 0, 0, CURVE_H);
    gradient.addColorStop(0, 'rgba(' + ink + '0.34)'); gradient.addColorStop(0.5, 'rgba(' + ink + '0.04)'); gradient.addColorStop(1, 'rgba(' + ink + '0.34)');
    ctx.beginPath(); ctx.moveTo(0, MID);
    for (k = 0; k < points.length; k++) ctx.lineTo(k * 4, points[k]);
    ctx.lineTo(CURVE_W, MID); ctx.closePath(); ctx.fillStyle = gradient; ctx.fill();
    ctx.beginPath();
    for (k = 0; k < points.length; k++) { if (k) ctx.lineTo(k * 4, points[k]); else ctx.moveTo(0, points[0]); }
    ctx.strokeStyle = 'rgba(' + ink + '0.92)'; ctx.lineWidth = 2.5; ctx.stroke();
    if (!parametric()) return;
    /* The points on the curve, numbered; the chosen one solid. */
    ctx.font = '600 15px sans-serif'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
    for (k = 0; k < state.points.length; k++) {
      x = Math.max(12, Math.min(CURVE_W - 12, xOf(state.points[k][1])));
      f = y(response(list, Math.min(state.points[k][1], RATE * 0.45)));
      ctx.beginPath(); ctx.arc(x, f, k === point ? 15 : 12, 0, 2 * Math.PI);
      ctx.fillStyle = k === point ? '#fff' : 'rgba(30,30,34,0.92)'; ctx.fill();
      ctx.lineWidth = 2; ctx.strokeStyle = 'rgba(' + ink + '0.9)'; ctx.stroke();
      ctx.fillStyle = k === point ? '#111' : '#fff'; ctx.fillText(String(k + 1), x, f + 1);
    }
  }
  function hzText(f) { return f < 1000 ? f + ' Hz' : (f / 1000).toFixed(f < 10000 ? 2 : 1) + ' kHz'; }
  function qText(q) { return 'Q: ' + (q / 100).toFixed(2); }
  function renderPeq() {
    var p = state.points[point], none = !p, pass = p && p[0] >= 3, n = state.points.length;
    function set(id, label, off) { var el = $(id); el.textContent = label; el.disabled = !!off; }
    set('peq-point-value', n ? 'Point: ' + (point + 1) + ' of ' + n : 'Point: none', !n);
    $('peq-point-down').disabled = point <= 0; $('peq-point-up').disabled = point >= n - 1;
    set('peq-type', 'Type: ' + (p ? TYPES[p[0]] : 'Peak'), none);
    $('peq-add').disabled = n >= POINTS; $('peq-remove').disabled = none;
    set('peq-freq-value', 'Frequency: ' + (p ? hzText(p[1]) : '—'), none);
    $('peq-freq-down').disabled = none || p[1] <= 10; $('peq-freq-up').disabled = none || p[1] >= 22000;
    set('peq-gain-value', 'Gain: ' + (p && !pass ? db(p[2]) : '—'), none || pass);
    $('peq-gain-down').disabled = none || pass || p[2] <= -240; $('peq-gain-up').disabled = none || pass || p[2] >= 120;
    set('peq-q-value', p ? qText(p[3]) : '—', none);
    $('peq-q-down').disabled = none || p[3] <= 10; $('peq-q-up').disabled = none || p[3] >= 2000;
  }
  /* A new point where the curve has most room: in the widest gap (by octaves). */
  function freeFrequency() {
    var f = [20], k, best = 0, at = 1000;
    for (k = 0; k < state.points.length; k++) f.push(state.points[k][1]);
    f.push(20000); f.sort(function (a, b) { return a - b; });
    if (state.points.length) for (k = 0; k + 1 < f.length; k++) if (Math.log(f[k + 1] / f[k]) > best) { best = Math.log(f[k + 1] / f[k]); at = Math.round(Math.sqrt(f[k] * f[k + 1])); }
    return Math.max(10, Math.min(22000, at));
  }
  function peqChanged() { state.enabled = true; save(); schedule(); render(); }
  function peqAction(name) {
    var p = state.points[point], next, k;
    if (name === 'peq-add') {
      if (state.points.length >= POINTS) return;
      next = [0, freeFrequency(), 0, 141];
      for (k = 0; k < state.points.length && state.points[k][1] < next[1]; k++) {}
      state.points.splice(k, 0, next); point = k; peqChanged(); return;
    }
    if (name === 'peq-point-down' || name === 'peq-point-up') { point = Math.max(0, Math.min(state.points.length - 1, point + (name === 'peq-point-up' ? 1 : -1))); render(); return; }
    if (name === 'peq-step') { coarse = !coarse; render(); return; }
    if (!p) return;
    if (name === 'peq-remove') { state.points.splice(point, 1); point = Math.max(0, Math.min(point, state.points.length - 1)); }
    else if (name === 'peq-type') { p[0] = (p[0] + 1) % TYPES.length; p[3] = p[0] === 0 ? 141 : 71; }
    else if (name === 'peq-freq-down' || name === 'peq-freq-up') {
      next = Math.round(p[1] * Math.pow(2, (name === 'peq-freq-up' ? 1 : -1) / (coarse ? 3 : 24)));
      if (next === p[1]) next += name === 'peq-freq-up' ? 1 : -1;
      p[1] = Math.max(10, Math.min(22000, next));
    }
    else if (name === 'peq-gain-down' || name === 'peq-gain-up') p[2] = Math.max(-240, Math.min(120, p[2] + (name === 'peq-gain-up' ? STEP : -STEP)));
    else if (name === 'peq-gain-zero') p[2] = 0;
    else if (name === 'peq-q-down' || name === 'peq-q-up') {
      next = Math.round(p[3] * Math.pow(2, (name === 'peq-q-up' ? 1 : -1) / 6));
      if (next === p[3]) next += name === 'peq-q-up' ? 1 : -1;
      p[3] = Math.max(10, Math.min(2000, next));
    }
    else if (name === 'peq-q-reset') p[3] = p[0] === 0 ? 141 : 71;
    else return;
    peqChanged();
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
    $('eq-mode').textContent = 'Mode: ' + (parametric() ? 'Parametric' : 'Graphic');
    $('eq-preset').disabled = parametric();
    panel.className = panel.className.replace(/\s*\bpeq\b/g, '') + (parametric() ? ' peq' : '');
    $('eq-bands').className = parametric() ? 'hidden' : '';
    $('peq-editor').className = parametric() ? '' : 'hidden';
    $('eq-sub').textContent = parametric() ? 'Parametric EQ · up to 32 points · 64-bit processing · bit-perfect with EQ and Loudness off' : '32-band graphic EQ · 64-bit processing · bit-perfect with EQ and Loudness off';
    $('eq-help').textContent = parametric() ? 'OK on a value: frequency step · gain to 0 dB · Q to default' : '◀ ▶ band · ▲ ▼ gain · OK resets band · Back to exit';
    renderPeq();
    $('eq-toggle').setAttribute('aria-pressed', state.enabled ? 'true' : 'false');
    $('eq-preset').textContent = 'Preset: ' + (parametric() ? '—' : state.preset);
    $('eq-headroom').textContent = 'Level match: ' + (state.headroom ? 'On' : 'Off');
    $('eq-loudness').textContent = 'Loudness: ' + (state.loudness ? 'Auto' : 'Off');
    $('eq-boost').textContent = 'Volume boost: ' + (state.boost ? '+' + state.boost / 10 + ' dB' : 'Off');
    if (parametric()) {
      $('eq-band-label').textContent = state.points[point] ? 'Point ' + (point + 1) + ' · ' + TYPES[state.points[point][0]] : 'No points';
      $('eq-band-value').textContent = state.points[point] ? hzText(state.points[point][1]) + ' · step ' + (coarse ? '1/3' : '1/24') + ' oct' : 'Add a point';
    } else {
      $('eq-band-label').textContent = label(selected) + (freq(selected) < 1000 ? ' Hz' : 'Hz');
      $('eq-band-value').textContent = db(state.gains[selected]);
    }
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
      if (parametric()) { for (k = 0; k < state.points.length; k++) if (!flat(state.points[k])) return true; return false; }
      for (k = 0; k < BANDS; k++) if (state.gains[k]) return true;
      return false;
    },
    summary: function () { return state.enabled ? 'EQ · ' + (parametric() ? 'Parametric · ' + state.points.length + (state.points.length === 1 ? ' point' : ' points') : state.preset) : ''; },
    toggleMode: function () { state.mode = parametric() ? 'graphic' : 'parametric'; point = Math.min(point, Math.max(0, state.points.length - 1)); changed(); },
    peq: peqAction,
    peqCsv: peqCsv,
    /* A whole parametric EQ from the phone (an AutoEq or REW file). Level match
     * and its limiter stand in for the file's preamp, so they go on with it. */
    importPoints: function (points) {
      var k;
      if (!(points instanceof Array) || !points.length || points.length > POINTS) return false;
      for (k = 0; k < points.length; k++) if (!validPoint(points[k])) return false;
      beforeImport = JSON.stringify({ enabled: state.enabled, mode: state.mode, headroom: state.headroom, points: state.points });
      state.points = points; state.mode = 'parametric'; state.headroom = true; point = 0; peqChanged();
      return true;
    },
    undoImport: function () {
      var old = beforeImport && JSON.parse(beforeImport);
      if (!old) return false;
      state.enabled = old.enabled; state.mode = old.mode; state.headroom = old.headroom; state.points = old.points; beforeImport = ''; point = 0; changed();
      return true;
    },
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
    toggleLoudness: function () { state.loudness = !state.loudness; changed(); },
    nextBoost: function () { state.boost = state.boost === 0 ? 60 : state.boost === 60 ? 100 : 0; changed(); },
    reset: function () {
      var k;
      if (parametric()) { state.points = []; point = 0; changed(); return; } /* Reset clears the mode shown */
      for (k = 0; k < BANDS; k++) state.gains[k] = 0; state.preset = 'Flat'; changed();
    },
    /* Receiver (re)started: native state may be fresh, so always resend. */
    resend: function () { lastSent = ''; send(true); },
    csv: csv,
    redraw: requestDraw, /* the curve takes the theme's ink */
    onChange: null
  };
})(window);
