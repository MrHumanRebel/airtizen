/* Now Playing visualizers. The receiver sends 32 band levels ~20 times a
 * second only while one is on screen; one canvas is drawn at 30 fps, and
 * nothing runs when it is hidden, silent or under the menu. ES5 only. */
(function (global) {
  'use strict';
  var BANDS = 32, target = [], level = [], soft = [], slow = [], i;
  var meter = false, meterDb = [-99, -99], meterHold = -99, meterAt = 0, meterText = '';
  var style = 'elegant', wanted = false, sent = null, sentAt = 0, heardAt = 0, raf = 0, idle = 0, odd = false;
  var colors = ['hsl(0,0%,94%)', 'hsl(0,0%,64%)'], angle = 0, spinAt = 0;
  var RANGE = 18, top = 24, peak = [], loud = 0, ref = 46;
  for (i = 0; i < BANDS; i++) target[i] = level[i] = soft[i] = slow[i] = peak[i] = 0;

  var rafImpl = global.requestAnimationFrame || global.webkitRequestAnimationFrame || function (f) { return setTimeout(f, 33); };
  function nextFrame(f) { return rafImpl.call(global, f); }
  function canvas() { return document.getElementById(style === 'vinyl' ? 'viz-ring' : 'viz'); }
  function module(message) {
    var m = document.querySelector('#receiver-module embed');
    if (m && typeof m.postMessage === 'function') m.postMessage(message);
  }
  /* Band value at t in [0,1], linearly between bands. */
  function sample(list, t) {
    var x = Math.max(0, Math.min(1, t)) * (BANDS - 1), k = Math.floor(x), f = x - k;
    return k >= BANDS - 1 ? list[BANDS - 1] : list[k] * (1 - f) + list[k + 1] * f;
  }
  /* Fast attack, soft release: 20 Hz input looks continuous at 30 fps. */
  function settle() {
    var k, any = 0;
    for (k = 0; k < BANDS; k++) {
      level[k] += (target[k] - level[k]) * (target[k] > level[k] ? 0.6 : 0.2);
      soft[k] += (level[k] - soft[k]) * 0.35;
      slow[k] += (level[k] - slow[k]) * 0.12;
      if (level[k] > 0.004 || slow[k] > 0.004) any = 1;
    }
    return any;
  }

  function bars(ctx, w, h, played) {
    /* 48 bars: fewer paths for the TV's canvas, still a live spectrum. */
    var n = 48, bw = 7, pitch = (w - bw) / (n - 1), pass, k, x, v, bh;
    for (pass = 0; pass < 2; pass++) {
      ctx.beginPath();
      for (k = 0; k < n; k++) {
        x = Math.round(k * pitch);
        if ((x < played) !== (pass === 0)) continue;
        /* Uneven neighbours read as a live spectrum instead of a smooth hill. */
        v = sample(level, k / (n - 1)) * (0.72 + 0.28 * Math.abs(Math.sin(k * 2.3)));
        bh = Math.max(3, Math.round(v * h));
        ctx.rect(x, (h - bh) >> 1, bw, bh);
      }
      ctx.fillStyle = '#fff'; ctx.globalAlpha = pass === 0 ? 1 : 0.28; ctx.fill();
    }
    ctx.globalAlpha = 1;
  }
  function fade(color, alpha) { return color.replace('hsl(', 'hsla(').replace(')', ',' + alpha + ')'); }
  function hill(ctx, w, h, list, shift, color) {
    var n = 24, k, x, y, t, px = 0, py = h, g = ctx.createLinearGradient(0, 0, 0, h);
    g.addColorStop(0, color); g.addColorStop(1, fade(color, 0.2));
    ctx.beginPath(); ctx.moveTo(0, h);
    for (k = 0; k <= n; k++) {
      /* Neighbouring bands averaged: one rounded hill, no spikes. */
      t = k / n * 0.94 + shift;
      x = w * k / n; y = h - 2 - (sample(list, t - 0.04) + 2 * sample(list, t) + sample(list, t + 0.04)) / 4 * (h - 4);
      ctx.quadraticCurveTo(px, py, (px + x) / 2, (py + y) / 2);
      px = x; py = y;
    }
    ctx.lineTo(w, h); ctx.closePath();
    ctx.fillStyle = g; ctx.fill();
  }
  function dual(ctx, w, h, played) {
    ctx.globalAlpha = 0.8; hill(ctx, w, h - 2, slow, 0.06, colors[1]);
    ctx.globalAlpha = 0.8; hill(ctx, w, h - 2, soft, 0, colors[0]);
    ctx.globalAlpha = 1; ctx.fillStyle = colors[1]; ctx.fillRect(0, h - 2, played, 2);
    ctx.globalAlpha = 0.25; ctx.fillStyle = '#fff'; ctx.fillRect(played, h - 2, w - played, 2);
    ctx.globalAlpha = 1;
  }
  /* Radial bars around the record, mirrored left and right, bass on top. */
  function ring(ctx, w, h) {
    var n = 36, u = w / 960, cx = w / 2, cy = h / 2, r0 = 344 * u, k, a, v, r1, s, c;
    ctx.beginPath();
    for (k = 0; k < n; k++) {
      a = (k + 0.5) / n * Math.PI; v = sample(level, k / (n - 1));
      r1 = r0 + (4 + v * 64) * u; s = Math.sin(a); c = -Math.cos(a);
      ctx.moveTo(cx + s * r0, cy + c * r0); ctx.lineTo(cx + s * r1, cy + c * r1);
      ctx.moveTo(cx - s * r0, cy + c * r0); ctx.lineTo(cx - s * r1, cy + c * r1);
    }
    ctx.lineWidth = 9 * u; ctx.lineCap = 'round'; ctx.strokeStyle = '#ffffff'; ctx.stroke();
  }
  /* The record label turns 60 degrees a second while music plays. */
  function spin() {
    var now = Date.now(), label = document.getElementById('vinyl-label'), turning = (' ' + document.getElementById('now').className + ' ').indexOf(' playing ') !== -1;
    if (turning && spinAt) angle = (angle + Math.min(now - spinAt, 100) * 0.06) % 360;
    spinAt = turning ? now : 0;
    label.style.webkitTransform = label.style.transform = 'rotate(' + angle.toFixed(1) + 'deg)';
    return turning;
  }
  function draw() {
    var el = canvas(), ctx, w, h, played;
    if (!el) return;
    /* Dual and the vinyl ring draw at half size; the compositor's bilinear
     * scale-up softens their edges (the TV canvas does not antialias paths)
     * and the ring uploads a quarter of the pixels (0.9 instead of 3.7 MB a frame). */
    w = style === 'dual' ? 410 : style === 'vinyl' ? 480 : 820;
    if (el.width !== w) { el.width = w; el.height = style === 'dual' ? 36 : style === 'vinyl' ? 480 : 72; }
    ctx = el.getContext('2d'); h = el.height;
    ctx.clearRect(0, 0, w, h);
    played = Math.round(Math.max(0, Math.min(1, api.progress())) * w);
    if (style === 'bars') bars(ctx, w, h, played);
    else if (style === 'dual') dual(ctx, w, h, played);
    else if (style === 'vinyl') ring(ctx, w, h);
  }
  function frame() {
    raf = 0;
    if (!wanted || style === 'elegant') return;
    odd = !odd;
    if (odd) { raf = nextFrame(frame); return; } /* 30 fps on a 60 Hz panel */
    var moving = settle();
    draw();
    if (style === 'vinyl' && spin()) moving = true;
    /* Silent or paused: redraw twice a second so the progress still advances. */
    if (moving) raf = nextFrame(frame); else idle = setTimeout(function () { idle = 0; kick(); }, 500);
  }
  function kick() { if (!raf && !idle && wanted && style !== 'elegant') raf = nextFrame(frame); }

  /* "|left,right,rms" after the bands: tenths of dBFS of the output (after EQ
   * and volume) over the last 50 ms; none while silent. Bars fall 20 dB/s
   * (PPM-like), the number holds its peak for 1 s. Full scale turns red. */
  function meterShow(tail) {
    var parts = tail ? tail.split(',') : [], k, el, db, now = Date.now(), peak = -99, txt;
    for (k = 0; k < 2; k++) {
      db = parts.length === 3 ? Math.max(-99, Number(parts[k]) / 10) : -99;
      meterDb[k] = parts.length === 3 ? Math.max(db, meterDb[k] - 1) : -99;
      if (meterDb[k] > peak) peak = meterDb[k];
      el = document.getElementById(k ? 'out-meter-r' : 'out-meter-l');
      if (el) { el.style.webkitTransform = el.style.transform = 'scaleX(' + Math.max(0, 1 + meterDb[k] / 60).toFixed(3) + ')'; el.className = db >= -0.1 ? 'clip' : ''; }
    }
    if (peak >= meterHold || now - meterAt > 1000) { meterHold = peak; meterAt = now; }
    txt = meterHold <= -60 ? '–' : meterHold.toFixed(1) + ' dBFS';
    if (txt !== meterText) { meterText = txt; el = document.getElementById('out-meter-db'); if (el) { el.textContent = txt; el.className = meterHold >= -0.1 ? 'clip' : ''; } }
  }
  var api = {
    progress: function () { return 0; },
    /* One line from the receiver: '0'+level (0..63) per band. */
    levels: function (line) {
      var k, raw = [], loudest = 0, v, gain;
      heardAt = Date.now();
      if (meter) meterShow(line.split('|')[1]);
      for (k = 0; k < BANDS; k++) { raw[k] = Math.max(0, Math.min(63, line.charCodeAt(k) - 48)) || 0; if (raw[k] > loudest) loudest = raw[k]; }
      /* Levels are ~1 dB steps. Each band shows the top 18 dB below its own
       * slowly falling peak (3 dB/s), so bass, mids and highs all swing the
       * full height; a band more than 30 dB under the loudest one stays
       * calm instead of amplifying noise. */
      top = Math.max(loudest, top - 0.15, 24);
      /* Loudness scales the whole picture: a quiet intro stays small next to
       * the chorus. The input is before volume, so levels are absolute dBFS;
       * the reference is the loudest recent passage (falls 0.6 dB/s). */
      loud += (loudest - loud) * (loudest > loud ? 0.5 : 0.1);
      ref = Math.max(loud, ref - 0.03, 46);
      gain = Math.max(0.12, Math.min(1, 1 - (ref - loud) / 20));
      for (k = 0; k < BANDS; k++) {
        peak[k] = Math.max(raw[k], peak[k] - 0.15, top - 30);
        v = Math.max(0, Math.min(1, (raw[k] - peak[k] + RANGE) / RANGE)); target[k] = v * Math.sqrt(v) * gain;
      }
      if (idle) { clearTimeout(idle); idle = 0; }
      kick();
    },
    setStyle: function (name) { style = name; draw(); kick(); },
    setMeter: function (on) { meter = !!on; if (!meter) meterShow(''); },
    setColors: function (a, b) { colors = [a, b]; if (wanted) draw(); },
    /* On while a visualizer is on screen; the module may load later, so a
     * silent "on" is repeated every few seconds. */
    show: function (on) {
      var now = Date.now();
      on = !!on && (style !== 'elegant' || meter);
      if (on !== sent || (on && now - heardAt > 3000 && now - sentAt > 3000)) { module(on ? 'airtizen-levels-on' : 'airtizen-levels-off'); sent = on; sentAt = now; }
      if (on === wanted) return;
      wanted = on;
      if (on) { draw(); kick(); }
    }
  };
  global.AirTizenViz = api;
})(window);
