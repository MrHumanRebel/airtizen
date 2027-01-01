/* Phone remote: the TV publishes its controls and the remote page to the
 * receiver's LAN interface and presses what a paired phone presses. The
 * pairing token travels only in the QR code (the URL fragment). */
(function (global) {
  'use strict';
  var BASE = 'http://127.0.0.1:45110';
  /* Panels a phone controls; np-controls is the Now Playing transport. */
  var PANELS = ['np-controls', 'eq-panel', 'codec-panel', 'lights-panel', 'receiver-panel', 'protocols-panel', 'settings-overlay'];
  var SKIP = /^(panel|rename|snapcast-save|mqtt-save|phone|phone-new|start|stop)$/;
  var on = false, token = '', sentUi = '', pollTimer = null, retryTimer = null, pageSent = false, onChange = null, last = null;

  function $(id) { return document.getElementById(id); }
  function request(method, path, body, cb) {
    var xhr = new XMLHttpRequest();
    xhr.open(method, BASE + path, true); xhr.timeout = 3000;
    xhr.setRequestHeader('X-AirTizen-Control', global.AirTizenControl ? global.AirTizenControl.header() : '1');
    xhr.onreadystatechange = function () {
      var result = null;
      if (xhr.readyState !== 4) return;
      try { result = xhr.status === 200 ? JSON.parse(xhr.responseText || '{}') : null; } catch (ignore) {}
      if (cb) cb(result);
    };
    xhr.send(body);
  }
  /* What a backup holds, and what each value may look like when it comes back.
   * Left out on purpose: the receiver's identity, the phone pairing, the private
   * key of the TV's certificate and the MQTT password (the file is plain text),
   * the last log and the probed Dolby/DTS type. */
  var FLAG = /^[01]$/, WORD = /^[a-z-]{1,20}$/, LIGHT = /^[01],(100|60|30),[0-7]$/;
  var SETTINGS = { eq: null, mqtt: null, receiverName: null, style: WORD, theme: WORD, fit: WORD, 'mirror-player': WORD, 'mirror-delay': /^\d{1,4}$/, transition: WORD, 'discovery-profile': WORD,
    meter: FLAG, burnin: FLAG, updates: FLAG, developer: FLAG, dlna: FLAG, lights: LIGHT, wled: LIGHT,
    snapcast: /^[01](,[\d.:]{7,21})?$/, output: /^(pcm|(ac3|dts)-[24]\.1)$/, 'output-tuning': /^\d{1,5},\d{2,3},(ms|m|fine)(,-?\d{1,5}){0,8}$/ };
  var reply = null, replyTimer = null;
  function parsed(value) { try { return JSON.parse(value); } catch (ignore) { return null; } }
  function validSetting(name, value) {
    var v;
    if (typeof value !== 'string' || value.length > 8192) return false;
    if (name === 'receiverName') return global.AirTizenValidName(value);
    if (SETTINGS[name]) return SETTINGS[name].test(value);
    v = parsed(value);
    return !!v && (name === 'eq' ? v.gains instanceof Array && v.gains.length === 32 : typeof v.on === 'boolean' && typeof v.broker === 'string');
  }
  function backup() {
    var out = {}, name, value, v;
    for (name in SETTINGS) {
      value = localStorage.getItem('airtizen.' + name);
      if (value === null || !validSetting(name, value)) continue;
      if (name === 'mqtt') { v = parsed(value); delete v.pass; value = JSON.stringify(v); }
      out[name] = value;
    }
    return out;
  }
  function write(values) {
    var name;
    for (name in SETTINGS) if (typeof values[name] === 'string') localStorage.setItem('airtizen.' + name, values[name]); else localStorage.removeItem('airtizen.' + name);
  }
  /* All or nothing: a wrong value changes no setting. What the file lacks goes back to its default. */
  function restore(values) {
    var name, old = {}, now = parsed(localStorage.getItem('airtizen.mqtt') || ''), mqtt, count = 0;
    if (!values || typeof values !== 'object') return { ok: false, error: 'file' };
    for (name in values) { if (!SETTINGS.hasOwnProperty(name) || !validSetting(name, values[name])) return { ok: false, error: 'file' }; count++; }
    if (!count) return { ok: false, error: 'file' };
    mqtt = values.mqtt && parsed(values.mqtt);
    if (mqtt) { mqtt.pass = now && now.broker === mqtt.broker && now.user === mqtt.user ? now.pass : ''; values.mqtt = JSON.stringify(mqtt); }
    for (name in SETTINGS) old[name] = localStorage.getItem('airtizen.' + name);
    try { write(values); } catch (full) { try { write(old); } catch (ignore) {} return { ok: false, error: 'storage' }; }
    /* Time for the phone to read the answer. Written once more: this page may have saved something since. */
    setTimeout(function () { try { write(values); } catch (ignore) {} global.location.reload(); }, 3000);
    return { ok: true, password: !!(mqtt && mqtt.on && mqtt.user && !mqtt.pass) };
  }
  /* One message from the phone: a speaker measurement to show, or a question with
   * an id; its answer travels with the next picture of the controls. */
  function message(m) {
    var eq = global.AirTizenEq;
    if (!m.id) { global.AirTizenTuning.plot(m); return; }
    try {
      if (m.backup) reply = { ok: true, version: $('app-version').textContent, settings: backup() };
      else if (m.settings) reply = restore(m.settings);
      else if (m.peq) reply = { ok: eq.importPoints(m.peq) };
      else reply = { ok: !!m.undo && eq.undoImport() };
    } catch (failed) { reply = { ok: false }; }
    reply.id = m.id; clearTimeout(replyTimer); replyTimer = setTimeout(function () { reply = null; }, 10000);
  }
  function save() {
    try { localStorage.setItem('airtizen.phone', on ? '1,' + token : '0'); } catch (ignore) {}
  }
  function newToken() {
    var bytes, out = '', i;
    if (!global.crypto || !global.crypto.getRandomValues) return '';
    bytes = new Uint8Array(16); global.crypto.getRandomValues(bytes);
    for (i = 0; i < 16; i++) out += (bytes[i] < 16 ? '0' : '') + bytes[i].toString(16);
    return out;
  }

  /* The controls as the TV shows them: label and pressed state, addressed by
   * panel and index among that panel's controls (hidden ones keep their index). */
  function buttons(root) {
    var all = root.getElementsByTagName('button'), out = [], i, name;
    for (i = 0; i < all.length; i++) { name = all[i].getAttribute('data-action'); if (name ? !SKIP.test(name) : all[i].getAttribute('data-tune')) out.push(all[i]); }
    return out;
  }
  function shown(el, root) {
    for (; el && el !== root.parentNode; el = el.parentNode) if (/(^|\s)hidden(\s|$)/.test(el.className || '') && el !== root) return false;
    return true;
  }
  /* The heading above a control, so the phone can group them as the TV does. */
  function section(el, root) {
    var heads = root.getElementsByTagName('h3'), out = '', i;
    for (i = 0; i < heads.length && heads[i].compareDocumentPosition(el) & 4; i++) out = heads[i].textContent;
    return out;
  }
  /* choice: one of several (style, codec); toggle: on or off; down/value/up: a stepper. */
  function kind(el) {
    var tune = el.getAttribute('data-tune'), action = el.getAttribute('data-action') || '', n = 0, i, sib = el.parentNode.children;
    if (tune) return /-down$/.test(action) ? 'down' : /-up$/.test(action) ? 'up' : el.id === tune + '-value' ? 'value' : 'step';
    if (!el.hasAttribute('aria-pressed')) return '';
    for (i = 0; i < sib.length; i++) if (sib[i].getAttribute('data-action') === action) n++;
    return n > 1 ? 'choice' : 'toggle';
  }
  function snapshot() {
    var panels = [], k, root, list, items, i, head, text;
    for (k = 0; k < PANELS.length; k++) {
      root = $(PANELS[k]); if (!root) continue;
      list = buttons(root); items = [];
      for (i = 0; i < list.length; i++) {
        if (!shown(list[i], root)) continue;
        text = (list[i].getAttribute('aria-label') || list[i].textContent || '').replace(/\s+/g, ' ').replace(/^ | $/g, '');
        items.push({ id: PANELS[k] + '.' + i, label: text, pressed: list[i].getAttribute('aria-pressed') === 'true',
          section: section(list[i], root), kind: kind(list[i]), disabled: !!list[i].disabled });
      }
      head = root.getElementsByTagName('h2')[0];
      panels.push({ id: PANELS[k], title: head ? head.textContent : 'Now playing', controls: items });
    }
    var eq = global.AirTizenEq && global.AirTizenEq.state();
    return JSON.stringify({ panels: panels, eq: eq ? { enabled: eq.enabled, preset: eq.preset, gains: eq.gains, mode: eq.mode } : null, reply: reply });
  }
  function press(id) {
    var band = /^eq\.(\d{1,2})\.(\d{1,3})$/.exec(id), dot = id.lastIndexOf('.'), root = $(id.slice(0, dot)), list, el;
    if (band) { if (global.AirTizenEq) global.AirTizenEq.setBand(Number(band[1]), Number(band[2]) - 120); return; }
    /* The phone's speaker alignment: its sweep on or off, and the delays (0.1 ms) and polarities it found. */
    var tune = /^tune\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.([0-3])$/.exec(id);
    if (tune) { global.AirTizenTuning.set(Number(tune[1]) * 100, Number(tune[2]) * 100, Number(tune[3]) * 100, Number(tune[4])); return; }
    if (/^sweep\.[01]$/.test(id)) { global.AirTizenTuning.sweep(id === 'sweep.1'); return; }
    if (!root || PANELS.indexOf(id.slice(0, dot)) < 0) return;
    list = buttons(root); el = list[Number(id.slice(dot + 1))];
    if (el && shown(el, root)) el.click();
  }
  function tick() {
    var ui;
    if (!on) return;
    request('GET', '/phone/pending', null, function (res) {
      var i;
      if (res && res.clicks) for (i = 0; i < res.clicks.length; i++) press(res.clicks[i]);
      /* A new sign-in code (too many wrong ones replace it): shown at once. */
      if (res && last && last.url && typeof res.code === 'string' && res.code !== last.code) { last.code = res.code; report(last); }
      if (res && res.plot) request('GET', '/phone/plot', null, function (m) { if (m) message(m); });
      /* Reading every control costs the TV's one page thread (which also feeds
       * Dolby/DTS): only while a phone looks, or once so the first look finds it. */
      if (!sentUi || (res && (res.active || res.clicks.length))) {
        ui = snapshot();
        if (ui !== sentUi) request('POST', '/phone/ui', ui, function (ok) { if (ok) sentUi = ui; });
      }
      pollTimer = setTimeout(tick, res && res.active ? 400 : 1500);
    });
  }
  function sendPage(done) {
    var xhr = new XMLHttpRequest();
    xhr.open('GET', 'remote.html', true);
    xhr.onreadystatechange = function () {
      if (xhr.readyState !== 4) return;
      if (!xhr.responseText) { done(false); return; }
      /* The plot is the same code on both screens. */
      var page = xhr.responseText.replace('/*PLOT*/', function () { return 'window.AirTizenPlot = ' + global.AirTizenPlot.toString() + ';'; });
      request('POST', '/phone/page', page, function (ok) { pageSent = !!ok; done(!!ok); });
    };
    xhr.send(null);
  }
  function report(state) { last = state; if (onChange) onChange(state); }
  function enable() {
    clearTimeout(retryTimer); clearTimeout(pollTimer);
    if (!token) token = newToken();
    if (!token) { on = false; report({ on: false, error: 'This TV cannot create a pairing code.' }); return; }
    on = true; save();
    /* HTTPS: the local CA the phone trusts stays the same across restarts, so it is kept here. */
    var kept = '';
    try { kept = localStorage.getItem('airtizen.tls') || ''; } catch (ignore) {}
    request('POST', '/phone/tls', kept, function (tls) {
      if (tls && tls.bundle && tls.bundle !== kept) { try { localStorage.setItem('airtizen.tls', tls.bundle); } catch (ignore2) {} }
      pair();
    });
  }
  function pair() {
    request('POST', '/phone/token/' + token, null, function (res) {
      /* The receiver may still be starting: try again. */
      if (!res || !res.address) { if (on) retryTimer = setTimeout(enable, 3000); report({ on: true, waiting: true }); return; }
      var finish = function () {
        sentUi = ''; tick();
        var origin = (res.scheme || 'http') + '://' + res.address + ':' + res.port;
        report({ on: true, lan: res.lan, base: origin + '/phone', url: origin + '/phone#' + token, code: res.code || '', ca: 'http://' + res.address + ':' + res.port + '/ca.crt' });
      };
      if (pageSent) finish(); else sendPage(function () { finish(); });
    });
  }
  /* A speaker measurement as Smaart shows one: kind 'phase' (degrees) or
   * 'level' (dB) over frequency. data: from remote.html's align(): 24 points
   * per octave from 40 Hz, null where there is too little sound to tell.
   * mark: the point under a finger, or -1. Uses nothing outside itself: the
   * phone's page gets this function's source. */
  global.AirTizenPlot = function (canvas, data, kind, mark) {
    var ratio = window.devicePixelRatio || 1, w = canvas.clientWidth, h = canvas.clientHeight, c = canvas.getContext('2d'), big = w > 700, font = big ? 18 : 11;
    var left = big ? 64 : 36, top = big ? 44 : 38, right = w - (big ? 16 : 8), bottom = h - (big ? 32 : 20), phase = kind === 'phase', high = phase ? 180 : 12, low = phase ? -180 : -24;
    /* Widest first: where curves lie on each other, as they should, each still shows. */
    var LINES = [['sum', 'Front + Sub', '#ffffff', 7], ['before', 'Sum before', 'rgba(255,255,255,.5)', 2], ['front', 'Front', '#3987e5', 5], ['sub', 'Sub', '#c98500', 2.5], ['rear', 'Rear', '#199e70', 2.5]];
    var set = data[kind], count = set.front.length, last = 40 * Math.pow(2, (count - 1) / 24), i, k, v, x, y, pen, old, list, at, label;
    function px(f) { return left + Math.log(f / 40) / Math.log(last / 40) * (right - left); }
    function py(value) { return top + (high - value) / (high - low) * (bottom - top); }
    function line(x1, y1, x2, y2) { c.beginPath(); c.moveTo(x1, y1); c.lineTo(x2, y2); c.stroke(); }
    canvas.width = Math.round(w * ratio); canvas.height = Math.round(h * ratio);
    c.scale(ratio, ratio); c.fillStyle = '#141416'; c.fillRect(0, 0, w, h);
    c.font = font + 'px -apple-system, BlinkMacSystemFont, sans-serif'; c.textBaseline = 'middle'; c.lineWidth = 1;
    list = phase ? [180, 90, 0, -90, -180] : [12, 6, 0, -6, -12, -18, -24];
    c.textAlign = 'right';
    for (i = 0; i < list.length; i++) { c.strokeStyle = list[i] ? 'rgba(255,255,255,.09)' : 'rgba(255,255,255,.28)'; line(left, py(list[i]), right, py(list[i])); c.fillStyle = 'rgba(235,235,245,.6)'; c.fillText((list[i] > 0 ? '+' : list[i] < 0 ? '−' : '') + Math.abs(list[i]) + (phase ? '°' : ''), left - 6, py(list[i])); }
    list = [63, 125, 250, 500, 1000, 2000, 4000]; c.textAlign = 'center'; c.strokeStyle = 'rgba(255,255,255,.09)';
    for (i = 0; i < list.length; i++) { line(px(list[i]), top, px(list[i]), bottom); c.fillText(list[i] < 1000 ? list[i] : list[i] / 1000 + 'k', px(list[i]), bottom + (big ? 18 : 11)); }
    /* The crossover, where the curves have to meet. */
    c.strokeStyle = 'rgba(255,255,255,.4)'; c.setLineDash([4, 4]); line(px(data.crossover), top, px(data.crossover), bottom); c.setLineDash([]);
    c.lineJoin = 'round'; at = left;
    c.save(); c.beginPath(); c.rect(left, top, right - left, bottom - top); c.clip();
    for (k = 0; k < LINES.length; k++) {
      if (!set[LINES[k][0]]) continue;
      c.strokeStyle = LINES[k][2]; c.lineWidth = LINES[k][3] * (big ? 1 : 0.7); c.setLineDash(LINES[k][0] === 'before' ? [6, 5] : []);
      c.beginPath(); pen = false; old = 0;
      for (i = 0; i < count; i++) {
        v = set[LINES[k][0]][i];
        if (typeof v !== 'number') { pen = false; continue; }
        x = px(40 * Math.pow(2, i / 24)); y = py(v);
        if (pen && !(phase && Math.abs(v - old) > 180)) c.lineTo(x, y); else c.moveTo(x, y); /* a phase curve wraps at 180 degrees */
        pen = true; old = v;
      }
      c.stroke();
    }
    c.setLineDash([]);
    if (mark >= 0) { c.strokeStyle = 'rgba(255,255,255,.7)'; c.lineWidth = 1; x = px(40 * Math.pow(2, mark / 24)); line(x, top, x, bottom); }
    c.restore();
    /* Title and legend; under a finger the values there. */
    c.textAlign = 'left'; c.fillStyle = 'rgba(235,235,245,.6)';
    label = phase ? 'Phase' : 'Level, dB'; if (mark >= 0) label = Math.round(40 * Math.pow(2, mark / 24)) + ' Hz';
    c.fillText(label, big ? left : 8, big ? 20 : 10); at = big ? left + c.measureText(label).width + 36 : 8; y = big ? 20 : 26;
    for (k = 0; k < LINES.length; k++) {
      if (!set[LINES[k][0]]) continue;
      label = LINES[k][1]; v = set[LINES[k][0]][mark];
      if (mark >= 0) label = LINES[k][1].replace('Front + Sub', 'Sum').replace('Sum before', 'Before') + ' ' + (typeof v === 'number' ? (phase ? v + '°' : v.toFixed(1)) : '–');
      c.strokeStyle = LINES[k][2]; c.lineWidth = LINES[k][3] * (big ? 1 : 0.7); c.setLineDash(LINES[k][0] === 'before' ? [4, 3] : []); line(at, y, at + (big ? 28 : 12), y); c.setLineDash([]);
      c.fillStyle = 'rgba(255,255,255,.88)'; at += big ? 38 : 16; c.fillText(label, at, y); at += c.measureText(label).width + (big ? 34 : 9);
    }
  };
  global.AirTizenPhone = {
    start: function (changed) {
      var saved = '';
      onChange = changed;
      try { saved = localStorage.getItem('airtizen.phone') || ''; } catch (ignore) {}
      if (/^1,[0-9a-f]{32}$/.test(saved)) { token = saved.slice(2); enable(); } else report({ on: false });
    },
    toggle: function () {
      if (on) { on = false; clearTimeout(pollTimer); clearTimeout(retryTimer); save(); request('POST', '/phone/token/0', null, null); report({ on: false }); }
      else enable();
    },
    /* A new code: phones paired before lose access. */
    renew: function () { token = newToken(); enable(); },
    isOn: function () { return on; }
  };
})(window);
