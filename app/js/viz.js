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
  /* Analog VU: needle position and speed per channel, the RMS it follows. */
  var vuPos = [0, 0], vuSpeed = [0, 0], vuDb = [-99, -99], vuPeak = [0, 0], vuFace = null, vuGlass = null, vuAt = 0;
  var vuHold = [-99, -99], vuHoldAt = [0, 0], vuRms = [-99, -99];
  for (i = 0; i < BANDS; i++) target[i] = level[i] = soft[i] = slow[i] = peak[i] = 0;

  var rafImpl = global.requestAnimationFrame || global.webkitRequestAnimationFrame || function (f) { return setTimeout(f, 33); };
  function nextFrame(f) { return rafImpl.call(global, f); }
  function canvas() { return document.getElementById(style === 'vinyl' ? 'viz-ring' : style === 'vu' ? 'viz-amp' : 'viz'); }
  /* Analog VU on an amplifier front. Scale in dB re 0 VU, 0 VU = -14 dBFS RMS
   * with the AES-17 sine convention (+3 dB: a full-scale sine reads 0 dBFS), so
   * a streaming master near -14 LUFS swings around 0. */
  var VU_REF = -14 - 3, VU_ARC = 0.87; /* half the arc, radians */
  var VU_MARKS = [[-40, 0], [-28, 0.12], [-20, 0.25], [-16, 0.37], [-12, 0.5], [-8, 0.63], [-4, 0.765], [0, 0.885], [4, 1]];
  function vuDeflection(db) {
    var k, a, b;
    if (db <= -40) return Math.max(-0.035, (db + 40) / 400); /* rests just below -40 */
    for (k = 1; k < VU_MARKS.length; k++) {
      a = VU_MARKS[k - 1]; b = VU_MARKS[k];
      if (db <= b[0]) return a[1] + (b[1] - a[1]) * (db - a[0]) / (b[0] - a[0]);
    }
    return Math.min(1.06, 1 + (db - 4) / 60);
  }
  /* Faceplate 760x330: two meter windows 330x210. */
  /* Amplifier 760x400: top face 0-34 with the cover slot, front 34-372, feet. */
  var VU_W = 330, VU_H = 200, VU_X = [40, 390], VU_Y = 64, VU_TOP = 34, VU_FRONT = 372;
  function vuMeter(k) { var x0 = VU_X[k]; return { x0: x0, y0: VU_Y, cx: x0 + VU_W / 2, cy: VU_Y + VU_H + 28, r: 162 }; }
  function vuAngle(pos) { return -Math.PI / 2 - VU_ARC + 2 * VU_ARC * pos; }
  function rounded(ctx, x, y, w, h, r) {
    ctx.beginPath(); ctx.moveTo(x + r, y); ctx.lineTo(x + w - r, y); ctx.quadraticCurveTo(x + w, y, x + w, y + r);
    ctx.lineTo(x + w, y + h - r); ctx.quadraticCurveTo(x + w, y + h, x + w - r, y + h); ctx.lineTo(x + r, y + h);
    ctx.quadraticCurveTo(x, y + h, x, y + h - r); ctx.lineTo(x, y + r); ctx.quadraticCurveTo(x, y, x + r, y); ctx.closePath();
  }
  function screw(ctx, x, y) {
    var g = ctx.createRadialGradient(x - 2, y - 2, 1, x, y, 7); g.addColorStop(0, '#9a9a9e'); g.addColorStop(1, '#3a3a3e');
    ctx.fillStyle = g; ctx.beginPath(); ctx.arc(x, y, 6.5, 0, 2 * Math.PI); ctx.fill();
    ctx.strokeStyle = '#1a1a1c'; ctx.lineWidth = 1.6; ctx.beginPath(); ctx.moveTo(x - 4, y + 2); ctx.lineTo(x + 4, y - 2); ctx.stroke();
  }
  function spaced(ctx, text, x, y, gap) {
    var i; ctx.textAlign = 'left';
    for (i = 0; i < text.length; i++) { ctx.fillText(text.charAt(i), x, y); x += ctx.measureText(text.charAt(i)).width + gap; }
  }
  function vuFaceCanvas(w, h) {
    var c = document.createElement('canvas'), ctx, k, i, m, g, a, x, y, seed = 7, rnd, mark;
    c.width = w; c.height = h; ctx = c.getContext('2d');
    rnd = function () { seed = (seed * 16807) % 2147483647; return seed / 2147483647; };
    /* Top face, seen slightly from above, with the slot the cover stands in. */
    g = ctx.createLinearGradient(0, 0, 0, VU_TOP); g.addColorStop(0, '#202023'); g.addColorStop(1, '#2e2e32');
    ctx.fillStyle = g; ctx.beginPath(); ctx.moveTo(24, 0); ctx.lineTo(w - 24, 0); ctx.lineTo(w, VU_TOP); ctx.lineTo(0, VU_TOP); ctx.closePath(); ctx.fill();
    rounded(ctx, 145, 12, 470, 10, 4); ctx.fillStyle = '#030303'; ctx.fill();
    ctx.fillStyle = 'rgba(255,255,255,0.10)'; ctx.fillRect(147, 22, 466, 1);
    /* Front: brushed black aluminium. */
    ctx.save(); ctx.beginPath(); ctx.moveTo(0, VU_TOP); ctx.lineTo(w, VU_TOP); ctx.lineTo(w, VU_FRONT - 14); ctx.quadraticCurveTo(w, VU_FRONT, w - 14, VU_FRONT);
    ctx.lineTo(14, VU_FRONT); ctx.quadraticCurveTo(0, VU_FRONT, 0, VU_FRONT - 14); ctx.closePath(); ctx.clip();
    ctx.fillStyle = '#19191c'; ctx.fillRect(0, VU_TOP, w, VU_FRONT - VU_TOP);
    for (i = 0; i < 900; i++) { y = VU_TOP + rnd() * (VU_FRONT - VU_TOP); ctx.fillStyle = rnd() < 0.5 ? 'rgba(255,255,255,' + (rnd() * 0.035).toFixed(3) + ')' : 'rgba(0,0,0,' + (rnd() * 0.12).toFixed(3) + ')'; ctx.fillRect(0, y, w, 1); }
    g = ctx.createLinearGradient(0, VU_TOP, 0, VU_FRONT); g.addColorStop(0, 'rgba(255,255,255,0.08)'); g.addColorStop(0.1, 'rgba(255,255,255,0.015)'); g.addColorStop(0.85, 'rgba(0,0,0,0)'); g.addColorStop(1, 'rgba(0,0,0,0.4)');
    ctx.fillStyle = g; ctx.fillRect(0, VU_TOP, w, VU_FRONT - VU_TOP);
    g = ctx.createLinearGradient(0, 0, w, 0); g.addColorStop(0, 'rgba(0,0,0,0.35)'); g.addColorStop(0.04, 'rgba(0,0,0,0)'); g.addColorStop(0.96, 'rgba(0,0,0,0)'); g.addColorStop(1, 'rgba(0,0,0,0.35)');
    ctx.fillStyle = g; ctx.fillRect(0, VU_TOP, w, VU_FRONT - VU_TOP);
    ctx.restore();
    ctx.fillStyle = 'rgba(255,255,255,0.16)'; ctx.fillRect(0, VU_TOP, w, 1); /* the front edge catches the light */
    /* Feet. */
    for (k = 0; k < 2; k++) {
      x = k ? w - 170 : 60; g = ctx.createLinearGradient(0, VU_FRONT, 0, h); g.addColorStop(0, '#2a2a2d'); g.addColorStop(1, '#0c0c0d');
      ctx.fillStyle = g; rounded(ctx, x, VU_FRONT, 110, h - VU_FRONT - 4, 6); ctx.fill();
    }
    for (k = 0; k < 2; k++) {
      m = vuMeter(k);
      /* Window: black bezel, warm dark face, vignette. */
      rounded(ctx, m.x0 - 6, m.y0 - 6, VU_W + 12, VU_H + 12, 12); ctx.fillStyle = '#060606'; ctx.fill();
      ctx.save(); rounded(ctx, m.x0, m.y0, VU_W, VU_H, 8); ctx.clip();
      g = ctx.createRadialGradient(m.cx, m.y0 + VU_H * 0.55, 20, m.cx, m.y0 + VU_H * 0.55, VU_W * 0.7);
      g.addColorStop(0, '#433d36'); g.addColorStop(0.7, '#2b2723'); g.addColorStop(1, '#171513');
      ctx.fillStyle = g; ctx.fillRect(m.x0, m.y0, VU_W, VU_H);
      /* Scale: cream arc to 0, red band from 0 to +4. */
      ctx.lineWidth = 2.5; ctx.strokeStyle = '#e9e1cf'; ctx.beginPath(); ctx.arc(m.cx, m.cy, m.r, vuAngle(0), vuAngle(VU_MARKS[7][1])); ctx.stroke();
      ctx.lineWidth = 7; ctx.strokeStyle = '#e8432c'; ctx.beginPath(); ctx.arc(m.cx, m.cy, m.r + 3.5, vuAngle(VU_MARKS[7][1]), vuAngle(1)); ctx.stroke();
      ctx.lineCap = 'butt';
      for (i = 0; i <= 44; i++) { /* minor ticks every dB step of the scale */
        a = vuAngle(vuDeflection(-40 + i)); mark = (-40 + i) % 4 === 0 || i === 12;
        if (i % 2 && i < 28) continue;
        ctx.strokeStyle = -40 + i >= 0 ? '#e8432c' : '#e9e1cf'; ctx.lineWidth = mark ? 2.4 : 1.4;
        ctx.beginPath(); ctx.moveTo(m.cx + Math.cos(a) * m.r, m.cy + Math.sin(a) * m.r);
        ctx.lineTo(m.cx + Math.cos(a) * (m.r + (mark ? 12 : 7)), m.cy + Math.sin(a) * (m.r + (mark ? 12 : 7))); ctx.stroke();
      }
      ctx.font = 'bold 15px sans-serif'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
      for (i = 0; i < VU_MARKS.length; i++) {
        a = vuAngle(VU_MARKS[i][1]); ctx.fillStyle = VU_MARKS[i][0] >= 0 ? '#ff5a3c' : '#e9e1cf';
        ctx.fillText((VU_MARKS[i][0] > 0 ? '+' : '') + VU_MARKS[i][0], m.cx + Math.cos(a) * (m.r + 25), m.cy + Math.sin(a) * (m.r + 25));
      }
      ctx.fillStyle = '#e9e1cf'; ctx.font = 'bold 19px sans-serif'; ctx.fillText('RMS', m.cx, m.y0 + VU_H - 64);
      ctx.font = '11px sans-serif'; ctx.fillStyle = 'rgba(233,225,207,0.75)'; ctx.fillText('+3dB (AES-17)', m.cx, m.y0 + VU_H - 46);
      ctx.restore();
    }
    /* Engraved legend: name, model, then each channel's peak (drawn live). */
    ctx.textBaseline = 'middle'; ctx.strokeStyle = 'rgba(255,255,255,0.18)'; ctx.lineWidth = 1;
    [232, 470, 615].forEach(function (lx) { ctx.beginPath(); ctx.moveTo(lx + 0.5, 296); ctx.lineTo(lx + 0.5, 346); ctx.stroke(); });
    ctx.fillStyle = 'rgba(255,255,255,0.78)'; ctx.font = '24px sans-serif'; spaced(ctx, 'AirTizen', 60, 321, 3);
    ctx.fillStyle = 'rgba(255,255,255,0.55)'; ctx.font = '12px sans-serif'; spaced(ctx, 'STEREO VU METER', 262, 321, 2.4);
    ctx.font = '12px sans-serif'; ctx.textAlign = 'center'; ctx.fillStyle = 'rgba(255,255,255,0.55)';
    ctx.fillText('LEFT', 542, 307); ctx.fillText('RIGHT', 688, 307);
    return c;
  }
  /* Glass over each window, drawn after the needles. */
  function vuGlassCanvas(w, h) {
    var c = document.createElement('canvas'), ctx, k, m, g;
    c.width = w; c.height = h; ctx = c.getContext('2d');
    for (k = 0; k < 2; k++) {
      m = vuMeter(k);
      ctx.save(); rounded(ctx, m.x0, m.y0, VU_W, VU_H, 8); ctx.clip();
      g = ctx.createLinearGradient(m.x0, m.y0, m.x0 + VU_W * 0.6, m.y0 + VU_H);
      g.addColorStop(0, 'rgba(255,255,255,0.10)'); g.addColorStop(0.45, 'rgba(255,255,255,0.03)'); g.addColorStop(0.46, 'rgba(255,255,255,0)');
      ctx.fillStyle = g; ctx.fillRect(m.x0, m.y0, VU_W, VU_H);
      ctx.strokeStyle = 'rgba(0,0,0,0.6)'; ctx.lineWidth = 6; rounded(ctx, m.x0, m.y0, VU_W, VU_H, 8); ctx.stroke(); /* inner shadow */
      ctx.restore();
    }
    return c;
  }
  /* Needle ballistics of a VU meter: 300 ms to 99%, about 1.5% overshoot
   * (second order, natural 15 rad/s, damping 0.81). */
  function vuSettle() {
    var now = Date.now(), dt = Math.min(0.1, Math.max(0.001, (now - (vuAt || now - 33)) / 1000)), k, s, n = 4, target, moving = 0;
    vuAt = now;
    for (k = 0; k < 2; k++) {
      target = vuDb[k] <= -90 ? 0 : vuDeflection(vuDb[k] - VU_REF);
      for (s = 0; s < n; s++) {
        vuSpeed[k] += (225 * (target - vuPos[k]) - 2 * 0.81 * 15 * vuSpeed[k]) * dt / n;
        vuPos[k] += vuSpeed[k] * dt / n;
      }
      if (vuPos[k] < 0) { vuPos[k] = 0; vuSpeed[k] = 0; }
      if (vuPos[k] > 0.002 || Math.abs(vuSpeed[k]) > 0.002) moving = 1;
    }
    return moving;
  }
  function vuText(db) { return db <= -60 ? '-inf' : (db > 0 ? '+' : '') + db.toFixed(1); }
  function vu(ctx, w, h) {
    var k, m, a, now = Date.now(), len;
    if (!vuFace) { vuFace = vuFaceCanvas(w, h); vuGlass = vuGlassCanvas(w, h); }
    ctx.drawImage(vuFace, 0, 0);
    for (k = 0; k < 2; k++) {
      m = vuMeter(k); a = vuAngle(vuPos[k]); len = m.r + 8;
      ctx.save(); rounded(ctx, m.x0, m.y0, VU_W, VU_H, 8); ctx.clip();
      ctx.lineCap = 'round';
      ctx.strokeStyle = 'rgba(0,0,0,0.45)'; ctx.lineWidth = 4.5; ctx.beginPath(); /* needle shadow */
      ctx.moveTo(m.cx + 5, m.cy + 4); ctx.lineTo(m.cx + 5 + Math.cos(a) * len, m.cy + 7 + Math.sin(a) * len); ctx.stroke();
      ctx.strokeStyle = '#f3ecdb'; ctx.lineWidth = 2.4; ctx.beginPath();
      ctx.moveTo(m.cx, m.cy); ctx.lineTo(m.cx + Math.cos(a) * len, m.cy + Math.sin(a) * len); ctx.stroke();
      ctx.restore();
      /* Peak held for a second, in dBFS; red for half a second at -1 dBFS and above. */
      ctx.font = '12px sans-serif'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
      ctx.fillStyle = now - vuPeak[k] < 500 ? '#ff5a3c' : 'rgba(255,255,255,0.78)';
      ctx.fillText('PEAK  ' + vuText(vuHold[k]) + ' dB', k ? 688 : 542, 333);
    }
    ctx.drawImage(vuGlass, 0, 0);
  }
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
    if (style === 'vu') w = 760;
    h = style === 'dual' ? 36 : style === 'vinyl' ? 480 : style === 'vu' ? 400 : 72;
    if (el.width !== w || el.height !== h) { el.width = w; el.height = h; }
    ctx = el.getContext('2d'); h = el.height;
    ctx.clearRect(0, 0, w, h);
    played = Math.round(Math.max(0, Math.min(1, api.progress())) * w);
    if (style === 'bars') bars(ctx, w, h, played);
    else if (style === 'dual') dual(ctx, w, h, played);
    else if (style === 'vinyl') ring(ctx, w, h);
    else if (style === 'vu') vu(ctx, w, h);
  }
  function frame() {
    raf = 0;
    if (!wanted || style === 'elegant') return;
    odd = !odd;
    if (odd) { raf = nextFrame(frame); return; } /* 30 fps on a 60 Hz panel */
    var moving = style === 'vu' ? vuSettle() : settle();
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
      db = parts.length >= 3 ? Math.max(-99, Number(parts[k]) / 10) : -99;
      meterDb[k] = parts.length >= 3 ? Math.max(db, meterDb[k] - 1) : -99;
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
      if (style === 'vu') {
        var tail = (line.split('|')[1] || '').split(',');
        for (k = 0; k < 2; k++) {
          vuDb[k] = tail.length >= 5 ? Number(tail[3 + k]) / 10 : -99;
          vuRms[k] = vuDb[k] <= -90 ? -99 : vuDb[k] + 3; /* AES-17 */
          v = tail.length >= 5 ? Number(tail[k]) / 10 : -99;
          if (v >= vuHold[k] || heardAt - vuHoldAt[k] > 1000) { vuHold[k] = v; vuHoldAt[k] = heardAt; }
          if (v >= -1) vuPeak[k] = heardAt;
        }
      }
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
