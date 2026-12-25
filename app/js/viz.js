/* Now Playing visualizers. The receiver sends 32 band levels ~20 times a
 * second only while one is on screen; one canvas is drawn at 30 fps, and
 * nothing runs when it is hidden, silent or under the menu. The amplifier and
 * the record are drawn once; only needles and label move, as layers. ES5 only. */
(function (global) {
  'use strict';
  var BANDS = 32, target = [], level = [], soft = [], slow = [], i;
  var meter = false, meterDb = [-99, -99], meterHold = -99, meterAt = 0, meterText = '';
  var style = 'elegant', wanted = false, sent = null, sentAt = 0, heardAt = 0, raf = 0, idle = 0, raw = [];
  var colors = ['hsl(0,0%,94%)', 'hsl(0,0%,64%)'], angle = 0, spinAt = 0;
  var RANGE = 18, top = 24, peak = [], loud = 0, ref = 46;
  /* Analog VU: needle position and speed per channel, the RMS it follows. */
  var vuPos = [0, 0], vuSpeed = [0, 0], vuDb = [-99, -99], vuPeak = [0, 0], vuDrawn = false, vuAt = 0, vuTimer = 0, vuLabel = ['', ''], discSize = 0;
  var vuHold = [-99, -99], vuHoldAt = [0, 0];
  for (i = 0; i < BANDS; i++) target[i] = level[i] = soft[i] = slow[i] = peak[i] = 0;

  var rafImpl = global.requestAnimationFrame || global.webkitRequestAnimationFrame || function (f) { return setTimeout(f, 33); };
  function nextFrame(f) { return rafImpl.call(global, f); }
  function canvas() { return document.getElementById(style === 'vinyl' ? 'viz-ring' : 'viz'); }
  /* Analog VU on an amplifier front. Scale in dB re 0 VU, 0 VU = -14 dBFS RMS
   * with the AES-17 sine convention (+3 dB: a full-scale sine reads 0 dBFS), so
   * a streaming master near -14 LUFS swings around 0. */
  var VU_REF = -14 - 3, VU_ARC = 0.8; /* half the arc, radians */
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
  /* Amplifier 760x380: top face 0-30 with the cover slot (11-21), front 30-330, feet.
   * Everything above VU_SPLIT is drawn behind the cover (#viz-amp-back), the rest in front. */
  var VU_W = 250, VU_H = 150, VU_X = [52, 458], VU_Y = 58, VU_TOP = 30, VU_FRONT = 330, VU_SPLIT = 16, VU_SIDE = 26, TUBE_X = 322, TUBE_W = 116;
  function vuMeter(k) { var x0 = VU_X[k]; return { x0: x0, y0: VU_Y, cx: x0 + VU_W / 2, cy: VU_Y + 164, r: 133 }; }
  function vuAngle(pos) { return -Math.PI / 2 - VU_ARC + 2 * VU_ARC * pos; }
  function rounded(ctx, x, y, w, h, r) {
    ctx.beginPath(); ctx.moveTo(x + r, y); ctx.lineTo(x + w - r, y); ctx.quadraticCurveTo(x + w, y, x + w, y + r);
    ctx.lineTo(x + w, y + h - r); ctx.quadraticCurveTo(x + w, y + h, x + w - r, y + h); ctx.lineTo(x + r, y + h);
    ctx.quadraticCurveTo(x, y + h, x, y + h - r); ctx.lineTo(x, y + r); ctx.quadraticCurveTo(x, y, x + r, y); ctx.closePath();
  }
  function spaced(ctx, text, x, y, gap) {
    var i; ctx.textAlign = 'left';
    for (i = 0; i < text.length; i++) { ctx.fillText(text.charAt(i), x, y); x += ctx.measureText(text.charAt(i)).width + gap; }
  }
  /* Draws at double size and scales down once: the TV canvas does not
   * antialias paths, this does it for the still parts. */
  function still(target, w, h, paint) {
    var c = document.createElement('canvas'), ctx = c.getContext('2d');
    c.width = 2 * w; c.height = 2 * h; ctx.scale(2, 2); paint(ctx, w, h);
    target.width = w; target.height = h; target.getContext('2d').drawImage(c, 0, 0, w, h);
  }
  function random() { var seed = 7; return function () { seed = (seed * 16807) % 2147483647; return seed / 2147483647; }; }
  function screw(ctx, x, y, turn) {
    var g = ctx.createLinearGradient(x - 5, y - 6, x + 5, y + 6), k;
    ctx.fillStyle = 'rgba(0,0,0,0.65)'; ctx.beginPath(); ctx.arc(x, y, 7.5, 0, 7); ctx.fill();
    g.addColorStop(0, '#77777c'); g.addColorStop(0.5, '#3c3c40'); g.addColorStop(1, '#1b1b1d');
    ctx.fillStyle = g; ctx.beginPath(); ctx.arc(x, y, 6, 0, 7); ctx.fill();
    ctx.fillStyle = '#08080a'; ctx.beginPath(); /* hexagon socket */
    for (k = 0; k < 6; k++) ctx.lineTo(x + Math.cos(turn + k * Math.PI / 3) * 3, y + Math.sin(turn + k * Math.PI / 3) * 3);
    ctx.closePath(); ctx.fill();
  }
  function vuPaint(ctx, w, h) {
    var FONT = 'Dial, Helvetica, sans-serif', rnd = random(), i, k, m, g, a, x, y, db, major, label, tw;
    function line(x0, y0, x1, y1, stops) { var c = ctx.createLinearGradient(x0, y0, x1, y1), n; for (n = 0; n < stops.length; n += 2) c.addColorStop(stops[n], stops[n + 1]); return c; }
    function disk(cx, cy, r, fill) { ctx.fillStyle = fill; ctx.beginPath(); ctx.arc(cx, cy, r, 0, 7); ctx.fill(); }
    /* Contact shadow and feet, behind everything. */
    for (k = 0; k < 2; k++) {
      x = k ? w - 116 : 116;
      ctx.save(); ctx.translate(x, VU_FRONT + 18); ctx.scale(1, 0.22); g = ctx.createRadialGradient(0, 0, 10, 0, 0, 110); g.addColorStop(0, 'rgba(0,0,0,0.75)'); g.addColorStop(1, 'rgba(0,0,0,0)'); disk(0, 0, 110, g); ctx.restore();
      ctx.fillStyle = line(x - 40, 0, x + 40, 0, [0, '#09090a', 0.25, '#55555a', 0.42, '#2b2b2e', 0.75, '#1a1a1c', 1, '#060607']); rounded(ctx, x - 40, VU_FRONT - 4, 80, 20, 5); ctx.fill();
      ctx.fillStyle = line(x - 40, 0, x + 40, 0, [0, '#3a2d18', 0.28, '#f0d59c', 0.5, '#a5844a', 1, '#2f2411']); ctx.fillRect(x - 40, VU_FRONT + 6, 80, 2);
      ctx.fillStyle = 'rgba(0,0,0,0.55)'; ctx.fillRect(x - 40, VU_FRONT, 80, 3);
    }
    /* Top face in perspective, its walnut edges, the perforated vents, the slot. */
    ctx.fillStyle = line(0, 0, 0, VU_TOP, [0, '#0f0f11', 1, '#29292d']); ctx.beginPath(); ctx.moveTo(26, 0); ctx.lineTo(w - 26, 0); ctx.lineTo(w, VU_TOP); ctx.lineTo(0, VU_TOP); ctx.closePath(); ctx.fill();
    for (k = 0; k < 2; k++) {
      ctx.save(); if (k) { ctx.translate(w, 0); ctx.scale(-1, 1); }
      ctx.fillStyle = line(0, 0, 0, VU_TOP, [0, '#24140b', 1, '#6b4024']); ctx.beginPath(); ctx.moveTo(26, 0); ctx.lineTo(46, 0); ctx.lineTo(VU_SIDE, VU_TOP); ctx.lineTo(0, VU_TOP); ctx.closePath(); ctx.fill();
      ctx.strokeStyle = 'rgba(0,0,0,0.6)'; ctx.lineWidth = 1; ctx.beginPath(); ctx.moveTo(46, 0); ctx.lineTo(VU_SIDE, VU_TOP); ctx.stroke();
      for (i = 0; i < 4; i++) for (x = 0; x < 11; x++) { y = 5 + i * 5; a = 60 - i * 3 + x * (6.4 + i * 0.25) + (i % 2) * 3; disk(a, y + 0.7, 1.5, 'rgba(255,255,255,0.13)'); disk(a, y, 1.45, '#020203'); }
      ctx.restore();
    }
    ctx.fillStyle = line(0, 11, 0, 21, [0, '#000', 0.6, '#050505', 1, '#1a1a1c']); rounded(ctx, 140, 11, 480, 10, 5); ctx.fill();
    ctx.fillStyle = line(140, 0, 620, 0, [0, 'rgba(255,255,255,0)', 0.5, 'rgba(255,255,255,0.3)', 1, 'rgba(255,255,255,0)']); ctx.fillRect(140, 21, 480, 0.8);
    /* Walnut side panels. */
    for (k = 0; k < 2; k++) {
      ctx.save(); ctx.translate(k ? w - VU_SIDE : 0, VU_TOP); rounded(ctx, 0, 0, VU_SIDE, VU_FRONT - VU_TOP, 4); ctx.clip();
      ctx.drawImage(walnut(VU_SIDE * 2, (VU_FRONT - VU_TOP) * 2, k ? 31 : 11), 0, 0, VU_SIDE, VU_FRONT - VU_TOP);
      ctx.fillStyle = line(0, 0, VU_SIDE, 0, k ? [0, 'rgba(0,0,0,0.6)', 0.2, 'rgba(0,0,0,0)', 0.7, 'rgba(255,220,170,0.1)', 1, 'rgba(0,0,0,0.5)'] : [0, 'rgba(0,0,0,0.5)', 0.3, 'rgba(255,220,170,0.1)', 0.8, 'rgba(0,0,0,0)', 1, 'rgba(0,0,0,0.6)']); ctx.fillRect(0, 0, VU_SIDE, 320);
      ctx.fillStyle = line(0, 0, 0, VU_FRONT - VU_TOP, [0, 'rgba(255,225,180,0.16)', 0.2, 'rgba(0,0,0,0)', 1, 'rgba(0,0,0,0.5)']); ctx.fillRect(0, 0, VU_SIDE, 320);
      ctx.fillStyle = 'rgba(255,225,185,0.4)'; ctx.fillRect(0, 0, VU_SIDE, 0.8); ctx.restore();
    }
    /* Front plate: black anodised aluminium, brushed; light falls from above. */
    x = VU_SIDE; tw = w - 2 * VU_SIDE;
    ctx.save(); ctx.beginPath(); ctx.rect(x, VU_TOP, tw, VU_FRONT - VU_TOP); ctx.clip();
    ctx.fillStyle = line(0, VU_TOP, 0, VU_FRONT, [0, '#37373b', 0.12, '#252528', 0.62, '#18181a', 1, '#0d0d0e']); ctx.fillRect(x, VU_TOP, tw, 320);
    for (i = 0; i < 3200; i++) { ctx.fillStyle = rnd() < 0.5 ? 'rgba(255,255,255,' + (rnd() * 0.035).toFixed(3) + ')' : 'rgba(0,0,0,' + (rnd() * 0.11).toFixed(3) + ')'; ctx.fillRect(x - 100 + rnd() * tw, VU_TOP + rnd() * (VU_FRONT - VU_TOP), 60 + rnd() * 340, 0.5); }
    ctx.fillStyle = line(x, 0, x + tw, 0, [0, 'rgba(0,0,0,0.4)', 0.06, 'rgba(0,0,0,0)', 0.3, 'rgba(255,255,255,0.045)', 0.5, 'rgba(255,255,255,0)', 0.7, 'rgba(255,255,255,0.045)', 0.94, 'rgba(0,0,0,0)', 1, 'rgba(0,0,0,0.4)']); ctx.fillRect(x, VU_TOP, tw, 320);
    ctx.fillStyle = line(x, 0, x + tw, 0, [0, 'rgba(255,255,255,0.1)', 0.5, 'rgba(255,255,255,0.55)', 1, 'rgba(255,255,255,0.1)']); ctx.fillRect(x, VU_TOP, tw, 1.2); /* chamfer */
    ctx.fillStyle = 'rgba(0,0,0,0.45)'; ctx.fillRect(x, VU_TOP + 1.2, tw, 1); ctx.fillStyle = 'rgba(0,0,0,0.6)'; ctx.fillRect(x, VU_FRONT - 2, tw, 2);
    /* A milled groove between the instruments and the controls. */
    ctx.fillStyle = 'rgba(0,0,0,0.75)'; ctx.fillRect(x, 230, tw, 1.6); ctx.fillStyle = line(x, 0, x + tw, 0, [0, 'rgba(255,255,255,0.05)', 0.5, 'rgba(255,255,255,0.24)', 1, 'rgba(255,255,255,0.05)']); ctx.fillRect(x, 231.6, tw, 0.8);
    ctx.restore();
    [[38, 43], [w - 38, 43], [38, VU_FRONT - 13], [w - 38, VU_FRONT - 13]].forEach(function (at, n) { ctx.save(); ctx.translate(at[0], at[1]); ctx.scale(0.72, 0.72); screw(ctx, 0, 0, 0.2 + n * 0.37); ctx.restore(); });
    /* Three windows set into the plate: meter, tubes, meter. */
    [[VU_X[0], VU_W], [TUBE_X, TUBE_W], [VU_X[1], VU_W]].forEach(function (at) {
      var x0 = at[0], ww = at[1];
      rounded(ctx, x0 - 8, VU_Y - 8, ww + 16, VU_H + 16, 11); ctx.fillStyle = line(0, VU_Y - 8, 0, VU_Y + VU_H + 8, [0, '#020203', 0.5, '#0c0c0d', 1, '#1f1f22']); ctx.fill();
      ctx.strokeStyle = line(0, VU_Y - 9, 0, VU_Y + VU_H + 9, [0, 'rgba(0,0,0,1)', 0.45, 'rgba(255,255,255,0.08)', 1, 'rgba(255,255,255,0.42)']); ctx.lineWidth = 1.1; rounded(ctx, x0 - 8.5, VU_Y - 8.5, ww + 17, VU_H + 17, 11.5); ctx.stroke();
      ctx.strokeStyle = line(x0, VU_Y, x0 + ww, VU_Y + VU_H, [0, '#f1dcae', 0.22, '#7c6236', 0.45, '#4b3a1e', 0.62, '#a5864e', 0.8, '#5c4826', 1, '#dcc08a']); ctx.lineWidth = 1.8; rounded(ctx, x0 - 2.5, VU_Y - 2.5, ww + 5, VU_H + 5, 7); ctx.stroke(); /* brass */
      ctx.strokeStyle = 'rgba(0,0,0,0.85)'; ctx.lineWidth = 1.2; rounded(ctx, x0 - 1, VU_Y - 1, ww + 2, VU_H + 2, 6); ctx.stroke();
    });
    for (k = 0; k < 2; k++) {
      m = vuMeter(k);
      ctx.save(); rounded(ctx, m.x0, m.y0, VU_W, VU_H, 5); ctx.clip();
      /* Smoked glass: the cover's colours behind the amplifier show through, dark enough for the scale. */
      ctx.clearRect(m.x0, m.y0, VU_W, VU_H);
      g = ctx.createRadialGradient(m.cx, m.y0 + VU_H * 0.95, 10, m.cx, m.y0 + VU_H * 0.7, VU_W * 0.66); g.addColorStop(0, 'rgba(10,10,13,0.38)'); g.addColorStop(0.5, 'rgba(10,10,13,0.5)'); g.addColorStop(1, 'rgba(6,6,8,0.76)');
      ctx.fillStyle = g; ctx.fillRect(m.x0, m.y0, VU_W, VU_H);
      ctx.lineCap = 'butt';
      ctx.lineWidth = 4; ctx.strokeStyle = line(m.x0, 0, m.x0 + VU_W, 0, [0, 'rgba(210,205,195,0.08)', 0.45, 'rgba(235,230,220,0.3)', 1, 'rgba(210,205,195,0.08)']); ctx.beginPath(); ctx.arc(m.cx, m.cy, m.r - 5, vuAngle(0), vuAngle(1)); ctx.stroke(); /* mirror band */
      ctx.lineWidth = 1.2; ctx.strokeStyle = '#f0e7d2'; ctx.beginPath(); ctx.arc(m.cx, m.cy, m.r, vuAngle(0), vuAngle(VU_MARKS[7][1])); ctx.stroke();
      ctx.lineWidth = 4; ctx.strokeStyle = '#d93c27'; ctx.beginPath(); ctx.arc(m.cx, m.cy, m.r + 1.4, vuAngle(VU_MARKS[7][1]), vuAngle(1)); ctx.stroke();
      for (db = -40; db <= 4; db++) {
        major = db % 4 === 0; if (!major && (db > 0 || (db < -20 && db % 2))) continue;
        a = vuAngle(vuDeflection(db)); y = major ? 9 : 5;
        ctx.strokeStyle = db > 0 ? '#d93c27' : '#f0e7d2'; ctx.lineWidth = major ? 1.5 : 0.8;
        ctx.beginPath(); ctx.moveTo(m.cx + Math.cos(a) * m.r, m.cy + Math.sin(a) * m.r); ctx.lineTo(m.cx + Math.cos(a) * (m.r + y), m.cy + Math.sin(a) * (m.r + y)); ctx.stroke();
      }
      ctx.font = '400 13px ' + FONT; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
      for (i = 0; i < VU_MARKS.length; i++) {
        a = vuAngle(VU_MARKS[i][1]); label = VU_MARKS[i][0]; ctx.fillStyle = label >= 0 ? '#ff6146' : '#f0e7d2';
        ctx.fillText((label > 0 ? '+' : label < 0 ? '\u2212' : '') + Math.abs(label), m.cx + Math.cos(a) * (m.r + 20), m.cy + Math.sin(a) * (m.r + 20));
      }
      /* The inner scale in percent of 0 VU. */
      ctx.lineWidth = 0.7; ctx.strokeStyle = 'rgba(240,231,210,0.5)'; ctx.beginPath(); ctx.arc(m.cx, m.cy, m.r - 11, vuAngle(0), vuAngle(VU_MARKS[7][1])); ctx.stroke();
      ctx.font = '400 8.5px ' + FONT; ctx.fillStyle = 'rgba(240,231,210,0.62)';
      for (i = 0; i <= 10; i++) {
        label = i === 1 || i === 2 || i === 4 || i === 6 || i === 10; y = label ? 4 : 2.5; a = vuAngle(i ? vuDeflection(20 * Math.log(i / 10) / Math.LN10) : 0);
        ctx.beginPath(); ctx.moveTo(m.cx + Math.cos(a) * (m.r - 11), m.cy + Math.sin(a) * (m.r - 11)); ctx.lineTo(m.cx + Math.cos(a) * (m.r - 11 - y), m.cy + Math.sin(a) * (m.r - 11 - y)); ctx.stroke();
        if (label) ctx.fillText(i * 10, m.cx + Math.cos(a) * (m.r - 21), m.cy + Math.sin(a) * (m.r - 21));
      }
      ctx.fillStyle = '#f0e7d2'; ctx.font = '400 15px ' + FONT; ctx.fillText('VU', m.cx, m.y0 + 96);
      ctx.restore();
    }
    /* Behind the middle window: a dark chamber, two tubes, their light on its walls. */
    ctx.save(); rounded(ctx, TUBE_X, VU_Y, TUBE_W, VU_H, 5); ctx.clip();
    ctx.fillStyle = line(0, VU_Y, 0, VU_Y + VU_H, [0, '#060506', 0.6, '#100b09', 0.88, '#1c120c', 0.881, '#2b1c12', 1, '#0d0806']); ctx.fillRect(TUBE_X, VU_Y, TUBE_W, VU_H);
    for (i = 0; i < 20; i++) { ctx.fillStyle = i % 2 ? 'rgba(255,190,130,0.035)' : 'rgba(0,0,0,0.3)'; ctx.fillRect(TUBE_X + i * 6, VU_Y, 1.5, VU_H * 0.88); }
    for (k = 0; k < 2; k++) {
      x = TUBE_X + TUBE_W / 2 + (k ? 28 : -28);
      g = ctx.createRadialGradient(x, VU_Y + 78, 6, x, VU_Y + 78, 62); g.addColorStop(0, 'rgba(255,140,60,0.34)'); g.addColorStop(1, 'rgba(255,110,40,0)'); ctx.fillStyle = g; ctx.fillRect(TUBE_X, VU_Y, TUBE_W, VU_H);
      tube(ctx, x, VU_Y + VU_H - 6);
    }
    ctx.fillStyle = line(0, VU_Y, 0, VU_Y + 22, [0, 'rgba(0,0,0,0.85)', 1, 'rgba(0,0,0,0)']); ctx.fillRect(TUBE_X, VU_Y, TUBE_W, 22);
    ctx.fillStyle = line(TUBE_X, 0, TUBE_X + TUBE_W, 0, [0, 'rgba(0,0,0,0.6)', 0.12, 'rgba(0,0,0,0)', 0.88, 'rgba(0,0,0,0)', 1, 'rgba(0,0,0,0.6)']); ctx.fillRect(TUBE_X, VU_Y, TUBE_W, VU_H);
    ctx.fillStyle = 'rgba(255,255,255,0.05)'; ctx.beginPath(); ctx.moveTo(TUBE_X, VU_Y); ctx.lineTo(TUBE_X + 74, VU_Y); ctx.lineTo(TUBE_X + 22, VU_Y + VU_H); ctx.lineTo(TUBE_X, VU_Y + VU_H); ctx.closePath(); ctx.fill();
    ctx.restore();
    /* Engraving: a dark edge above each letter. */
    ctx.textBaseline = 'middle';
    function engrave(text, tx, ty, size, gap, alpha, right) {
      ctx.font = '400 ' + size + 'px ' + FONT; if (right) { for (tw = -gap, i = 0; i < text.length; i++) tw += ctx.measureText(text.charAt(i)).width + gap; tx -= tw; }
      ctx.fillStyle = 'rgba(0,0,0,0.85)'; spaced(ctx, text, tx, ty - 0.8, gap); ctx.fillStyle = 'rgba(238,232,220,' + alpha + ')'; spaced(ctx, text, tx, ty, gap);
    }
    engrave('AirTizen', VU_X[0], 274, 27, 2.2, 0.92); engrave('STEREO TUBE AMPLIFIER', VU_X[0] + 1, 299, 9.5, 2.4, 0.5);
    engrave('RMS +3 dB (AES-17)', VU_X[1] + VU_W, 274, 10.5, 1.4, 0.6, true); engrave('PEAK dBFS', VU_X[1] + VU_W - 112, 294, 10.5, 1.4, 0.6, true);
    knob(ctx, w / 2, 281, 31);
  }
  /* Walnut: long wavy grain, darker pores. */
  function walnut(w, h, seed) {
    var c = document.createElement('canvas'), ctx, image, d, x, y, p = 0, v, u, grain = [], rnd = random(), n;
    for (x = 0; x < seed; x++) rnd();
    c.width = w; c.height = h; ctx = c.getContext('2d'); image = ctx.createImageData(w, h); d = image.data;
    for (x = 0; x < 256; x++) grain[x] = rnd();
    for (y = 0; y < h; y++) for (x = 0; x < w; x++, p += 4) {
      u = x * 0.55 + 7 * Math.sin(y * 0.006 + seed) + 2.2 * Math.sin(y * 0.021 + x * 0.05) + seed * 3; n = Math.floor(u); v = u - n;
      v = grain[n & 255] * (1 - v) + grain[(n + 1) & 255] * v; v = 0.5 * v + 0.32 * (0.5 + 0.5 * Math.sin(u * 0.55)) + 0.18 * rnd();
      if (grain[(x * 7 + (y >> 5) * 13) & 255] > 0.93) v *= 0.62; /* pores */
      d[p] = 44 + 78 * v; d[p + 1] = 24 + 47 * v; d[p + 2] = 13 + 27 * v; d[p + 3] = 255;
    }
    ctx.putImageData(image, 0, 0); return c;
  }
  /* A turned aluminium knob: knurled edge, face with the fan of light turning leaves. */
  function knob(ctx, cx, cy, R) {
    var size = R * 4, c = document.createElement('canvas'), f = c.getContext('2d'), image, d, x, y, dx, dy, r, a, b, v, p = 0, i, g, rnd = random(), ring = [];
    for (i = 0; i < 11; i++) { a = Math.PI * (0.75 + 0.15 * i); ctx.fillStyle = 'rgba(238,232,220,' + (i % 5 ? 0.4 : 0.8) + ')'; ctx.beginPath(); ctx.arc(cx + Math.cos(a) * (R + 9), cy + Math.sin(a) * (R + 9), i % 5 ? 0.9 : 1.4, 0, 7); ctx.fill(); }
    g = ctx.createRadialGradient(cx, cy + 6, R * 0.8, cx, cy + 6, R * 1.3); g.addColorStop(0, 'rgba(0,0,0,0.85)'); g.addColorStop(1, 'rgba(0,0,0,0)'); ctx.fillStyle = g; ctx.beginPath(); ctx.arc(cx, cy + 6, R * 1.3, 0, 7); ctx.fill();
    for (i = 0; i <= size; i++) ring[i] = rnd();
    c.width = c.height = size; image = f.createImageData(size, size); d = image.data;
    for (y = 0; y < size; y++) for (x = 0; x < size; x++, p += 4) {
      dx = (x + 0.5) / 2 - R; dy = (y + 0.5) / 2 - R; r = Math.sqrt(dx * dx + dy * dy); if (r > R) continue;
      if (r > R - 5) { v = 62 - 46 * dy / R + 34 * Math.sin(Math.atan2(dy, dx) * 72) * (0.4 + 0.6 * Math.abs(dx) / R); if (r > R - 1) v *= 0.55; } /* knurling */
      else if (r > R - 6.4) v = 120 - 120 * dy / R;                                                                                     /* bevel */
      else { a = (0.5 * dx - 0.866 * dy) / (r + 0.01); a *= a; b = (0.94 * dx + 0.34 * dy) / (r + 0.01); b *= b; v = 58 + 118 * a * a * a + 46 * b * b * b * b + 20 * (ring[Math.floor(r * 2)] - 0.5) + 5 * rnd(); }
      v = Math.max(4, Math.min(235, v)); d[p] = v; d[p + 1] = v * 0.985; d[p + 2] = v * 0.965; d[p + 3] = 255 * Math.min(1, (R - r) * 2);
    }
    f.putImageData(image, 0, 0); ctx.drawImage(c, cx - R, cy - R, 2 * R, 2 * R);
    ctx.save(); ctx.translate(cx, cy); ctx.rotate(-0.62); ctx.fillStyle = 'rgba(0,0,0,0.75)'; rounded(ctx, -1.5, -R + 8, 3, 11, 1.5); ctx.fill(); ctx.fillStyle = 'rgba(255,255,255,0.25)'; ctx.fillRect(1.5, -R + 9, 0.6, 9); ctx.restore();
  }
  /* A power tube, 131 high, standing at y. */
  function tube(ctx, x, y) {
    var g, k;
    function across(half, stops) { var c = ctx.createLinearGradient(x - half, 0, x + half, 0), i; for (i = 0; i < stops.length; i += 2) c.addColorStop(stops[i], stops[i + 1]); return c; }
    function oval(cy, rx, ry, fill) { ctx.save(); ctx.translate(x, cy); ctx.scale(1, ry / rx); ctx.beginPath(); ctx.arc(0, 0, rx, 0, 7); ctx.restore(); ctx.fillStyle = fill; ctx.fill(); }
    function warm(cy, r, alpha) { var c = ctx.createRadialGradient(x, cy, 0, x, cy, r); c.addColorStop(0, 'rgba(255,205,130,' + alpha + ')'); c.addColorStop(0.35, 'rgba(255,140,50,' + alpha * 0.55 + ')'); c.addColorStop(1, 'rgba(255,100,20,0)'); ctx.fillStyle = c; ctx.fillRect(x - r, cy - r, 2 * r, 2 * r); }
    function envelope() {
      ctx.beginPath(); ctx.moveTo(x - 14, y - 22); ctx.bezierCurveTo(x - 15, y - 32, x - 23, y - 36, x - 23, y - 52); ctx.lineTo(x - 23, y - 88);
      ctx.bezierCurveTo(x - 23, y - 108, x - 14, y - 112, x - 12, y - 121); ctx.quadraticCurveTo(x - 9, y - 132, x, y - 132); ctx.quadraticCurveTo(x + 9, y - 132, x + 12, y - 121);
      ctx.bezierCurveTo(x + 14, y - 112, x + 23, y - 108, x + 23, y - 88); ctx.lineTo(x + 23, y - 52); ctx.bezierCurveTo(x + 23, y - 36, x + 15, y - 32, x + 14, y - 22); ctx.closePath();
    }
    oval(y, 25, 5, 'rgba(0,0,0,0.7)'); oval(y - 2, 22, 4.2, across(22, [0, '#4a3a20', 0.3, '#e6c88c', 0.6, '#8a6d3c', 1, '#3b2e1a'])); oval(y - 3, 19, 3.2, '#0a0a0b');
    ctx.fillStyle = across(16, [0, '#050506', 0.25, '#4d4d52', 0.45, '#1d1d1f', 0.85, '#101011', 1, '#2a2a2d']); ctx.beginPath(); ctx.moveTo(x - 16, y - 24); ctx.lineTo(x + 16, y - 24); ctx.lineTo(x + 16, y - 5); ctx.quadraticCurveTo(x, y, x - 16, y - 5); ctx.closePath(); ctx.fill();
    ctx.fillStyle = 'rgba(0,0,0,0.5)'; ctx.fillRect(x - 16, y - 12, 32, 0.8);
    ctx.save(); envelope(); ctx.clip();
    ctx.fillStyle = 'rgba(40,30,26,0.3)'; ctx.fillRect(x - 24, y - 134, 48, 114);
    warm(y - 32, 26, 0.6); warm(y - 98, 24, 0.55);
    /* Stem, rods, and the anode: two grey half shells with a gap where the filament shows. */
    ctx.fillStyle = 'rgba(200,205,215,0.18)'; ctx.beginPath(); ctx.moveTo(x - 9, y - 20); ctx.lineTo(x - 5, y - 36); ctx.lineTo(x + 5, y - 36); ctx.lineTo(x + 9, y - 20); ctx.fill();
    for (k = -1; k < 2; k += 2) { ctx.fillStyle = '#a3a3a8'; ctx.fillRect(x + k * 11 - 0.5, y - 104, 1, 82); ctx.fillStyle = '#6f6f74'; ctx.fillRect(x + k * 5 - 0.4, y - 40, 0.8, 18); }
    ctx.fillStyle = across(18, [0, '#0e0e10', 0.1, '#6a6a70', 0.2, '#35353a', 0.34, '#54545a', 0.4, '#17171a', 0.6, '#17171a', 0.66, '#4a4a50', 0.8, '#2b2b30', 0.92, '#56565c', 1, '#0c0c0e']); ctx.fillRect(x - 18, y - 89, 36, 46);
    ctx.fillStyle = 'rgba(0,0,0,0.55)'; ctx.fillRect(x - 13.4, y - 89, 0.8, 46); ctx.fillRect(x + 12.6, y - 89, 0.8, 46);
    for (k = 0; k < 4; k++) { ctx.fillStyle = 'rgba(0,0,0,0.45)'; ctx.fillRect(x - 18, y - 80 + k * 10, 36, 0.9); ctx.fillStyle = 'rgba(255,255,255,0.16)'; ctx.fillRect(x - 18, y - 79.1 + k * 10, 36, 0.6); }
    /* The filament, a folded wire, behind the turns of the grid. */
    ctx.fillStyle = '#120804'; ctx.fillRect(x - 5, y - 88, 10, 44); g = ctx.createLinearGradient(x - 6, 0, x + 6, 0); g.addColorStop(0, 'rgba(255,120,30,0)'); g.addColorStop(0.5, 'rgba(255,140,50,0.6)'); g.addColorStop(1, 'rgba(255,120,30,0)'); ctx.fillStyle = g; ctx.fillRect(x - 6, y - 88, 12, 44);
    ctx.lineJoin = 'round'; for (k = 0; k < 2; k++) { ctx.strokeStyle = k ? '#ffd9a0' : 'rgba(255,130,40,0.75)'; ctx.lineWidth = k ? 0.8 : 2.2; ctx.beginPath(); ctx.moveTo(x - 3, y - 41); ctx.lineTo(x - 1.6, y - 97); ctx.lineTo(x, y - 44); ctx.lineTo(x + 1.6, y - 97); ctx.lineTo(x + 3, y - 41); ctx.stroke(); }
    ctx.fillStyle = 'rgba(20,10,6,0.55)'; for (k = 0; k < 17; k++) ctx.fillRect(x - 5, y - 87 + k * 2.6, 10, 0.7);
    oval(y - 91, 19, 2.6, 'rgba(228,220,204,0.55)'); oval(y - 91.8, 19, 2.2, 'rgba(255,205,150,0.25)'); oval(y - 41, 19, 2.6, 'rgba(228,220,204,0.5)');
    /* Silver getter in the dome, light on the glass. */
    g = ctx.createLinearGradient(0, y - 132, 0, y - 103); g.addColorStop(0, 'rgba(196,200,210,0.9)'); g.addColorStop(0.35, 'rgba(92,95,104,0.85)'); g.addColorStop(0.7, 'rgba(50,46,46,0.5)'); g.addColorStop(1, 'rgba(40,36,36,0)'); ctx.fillStyle = g; ctx.fillRect(x - 24, y - 134, 48, 32);
    ctx.fillStyle = across(23, [0, 'rgba(255,255,255,0.03)', 0.09, 'rgba(255,255,255,0.5)', 0.16, 'rgba(255,255,255,0.08)', 0.3, 'rgba(255,255,255,0)', 0.88, 'rgba(255,255,255,0)', 0.94, 'rgba(255,190,130,0.35)', 1, 'rgba(255,255,255,0.03)']); ctx.fillRect(x - 24, y - 134, 48, 112);
    ctx.restore();
    g = ctx.createLinearGradient(0, y - 132, 0, y - 22); g.addColorStop(0, 'rgba(255,255,255,0.5)'); g.addColorStop(0.4, 'rgba(255,235,215,0.2)'); g.addColorStop(1, 'rgba(255,200,150,0.25)'); ctx.strokeStyle = g; ctx.lineWidth = 0.7; envelope(); ctx.stroke();
    ctx.strokeStyle = 'rgba(255,255,255,0.75)'; ctx.lineWidth = 1.3; ctx.lineCap = 'round'; ctx.beginPath(); ctx.moveTo(x - 7, y - 125); ctx.quadraticCurveTo(x - 9, y - 118, x - 12.5, y - 113); ctx.stroke();
    ctx.fillStyle = across(16.5, [0, '#4a3a20', 0.28, '#f0d59c', 0.55, '#94753f', 1, '#33270f']); ctx.fillRect(x - 16.5, y - 25, 33, 3);
  }
  /* What lies over a needle: the cover of its bearing, the bezel's shadow, the glass. */
  function vuGlassPaint(ctx, w, h) {
    var g = ctx.createLinearGradient(0, h - 20, 0, h), cx = w / 2;
    g.addColorStop(0, '#29292c'); g.addColorStop(1, '#0c0c0d');
    ctx.fillStyle = 'rgba(0,0,0,0.35)'; ctx.beginPath(); ctx.moveTo(cx - 62, h); ctx.quadraticCurveTo(cx - 40, h - 23, cx, h - 23); ctx.quadraticCurveTo(cx + 40, h - 23, cx + 62, h); ctx.fill();
    ctx.fillStyle = g; ctx.beginPath(); ctx.moveTo(cx - 56, h); ctx.quadraticCurveTo(cx - 36, h - 19, cx, h - 19); ctx.quadraticCurveTo(cx + 36, h - 19, cx + 56, h); ctx.fill();
    ctx.strokeStyle = 'rgba(255,240,215,0.22)'; ctx.lineWidth = 0.8; ctx.beginPath(); ctx.moveTo(cx - 56, h); ctx.quadraticCurveTo(cx - 36, h - 19, cx, h - 19); ctx.quadraticCurveTo(cx + 36, h - 19, cx + 56, h); ctx.stroke();
    g = ctx.createLinearGradient(0, 0, w * 0.5, h);
    g.addColorStop(0, 'rgba(255,255,255,0.10)'); g.addColorStop(0.5, 'rgba(255,255,255,0.03)'); g.addColorStop(0.51, 'rgba(255,255,255,0)');
    ctx.fillStyle = g; ctx.fillRect(0, 0, w, h);
    g = ctx.createLinearGradient(0, 0, 0, 18); g.addColorStop(0, 'rgba(0,0,0,0.7)'); g.addColorStop(1, 'rgba(0,0,0,0)');
    ctx.fillStyle = g; ctx.fillRect(0, 0, w, 18); /* the bezel's shadow on the face */
    g = ctx.createLinearGradient(0, 0, w, 0); g.addColorStop(0, 'rgba(0,0,0,0.4)'); g.addColorStop(0.04, 'rgba(0,0,0,0)'); g.addColorStop(0.96, 'rgba(0,0,0,0)'); g.addColorStop(1, 'rgba(0,0,0,0.4)');
    ctx.fillStyle = g; ctx.fillRect(0, 0, w, h);
  }
  /* A tapered needle standing on its pivot (bottom centre), its soft shadow beside it. */
  function vuNeedlePaint(ctx, w, h) {
    var cx = w / 2, tip = h - 139;
    function blade(x, base, end) { ctx.beginPath(); ctx.moveTo(x - base, h); ctx.lineTo(x - end, tip); ctx.lineTo(x + end, tip); ctx.lineTo(x + base, h); ctx.closePath(); ctx.fill(); }
    ctx.fillStyle = 'rgba(0,0,0,0.13)'; blade(cx + 5, 3.4, 2.6); blade(cx + 5, 2.4, 1.6); blade(cx + 5, 1.4, 0.8);
    ctx.fillStyle = '#f4ecda'; blade(cx, 1.8, 0.8);
    ctx.fillStyle = 'rgba(120,100,75,0.55)'; ctx.beginPath(); ctx.moveTo(cx, h); ctx.lineTo(cx, tip); ctx.lineTo(cx + 0.6, tip); ctx.lineTo(cx + 1.6, h); ctx.fill();
  }
  /* Needle ballistics of a VU meter: 300 ms to 99%, about 1.5% overshoot
   * (second order, natural 15 rad/s, damping 0.81). */
  function vuSettle() {
    var now = Date.now(), dt = Math.min(0.1, Math.max(0.001, (now - (vuAt || now - 50)) / 1000)), k, s, n = 4, target, moving = 0;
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
  function vuDraw() {
    if (vuDrawn || !document.getElementById('viz-amp')) return;
    vuDrawn = true;
    /* The dial's own typeface first; without it, the system's. */
    if (document.fonts && document.fonts.load) document.fonts.load('400 14px Dial').then(vuStill, vuStill); else vuStill();
  }
  function vuStill() {
    var amp = document.getElementById('viz-amp'), back = document.getElementById('viz-amp-back'), k;
    still(amp, 760, 380, vuPaint);
    back.getContext('2d').drawImage(amp, 0, 0, 760, VU_SPLIT, 0, 0, 760, VU_SPLIT); amp.getContext('2d').clearRect(0, 0, 760, VU_SPLIT);
    for (k = 0; k < 2; k++) { still(document.getElementById('vu-needle-' + k), 24, 150, vuNeedlePaint); still(document.getElementById('vu-glass-' + k), VU_W, VU_H, vuGlassPaint); }
  }
  /* 20 positions a second; between them the compositor turns the needles
   * (a CSS transition, as the output meter), whatever this thread is doing. */
  function vuTick() {
    var k, el, now = Date.now(), moving, txt;
    vuTimer = 0;
    if (!wanted || style !== 'vu') return;
    moving = vuSettle();
    for (k = 0; k < 2; k++) {
      el = document.getElementById('vu-needle-' + k);
      el.style.webkitTransform = el.style.transform = 'rotate(' + (VU_ARC * (2 * vuPos[k] - 1)).toFixed(4) + 'rad)';
      /* Peak held for a second, in dBFS; red for half a second at -1 dBFS and above. */
      if (vuDb[k] <= -90 && now - vuHoldAt[k] > 1000) vuHold[k] = -99;
      if (vuHold[k] > -90) moving = 1;
      txt = (k ? 'R ' : 'L ') + vuText(vuHold[k]); el = document.getElementById('vu-peak-' + k);
      if (txt !== vuLabel[k]) el.textContent = vuLabel[k] = txt;
      txt = now - vuPeak[k] < 500 ? 'clip' : ''; if (el.className !== txt) el.className = txt;
    }
    if (moving) vuTimer = setTimeout(vuTick, 50);
  }
  /* The record, drawn once at the size it is shown: grooves with the music's
   * density, gaps between the tracks, run-out, and light fanning out across the
   * grooves. Per pixel, as a canvas has no conic gradient here. */
  function disc(size) {
    var el = document.getElementById('vinyl-disc'), ctx, image, d, R = size / 2, base = [], gloss = [], rnd = random(), k, t, v, x, y, dx, dy, r, a, b, c, s, light, warm, p = 0;
    if (!el || size === discSize) return;
    discSize = size; el.width = el.height = size; ctx = el.getContext('2d'); image = ctx.createImageData(size, size); d = image.data;
    for (k = 0; k <= R + 2; k++) {
      t = k / R; v = rnd();
      if (t > 0.985) { base[k] = 30; gloss[k] = 1.5; }                 /* rounded rim */
      else if (t > 0.962) { base[k] = 13; gloss[k] = 0.55; }           /* lead-in */
      else if (t < 0.375) { base[k] = 7; gloss[k] = 0.1; }             /* step to the label */
      else if (t < 0.45) { base[k] = 12; gloss[k] = k % 9 ? 0.75 : 0.25; } /* run-out, one wide spiral */
      else if (Math.min(Math.abs(t - 0.862), Math.abs(t - 0.764), Math.abs(t - 0.648), Math.abs(t - 0.553)) < 0.005) { base[k] = 8; gloss[k] = 1.15; } /* gaps */
      else { base[k] = 13 + v * 7; gloss[k] = 0.62 + 0.3 * v + 0.13 * Math.sin(t * 61) + 0.08 * Math.sin(t * 173); }
    }
    for (y = 0; y < size; y++) for (x = 0; x < size; x++, p += 4) {
      dx = x + 0.5 - R; dy = y + 0.5 - R; r = Math.sqrt(dx * dx + dy * dy);
      if (r > R) continue;
      k = Math.floor(r); t = r - k;
      a = (0.62 * dx - 0.785 * dy) / r; a *= a; b = (0.94 * dx + 0.34 * dy) / r; b *= b;
      s = a * a * a; c = b * b; c *= c; c *= c; /* a^3 wide; b^8 narrow */
      light = 20 * s + 52 * s * s * s * s; warm = 26 * c;
      v = base[k] + (base[k + 1] - base[k]) * t; s = gloss[k] + (gloss[k + 1] - gloss[k]) * t;
      a = rnd() * 1.6 - 0.8; /* no banding on the TV */
      d[p] = v + s * (light * 0.96 + warm * 1.05) + a; d[p + 1] = v + s * (light * 0.98 + warm) + a; d[p + 2] = v + 1 + s * (light * 1.04 + warm * 0.92) + a;
      d[p + 3] = Math.min(1, R - r) * 255;
    }
    ctx.putImageData(image, 0, 0);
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

  /* What only depends on the bar's place, worked out once: no per-frame trigonometry. */
  var uneven = [], ringSin = [], ringCos = [], hills = {};
  for (i = 0; i < 48; i++) uneven[i] = 0.72 + 0.28 * Math.abs(Math.sin(i * 2.3)); /* reads as a live spectrum, not a smooth hill */
  for (i = 0; i < 36; i++) { ringSin[i] = Math.sin((i + 0.5) / 36 * Math.PI); ringCos[i] = -Math.cos((i + 0.5) / 36 * Math.PI); }
  function bars(ctx, w, h, played) {
    /* 48 bars: fewer paths for the TV's canvas, still a live spectrum. */
    var n = 48, bw = 7, pitch = (w - bw) / (n - 1), pass, k, x, v, bh;
    for (pass = 0; pass < 2; pass++) {
      ctx.beginPath();
      for (k = 0; k < n; k++) {
        x = Math.round(k * pitch);
        if ((x < played) !== (pass === 0)) continue;
        v = sample(level, k / (n - 1)) * uneven[k];
        bh = Math.max(3, Math.round(v * h));
        ctx.rect(x, (h - bh) >> 1, bw, bh);
      }
      ctx.fillStyle = '#fff'; ctx.globalAlpha = pass === 0 ? 1 : 0.28; ctx.fill();
    }
    ctx.globalAlpha = 1;
  }
  function fade(color, alpha) { return color.replace('hsl(', 'hsla(').replace(')', ',' + alpha + ')'); }
  function hill(ctx, w, h, list, shift, color) {
    var n = 24, k, x, y, t, px = 0, py = h, g = hills[color]; /* emptied when the cover's colours change */
    if (!g) { g = hills[color] = ctx.createLinearGradient(0, 0, 0, h); g.addColorStop(0, color); g.addColorStop(1, fade(color, 0.06)); }
    ctx.beginPath(); ctx.moveTo(0, h);
    for (k = 0; k <= n; k++) {
      /* Neighbouring bands averaged: one rounded hill, no spikes. */
      t = k / n * 0.94 + shift;
      x = w * k / n; y = h - 2 - (sample(list, t - 0.04) + 2 * sample(list, t) + sample(list, t + 0.04)) / 4 * (h - 4) * Math.sin(Math.min(1, Math.min(k, n - k) / 4) * Math.PI / 2); /* both ends run out to the line */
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
    var n = 36, u = w / 960, cx = w / 2, cy = h / 2, r0 = 344 * u, k, v, r1, s, c;
    ctx.beginPath();
    for (k = 0; k < n; k++) {
      v = sample(level, k / (n - 1));
      r1 = r0 + (4 + v * 64) * u; s = ringSin[k]; c = ringCos[k];
      ctx.moveTo(cx + s * r0, cy + c * r0); ctx.lineTo(cx + s * r1, cy + c * r1);
      ctx.moveTo(cx - s * r0, cy + c * r0); ctx.lineTo(cx - s * r1, cy + c * r1);
    }
    ctx.lineWidth = 6 * u; ctx.lineCap = 'round'; ctx.strokeStyle = '#ffffff'; ctx.stroke();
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
    if (style === 'vu') { vuDraw(); return; }
    if (!el) return;
    /* Dual and the vinyl ring draw at half size; the compositor's bilinear
     * scale-up softens their edges (the TV canvas does not antialias paths)
     * and the ring uploads a quarter of the pixels (0.9 instead of 3.7 MB a frame). */
    w = style === 'dual' ? 410 : style === 'vinyl' ? 480 : 820;
    h = style === 'dual' ? 36 : style === 'vinyl' ? 480 : 72;
    if (el.width !== w || el.height !== h) { el.width = w; el.height = h; }
    ctx = el.getContext('2d'); h = el.height;
    ctx.clearRect(0, 0, w, h);
    played = Math.round(Math.max(0, Math.min(1, api.progress())) * w);
    if (style === 'bars') bars(ctx, w, h, played);
    else if (style === 'dual') dual(ctx, w, h, played);
    else if (style === 'vinyl') ring(ctx, w, h);
  }
  function frame() {
    raf = 0;
    if (!wanted || style === 'elegant' || style === 'vu') return;
    var moving = settle();
    draw();
    if (style === 'vinyl' && spin()) moving = true;
    /* Silent or paused: redraw twice a second so the progress still advances. */
    /* 30 fps on a 60 Hz panel; the frame between is not even asked for. */
    if (moving) raf = setTimeout(function () { raf = nextFrame(frame); }, 20); else idle = setTimeout(function () { idle = 0; kick(); }, 500);
  }
  function kick() {
    if (style === 'vu') { if (!vuTimer && wanted) vuTimer = setTimeout(vuTick, 0); return; }
    if (!raf && !idle && wanted && style !== 'elegant') raf = nextFrame(frame);
  }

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
      var k, loudest = 0, v, gain;
      heardAt = Date.now();
      if (meter) meterShow(line.split('|')[1]);
      if (style === 'vu') {
        var tail = (line.split('|')[1] || '').split(',');
        for (k = 0; k < 2; k++) {
          vuDb[k] = tail.length >= 5 ? Number(tail[3 + k]) / 10 : -99;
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
    disc: disc,
    setStyle: function (name) { style = name; draw(); kick(); },
    setMeter: function (on) { meter = !!on; if (!meter) meterShow(''); },
    setColors: function (a, b) { colors = [a, b]; hills = {}; if (wanted) draw(); },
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
