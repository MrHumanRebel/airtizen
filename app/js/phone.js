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
    return JSON.stringify({ panels: panels, eq: eq ? { enabled: eq.enabled, preset: eq.preset, gains: eq.gains, mode: eq.mode } : null });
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
      request('POST', '/phone/page', xhr.responseText, function (ok) { pageSent = !!ok; done(!!ok); });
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
