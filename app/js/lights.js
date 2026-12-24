/* The playing album's main colours on a Govee or WLED light in the room. Only
 * while music plays: never during mirroring, video or photos. ES5 only. */
(function (global) {
  'use strict';
  function $(id) { return document.getElementById(id); }
  function text(id, value) { var el = $(id); if (el && el.textContent !== value) el.textContent = value; }
  function hex(v) { v = Math.max(0, Math.min(255, Math.round(v))); return (v < 16 ? '0' : '') + v.toString(16); }

  /* Up to four main hues by how much of the cover they colour, brought to full
   * brightness: a lamp shows a hue, darkness is only less light. */
  function mainColors(data) {
    var bins = [], i, k, r, g, b, max, min, chroma, h, total = 0, out = [], bin, best, near, gap, scale, floor;
    for (i = 0; i < 24; i++) bins.push({ w: 0, r: 0, g: 0, b: 0, i: i });
    for (i = 0; i < data.length; i += 4) {
      r = data[i]; g = data[i + 1]; b = data[i + 2]; max = Math.max(r, g, b); min = Math.min(r, g, b); chroma = max - min;
      if (chroma < 28 || max < 40) continue;
      h = max === r ? ((g - b) / chroma + 6) % 6 : max === g ? (b - r) / chroma + 2 : (r - g) / chroma + 4;
      bin = bins[Math.floor(h * 4) % 24]; chroma = chroma / 255;
      bin.w += chroma; bin.r += r * chroma; bin.g += g * chroma; bin.b += b * chroma; total += chroma;
    }
    if (total < data.length / 4 * 0.02) return ['ffc48a']; /* black and white cover: warm white */
    bins.sort(function (x, y) { return y.w - x.w; });
    for (i = 0; i < bins.length && out.length < 4; i++) {
      best = bins[i]; near = false;
      if (best.w < bins[0].w * 0.12) break;
      for (k = 0; k < out.length; k++) { gap = Math.abs(out[k].i - best.i); if (Math.min(gap, 24 - gap) < 3) near = true; }
      if (!near) out.push(best);
    }
    return out.map(function (c) {
      r = c.r / c.w; g = c.g / c.w; b = c.b / c.w;
      min = Math.min(r, g, b); floor = min * 0.75; /* LEDs wash out: take most of the white part away */
      scale = 255 / (Math.max(r, g, b) - floor);
      return hex((r - floor) * scale) + hex((g - floor) * scale) + hex((b - floor) * scale);
    });
  }
  /* One room light: cfg.id prefixes its buttons, cfg.path is its receiver API. */
  function make(cfg) {
  var on = false, brightness = 100, light = 0, palette = [], music = false, connected = false;
  var steady = 0, quiet = 0, sent = '', failures = 0, open = false, info = null, busy = 0;
  function cover(img) {
    var c = document.createElement('canvas');
    c.width = c.height = 48;
    try { c.getContext('2d').drawImage(img, 0, 0, 48, 48); palette = mainColors(c.getContext('2d').getImageData(0, 0, 48, 48).data); } catch (ignore) { return; }
    tick(true);
  }

  function wanted() {
    var mode = 0;
    if (on && !document.hidden) {
      if (palette.length && (steady >= 2 || (showing() && music))) mode = 2;
      else if (palette.length && showing() && connected && quiet < 15) mode = 2; /* a pause or a track change */
      else if (open) mode = 1;
    }
    return mode + ',' + brightness + ',' + light + (mode === 2 ? ',' + palette.join(',') : '');
  }
  function showing() { return sent.charAt(0) === '2'; }
  function describe() {
    var s = info && info.state, name = info && info.model ? info.model : cfg.label;
    if (!on) return cfg.hint;
    if (s === 'none') return cfg.missing;
    if (s === 'ready') return name + ' is ready. Play music to see its colours.';
    if (s === 'showing') return name + ' is showing the album colours.';
    if (s === 'off') return name + ' is switched off. Switch it on in ' + cfg.app + '; AirTizen leaves it off.';
    return 'Looking for lights…';
  }
  function render() {
    var id = cfg.id, many = !!(on && info && info.lights > 1), b = $(id + '-pick');
    if (!$(id + '-toggle')) return;
    text(id + '-toggle', cfg.label + ': ' + (on ? 'On' : 'Off'));
    $(id + '-toggle').setAttribute('aria-pressed', on ? 'true' : 'false');
    text(id + '-brightness', 'Brightness: ' + brightness + '%');
    $(id + '-brightness').className = on ? '' : 'hidden';
    $(id + '-note').className = on ? 'muted' : 'muted hidden';
    if (many) text(id + '-pick', 'Light: ' + info.model + ' (' + (info.light + 1) + ' of ' + info.lights + ')');
    b.className = many ? '' : 'hidden';
    text(id + '-note', describe());
  }
  function send(value) {
    var id, now = Date.now();
    /* An answer can get lost when the TV suspends the app in the middle. */
    if ((busy && now >= busy && now - busy < 5000) || !global.AirTizenBridge) return;
    id = busy = now;
    global.AirTizenBridge.lights(value, function (res) {
      if (busy === id) busy = 0;
      if (res && res.ok) { if (value !== null) sent = value; failures = 0; info = res; }
      else if (++failures > 3) info = null;
      render();
    }, cfg.path);
  }
  function tick(now) {
    var value;
    if (now !== true) { steady = music ? steady + 1 : 0; quiet = music ? 0 : quiet + 1; }
    value = wanted();
    if (value !== sent && !(sent === '' && value.charAt(0) === '0')) send(value);
    else if (on && open) send(null); /* status for the settings panel */
  }
  function save() { try { global.localStorage.setItem(cfg.key, (on ? 1 : 0) + ',' + brightness + ',' + light); } catch (ignore) {} }
  function changed() { save(); render(); tick(true); }
  return {
    init: function () {
      var saved, self = this;
      try { saved = /^([01]),(100|60|30),([0-7])$/.exec(global.localStorage.getItem(cfg.key) || ''); } catch (ignore) {}
      if (saved) { on = saved[1] === '1'; brightness = Number(saved[2]); light = Number(saved[3]); }
      render(); setInterval(tick, 1000);
      /* Leaving the app: give the light back. */
      document.addEventListener('visibilitychange', function () { if (document.hidden) self.release(); else { busy = 0; sent = '?'; tick(true); } }, false);
    },
    /* playing: music plays and nothing else is on screen. */
    update: function (playing, isConnected, musicScreen) {
      var stop = !playing && !isConnected && showing();
      music = playing; connected = isConnected;
      if (!musicScreen) palette = []; /* the cover is read again when it returns */
      if (stop) tick(true);
    },
    cover: cover,
    release: function () { steady = 0; quiet = 99; music = false; if (sent && sent.charAt(0) !== '0') { busy = 0; send('0,' + brightness + ',' + light); } },
    panel: function (shown) { if (open === shown) return; open = shown; tick(true); },
    toggle: function () { on = !on; info = null; changed(); },
    nextBrightness: function () { brightness = brightness === 100 ? 60 : brightness === 60 ? 30 : 100; changed(); },
    nextLight: function () { if (info && info.lights > 1) { light = (info.light + 1) % info.lights; changed(); } },
    isOn: function () { return on; },
    mainColors: mainColors
  };
  }
  global.AirTizenLights = make({ id: 'lights', label: 'Govee light', path: '/lights', key: 'airtizen.lights', app: 'the Govee Home app',
    hint: 'Shows the main colours of the album while music plays. Turn on LAN Control for the light in the Govee Home app.',
    missing: 'No light found. Turn on LAN Control in the Govee Home app and use the same network as the TV.' });
  global.AirTizenWled = make({ id: 'wled', label: 'WLED light', path: '/wled', key: 'airtizen.wled', app: 'WLED',
    hint: 'Shows the main colours of the album while music plays, on a WLED light on the same network.',
    missing: 'No WLED light found. It must be on the same network as the TV, with mDNS (on by default in WLED).' });
})(window);
