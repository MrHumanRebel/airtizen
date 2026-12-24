/* Now Playing visualizers. The receiver sends 32 band levels ~20 times a
 * second only while one is on screen; one canvas is drawn at 30 fps, and
 * nothing runs when it is hidden, silent or under the menu. The amplifier and
 * the record are drawn once; only needles and label move, as layers. ES5 only. */
(function (global) {
  'use strict';
  var BANDS = 32, target = [], level = [], soft = [], slow = [], i;
  var meter = false, meterDb = [-99, -99], meterHold = -99, meterAt = 0, meterText = '';
  var style = 'elegant', wanted = false, sent = null, sentAt = 0, heardAt = 0, raf = 0, idle = 0, odd = false;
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
  /* Faceplate 760x330: two meter windows 330x210. */
  /* Amplifier 760x340: top face 0-30 with the cover slot (11-21), front 30-300, feet.
   * Everything above VU_SPLIT is drawn behind the cover (#viz-amp-back), the rest in front. */
  var VU_W = 320, VU_H = 150, VU_X = [44, 396], VU_Y = 58, VU_TOP = 30, VU_FRONT = 300, VU_SPLIT = 16;
  function vuMeter(k) { var x0 = VU_X[k]; return { x0: x0, y0: VU_Y, cx: x0 + VU_W / 2, cy: VU_Y + 204, r: 172 }; }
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
    var k, i, m, g, a, x, y, rnd = random(), db, major, label;
    /* Top face in perspective: darker towards the back, a fine bright front edge. */
    g = ctx.createLinearGradient(0, 0, 0, VU_TOP); g.addColorStop(0, '#111113'); g.addColorStop(1, '#26262a');
    ctx.fillStyle = g; ctx.beginPath(); ctx.moveTo(30, 0); ctx.lineTo(w - 30, 0); ctx.quadraticCurveTo(w - 18, 0, w - 10, VU_TOP - 6);
    ctx.lineTo(w - 4, VU_TOP); ctx.lineTo(4, VU_TOP); ctx.lineTo(10, VU_TOP - 6); ctx.quadraticCurveTo(18, 0, 30, 0); ctx.closePath(); ctx.fill();
    /* Recessed slot: black inside, a lit lower lip. */
    g = ctx.createLinearGradient(0, 11, 0, 21); g.addColorStop(0, '#000'); g.addColorStop(0.6, '#050505'); g.addColorStop(1, '#1a1a1c');
    ctx.fillStyle = g; rounded(ctx, 140, 11, 480, 10, 5); ctx.fill();
    ctx.fillStyle = 'rgba(255,255,255,0.13)'; ctx.fillRect(146, 21, 468, 1);
    /* Front: dark anodised aluminium, fine horizontal brushing, light from above. */
    ctx.save(); ctx.beginPath(); ctx.moveTo(4, VU_TOP); ctx.lineTo(w - 4, VU_TOP); ctx.lineTo(w, VU_TOP + 6); ctx.lineTo(w, VU_FRONT - 18); ctx.quadraticCurveTo(w, VU_FRONT, w - 18, VU_FRONT);
    ctx.lineTo(18, VU_FRONT); ctx.quadraticCurveTo(0, VU_FRONT, 0, VU_FRONT - 18); ctx.lineTo(0, VU_TOP + 6); ctx.closePath(); ctx.clip();
    g = ctx.createLinearGradient(0, VU_TOP, 0, VU_FRONT); g.addColorStop(0, '#2c2c30'); g.addColorStop(0.35, '#1c1c1f'); g.addColorStop(1, '#0e0e10');
    ctx.fillStyle = g; ctx.fillRect(0, VU_TOP, w, VU_FRONT - VU_TOP);
    for (i = 0; i < 1400; i++) { y = VU_TOP + rnd() * (VU_FRONT - VU_TOP); x = rnd() * w * 0.6; ctx.fillStyle = rnd() < 0.5 ? 'rgba(255,255,255,' + (rnd() * 0.025).toFixed(3) + ')' : 'rgba(0,0,0,' + (rnd() * 0.08).toFixed(3) + ')'; ctx.fillRect(x, y, w * 0.4 + rnd() * w * 0.6, 1); }
    g = ctx.createLinearGradient(0, 0, w, 0); g.addColorStop(0, 'rgba(0,0,0,0.45)'); g.addColorStop(0.05, 'rgba(0,0,0,0)'); g.addColorStop(0.95, 'rgba(0,0,0,0)'); g.addColorStop(1, 'rgba(0,0,0,0.45)');
    ctx.fillStyle = g; ctx.fillRect(0, VU_TOP, w, VU_FRONT - VU_TOP);
    ctx.restore();
    g = ctx.createLinearGradient(0, 0, w, 0); g.addColorStop(0, 'rgba(255,255,255,0.04)'); g.addColorStop(0.5, 'rgba(255,255,255,0.28)'); g.addColorStop(1, 'rgba(255,255,255,0.04)');
    ctx.fillStyle = g; ctx.fillRect(4, VU_TOP, w - 8, 1); /* the chamfer catches the light */
    ctx.fillStyle = 'rgba(0,0,0,0.5)'; ctx.fillRect(4, VU_TOP + 1, w - 8, 0.7);
    /* A milled line around the plate, and the four screws that hold it. */
    ctx.lineWidth = 1; ctx.strokeStyle = 'rgba(0,0,0,0.55)'; rounded(ctx, 8.5, VU_TOP + 7.5, w - 17, VU_FRONT - VU_TOP - 15, 12); ctx.stroke();
    ctx.strokeStyle = 'rgba(255,255,255,0.07)'; rounded(ctx, 9.5, VU_TOP + 8.5, w - 19, VU_FRONT - VU_TOP - 17, 11); ctx.stroke();
    screw(ctx, 22, VU_TOP + 21, 0.3); screw(ctx, w - 22, VU_TOP + 21, 0.9); screw(ctx, 22, VU_FRONT - 21, 0.7); screw(ctx, w - 22, VU_FRONT - 21, 0.1);
    for (k = 0; k < 2; k++) {
      m = vuMeter(k);
      /* Recessed window: dark bezel, shadow on top, a hairline of light below. */
      rounded(ctx, m.x0 - 7, m.y0 - 7, VU_W + 14, VU_H + 14, 12); ctx.fillStyle = '#070708'; ctx.fill();
      /* The bezel's bevel: dark above, light below, and a thin polished inner frame. */
      g = ctx.createLinearGradient(0, m.y0 - 8, 0, m.y0 + VU_H + 8); g.addColorStop(0, 'rgba(0,0,0,0.9)'); g.addColorStop(0.5, 'rgba(255,255,255,0.07)'); g.addColorStop(1, 'rgba(255,255,255,0.3)');
      ctx.strokeStyle = g; ctx.lineWidth = 1.2; rounded(ctx, m.x0 - 7.5, m.y0 - 7.5, VU_W + 15, VU_H + 15, 12); ctx.stroke();
      g = ctx.createLinearGradient(m.x0, m.y0, m.x0 + VU_W, m.y0 + VU_H); g.addColorStop(0, '#6a6a6f'); g.addColorStop(0.3, '#2a2a2c'); g.addColorStop(0.7, '#38383b'); g.addColorStop(1, '#7a7a80');
      ctx.strokeStyle = g; ctx.lineWidth = 1.5; rounded(ctx, m.x0 - 1.5, m.y0 - 1.5, VU_W + 3, VU_H + 3, 8); ctx.stroke();
      ctx.save(); rounded(ctx, m.x0, m.y0, VU_W, VU_H, 7); ctx.clip();
      /* Smoked glass: the cover's colours behind the amplifier show through, dark enough for the scale. */
      ctx.clearRect(m.x0, m.y0, VU_W, VU_H);
      g = ctx.createRadialGradient(m.cx, m.y0 + VU_H * 0.95, 10, m.cx, m.y0 + VU_H * 0.7, VU_W * 0.62);
      g.addColorStop(0, 'rgba(10,10,13,0.36)'); g.addColorStop(0.5, 'rgba(10,10,13,0.48)'); g.addColorStop(1, 'rgba(6,6,8,0.72)');
      ctx.fillStyle = g; ctx.fillRect(m.x0, m.y0, VU_W, VU_H);
      ctx.lineCap = 'butt';
      /* Mirror band under the scale, as on laboratory meters, and a second scale in percent of 0 VU. */
      g = ctx.createLinearGradient(m.x0, 0, m.x0 + VU_W, 0); g.addColorStop(0, 'rgba(210,205,195,0.10)'); g.addColorStop(0.45, 'rgba(235,230,220,0.34)'); g.addColorStop(1, 'rgba(210,205,195,0.10)');
      ctx.lineWidth = 5; ctx.strokeStyle = g; ctx.beginPath(); ctx.arc(m.cx, m.cy, m.r - 6, vuAngle(0), vuAngle(1)); ctx.stroke();
      ctx.lineWidth = 0.8; ctx.strokeStyle = 'rgba(236,227,207,0.5)'; ctx.beginPath(); ctx.arc(m.cx, m.cy, m.r - 14, vuAngle(0), vuAngle(VU_MARKS[7][1])); ctx.stroke();
      ctx.font = '400 9px Dial, Helvetica, sans-serif'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle'; ctx.fillStyle = 'rgba(236,227,207,0.6)';
      for (i = 0; i <= 10; i++) {
        label = i === 1 || i === 2 || i === 4 || i === 6 || i === 10; y = label ? 5 : 3;
        a = vuAngle(i ? vuDeflection(20 * Math.log(i / 10) / Math.LN10) : 0);
        ctx.beginPath(); ctx.moveTo(m.cx + Math.cos(a) * (m.r - 14), m.cy + Math.sin(a) * (m.r - 14)); ctx.lineTo(m.cx + Math.cos(a) * (m.r - 14 - y), m.cy + Math.sin(a) * (m.r - 14 - y)); ctx.stroke();
        if (label) ctx.fillText(i * 10, m.cx + Math.cos(a) * (m.r - 26), m.cy + Math.sin(a) * (m.r - 26));
      }
      ctx.lineWidth = 1.4; ctx.strokeStyle = '#ece3cf'; ctx.beginPath(); ctx.arc(m.cx, m.cy, m.r, vuAngle(0), vuAngle(VU_MARKS[7][1])); ctx.stroke();
      ctx.lineWidth = 5; ctx.strokeStyle = '#e0412a'; ctx.beginPath(); ctx.arc(m.cx, m.cy, m.r + 2.5, vuAngle(VU_MARKS[7][1]), vuAngle(1)); ctx.stroke();
      for (db = -40; db <= 4; db++) {
        major = db % 4 === 0; if (!major && (db > 0 || (db < -20 && db % 2))) continue;
        a = vuAngle(vuDeflection(db));
        ctx.strokeStyle = db > 0 ? '#e0412a' : '#ece3cf'; ctx.lineWidth = major ? 1.6 : 0.9;
        ctx.beginPath(); ctx.moveTo(m.cx + Math.cos(a) * (m.r + 1), m.cy + Math.sin(a) * (m.r + 1));
        ctx.lineTo(m.cx + Math.cos(a) * (m.r + (major ? 11 : 6)), m.cy + Math.sin(a) * (m.r + (major ? 11 : 6))); ctx.stroke();
      }
      ctx.font = '400 14px Dial, Helvetica, sans-serif'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
      for (i = 0; i < VU_MARKS.length; i++) {
        a = vuAngle(VU_MARKS[i][1]); label = VU_MARKS[i][0];
        ctx.fillStyle = label >= 0 ? '#ff5a3c' : '#ece3cf';
        ctx.fillText((label > 0 ? '+' : label < 0 ? '\u2212' : '') + Math.abs(label), m.cx + Math.cos(a) * (m.r + 22), m.cy + Math.sin(a) * (m.r + 22));
      }
      ctx.fillStyle = '#ece3cf'; ctx.font = '400 16px Dial, Helvetica, sans-serif'; ctx.fillText('RMS', m.cx, m.y0 + 104);
      ctx.fillStyle = 'rgba(236,227,207,0.7)'; ctx.font = '400 11px Dial, Helvetica, sans-serif'; ctx.fillText('+3 dB (AES-17)', m.cx, m.y0 + 121);
      ctx.restore();
    }
    /* Engraved legend with hairline dividers. */
    ctx.textBaseline = 'middle'; ctx.strokeStyle = 'rgba(255,255,255,0.13)'; ctx.lineWidth = 1;
    [250, 497, 619].forEach(function (lx) { ctx.beginPath(); ctx.moveTo(lx + 0.5, 236); ctx.lineTo(lx + 0.5, 276); ctx.stroke(); });
    ctx.fillStyle = 'rgba(0,0,0,0.8)'; ctx.font = '400 24px Dial, Helvetica, sans-serif'; spaced(ctx, 'AirTizen', 62, 255, 2.5); /* engraved: shadow above */
    ctx.fillStyle = 'rgba(255,255,255,0.82)'; ctx.font = '400 24px Dial, Helvetica, sans-serif'; spaced(ctx, 'AirTizen', 62, 256, 2.5);
    ctx.fillStyle = 'rgba(255,255,255,0.55)'; ctx.font = '400 12px Dial, Helvetica, sans-serif'; spaced(ctx, 'STEREO VU METER', 286, 256, 3);
    ctx.textAlign = 'center'; ctx.fillStyle = 'rgba(255,255,255,0.55)';
    ctx.fillText('LEFT', 558, 245); ctx.fillText('RIGHT', 680, 245);
    /* Round metal feet and a soft contact shadow (no glow). */
    for (k = 0; k < 2; k++) {
      x = k ? w - 120 : 120;
      g = ctx.createRadialGradient(x, VU_FRONT + 4, 4, x, VU_FRONT + 4, 70); g.addColorStop(0, 'rgba(0,0,0,0.6)'); g.addColorStop(1, 'rgba(0,0,0,0)');
      ctx.fillStyle = g; ctx.fillRect(x - 80, VU_FRONT, 160, h - VU_FRONT);
      g = ctx.createLinearGradient(x - 46, 0, x + 46, 0); g.addColorStop(0, '#0c0c0d'); g.addColorStop(0.35, '#3a3a3e'); g.addColorStop(0.6, '#2a2a2d'); g.addColorStop(1, '#0c0c0d');
      ctx.fillStyle = g; rounded(ctx, x - 46, VU_FRONT, 92, 16, 8); ctx.fill();
      ctx.fillStyle = 'rgba(0,0,0,0.6)'; ctx.fillRect(x - 46, VU_FRONT, 92, 2);
      g = ctx.createLinearGradient(x - 46, 0, x + 46, 0); g.addColorStop(0, 'rgba(255,255,255,0.05)'); g.addColorStop(0.35, 'rgba(255,255,255,0.45)'); g.addColorStop(1, 'rgba(255,255,255,0.05)');
      ctx.fillStyle = g; ctx.fillRect(x - 45, VU_FRONT + 6, 90, 1.2); /* polished ring */
    }
  }
  /* One small power tube standing on the top face. */
  function vuTubePaint(ctx, w, h) {
    var g, k, size = 0.66, x = w / 2 / size, y = (h - 3) / size;
    ctx.scale(size, size);
    function across(half, stops) { var c = ctx.createLinearGradient(x - half, 0, x + half, 0), i; for (i = 0; i < stops.length; i += 2) c.addColorStop(stops[i], stops[i + 1]); return c; }
    function oval(cy, rx, ry, fill) { ctx.save(); ctx.translate(x, cy); ctx.scale(1, ry / rx); ctx.beginPath(); ctx.arc(0, 0, rx, 0, 7); ctx.restore(); ctx.fillStyle = fill; ctx.fill(); }
    function warm(cy, r, alpha) { var c = ctx.createRadialGradient(x, cy, 0, x, cy, r); c.addColorStop(0, 'rgba(255,196,110,' + alpha + ')'); c.addColorStop(0.35, 'rgba(255,132,40,' + alpha * 0.55 + ')'); c.addColorStop(1, 'rgba(255,100,20,0)'); ctx.fillStyle = c; ctx.fillRect(x - r, cy - r, 2 * r, 2 * r); }
    function envelope() {
      ctx.beginPath(); ctx.moveTo(x - 14, y - 22); ctx.bezierCurveTo(x - 15, y - 34, x - 22, y - 36, x - 22, y - 52); ctx.lineTo(x - 22, y - 92);
      ctx.bezierCurveTo(x - 22, y - 112, x - 12, y - 113, x - 10, y - 122); ctx.quadraticCurveTo(x - 7, y - 131, x, y - 131); ctx.quadraticCurveTo(x + 7, y - 131, x + 10, y - 122);
      ctx.bezierCurveTo(x + 12, y - 113, x + 22, y - 112, x + 22, y - 92); ctx.lineTo(x + 22, y - 52); ctx.bezierCurveTo(x + 22, y - 36, x + 15, y - 34, x + 14, y - 22); ctx.closePath();
    }
    /* Socket: shadow, brass ring, ceramic. */
    oval(y - 1, 26, 6, 'rgba(0,0,0,0.6)'); oval(y - 3, 23, 5, across(23, [0, '#4a3a20', 0.3, '#d9b777', 0.6, '#8a6d3c', 1, '#3b2e1a'])); oval(y - 4, 20, 4, '#0b0b0c');
    /* Bakelite base with a brass collar. */
    ctx.fillStyle = across(16, [0, '#070708', 0.28, '#47474b', 0.5, '#1b1b1d', 1, '#050506']); ctx.beginPath(); ctx.moveTo(x - 16, y - 24); ctx.lineTo(x + 16, y - 24); ctx.lineTo(x + 16, y - 6); ctx.quadraticCurveTo(x, y - 1, x - 16, y - 6); ctx.closePath(); ctx.fill();
    ctx.save(); envelope(); ctx.clip();
    ctx.fillStyle = across(22, [0, 'rgba(18,18,22,0.62)', 0.5, 'rgba(18,18,22,0.34)', 1, 'rgba(18,18,22,0.68)']); ctx.fillRect(x - 24, y - 132, 48, 112);
    warm(y - 34, 24, 0.38); warm(y - 99, 20, 0.32);
    /* Support rods, anode with its ribs and wings, the heater seen through the slot. */
    ctx.fillStyle = '#8d8d92'; ctx.fillRect(x - 9, y - 106, 1.2, 84); ctx.fillRect(x + 8, y - 106, 1.2, 84);
    ctx.fillStyle = across(16, [0, '#1a1a1d', 0.18, '#5c5c62', 0.3, '#2b2b2f', 0.5, '#45454a', 0.7, '#26262a', 0.85, '#4b4b50', 1, '#141416']); ctx.fillRect(x - 16, y - 92, 32, 50);
    for (k = 0; k < 6; k++) { ctx.fillStyle = 'rgba(0,0,0,0.4)'; ctx.fillRect(x - 16, y - 87 + k * 8, 32, 1); ctx.fillStyle = 'rgba(255,255,255,0.1)'; ctx.fillRect(x - 16, y - 86 + k * 8, 32, 0.7); }
    ctx.fillStyle = '#0a0705'; ctx.fillRect(x - 2.5, y - 89, 5, 44);
    g = ctx.createLinearGradient(0, y - 89, 0, y - 45); g.addColorStop(0, '#e89a4a'); g.addColorStop(0.5, '#c4611c'); g.addColorStop(1, '#e89a4a'); ctx.fillStyle = g; ctx.fillRect(x - 0.9, y - 89, 1.8, 44);
    /* Mica spacers and the glowing heater ends. */
    oval(y - 94, 18, 2.6, 'rgba(222,214,196,0.5)'); oval(y - 40, 18, 2.6, 'rgba(222,214,196,0.45)');
    ctx.fillStyle = '#f0bd78'; ctx.fillRect(x - 3.5, y - 100, 7, 1.6); ctx.fillRect(x - 3.5, y - 36, 7, 1.6);
    /* The silver getter inside the dome. */
    g = ctx.createLinearGradient(0, y - 131, 0, y - 104); g.addColorStop(0, 'rgba(214,218,226,0.85)'); g.addColorStop(0.45, 'rgba(120,124,134,0.6)'); g.addColorStop(1, 'rgba(60,62,70,0)'); ctx.fillStyle = g; ctx.fillRect(x - 24, y - 132, 48, 30);
    /* Reflections on the glass. */
    ctx.fillStyle = across(22, [0, 'rgba(255,255,255,0.04)', 0.1, 'rgba(255,255,255,0.42)', 0.2, 'rgba(255,255,255,0.05)', 0.86, 'rgba(255,255,255,0)', 0.93, 'rgba(255,255,255,0.2)', 1, 'rgba(255,255,255,0.03)']); ctx.fillRect(x - 24, y - 132, 48, 110);
    ctx.restore();
    g = ctx.createLinearGradient(0, y - 131, 0, y - 22); g.addColorStop(0, 'rgba(255,255,255,0.55)'); g.addColorStop(0.4, 'rgba(255,255,255,0.22)'); g.addColorStop(1, 'rgba(255,255,255,0.12)'); ctx.strokeStyle = g; ctx.lineWidth = 0.9; envelope(); ctx.stroke();
    ctx.fillStyle = across(16.5, [0, '#4a3a20', 0.28, '#e6c68a', 0.55, '#94753f', 1, '#33270f']); ctx.fillRect(x - 16.5, y - 25, 33, 3.4);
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
    var cx = w / 2, tip = h - 178;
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
    still(amp, 760, 340, vuPaint);
    back.getContext('2d').drawImage(amp, 0, 0, 760, VU_SPLIT, 0, 0, 760, VU_SPLIT); amp.getContext('2d').clearRect(0, 0, 760, VU_SPLIT);
    for (k = 0; k < 2; k++) { still(document.getElementById('vu-tube-' + k), 60, 94, vuTubePaint); still(document.getElementById('vu-needle-' + k), 24, 190, vuNeedlePaint); still(document.getElementById('vu-glass-' + k), VU_W, VU_H, vuGlassPaint); }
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
      txt = 'PEAK  ' + vuText(vuHold[k]) + ' dB'; el = document.getElementById('vu-peak-' + k);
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
    odd = !odd;
    if (odd) { raf = nextFrame(frame); return; } /* 30 fps on a 60 Hz panel */
    var moving = settle();
    draw();
    if (style === 'vinyl' && spin()) moving = true;
    /* Silent or paused: redraw twice a second so the progress still advances. */
    if (moving) raf = nextFrame(frame); else idle = setTimeout(function () { idle = 0; kick(); }, 500);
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
      var k, raw = [], loudest = 0, v, gain;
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
