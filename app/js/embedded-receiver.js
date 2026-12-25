/* Start the native receiver shipped inside this WGT; no separate ServiceApp. */
(function (global) {
  'use strict';
  var state = { phase: 'host', error: '' }, module, token = '';
  global.AirTizenControl = {
    header: function () { return token || '1'; },
    authorize: function (xhr) { if (token) xhr.setRequestHeader('X-AirTizen-Control', token); },
    url: function (value) { return token ? value + (value.indexOf('?') === -1 ? '?' : '&') + 'token=' + token : value; }
  };
  function fail(message) { state.phase = 'failed'; state.error = message; }
  function validIp(ip) {
    var pieces = String(ip || '').split('.'), i;
    if (pieces.length !== 4) return false;
    for (i = 0; i < 4; i++) if (!/^\d{1,3}$/.test(pieces[i]) || Number(pieces[i]) > 255) return false;
    return Number(pieces[0]) > 0 && Number(pieces[0]) !== 127 && Number(pieces[0]) < 224;
  }
  function networkIdentity(value) {
    var mac = String(value || '').replace(/[:-]/g, '').toUpperCase();
    if (!/^[0-9A-F]{12}$/.test(mac) || mac === '000000000000' || (parseInt(mac.slice(0, 2), 16) & 1)) return '';
    return mac;
  }
  function identity(network) {
    var saved, bytes = new Uint8Array(6), i, result = networkIdentity(network.macAddress), stable = !!result;
    try { saved = localStorage.getItem('airtizen.receiverId'); } catch (ignore) {}
    if (/^[0-9A-F]{12}$/.test(saved || '')) return saved;
    if (!result) {
      if (global.crypto && global.crypto.getRandomValues) global.crypto.getRandomValues(bytes);
      else for (i = 0; i < 6; i++) bytes[i] = Math.floor(Math.random() * 256);
      bytes[0] = (bytes[0] | 2) & 254; /* Local unicast identity, not an authentication key. */
      for (i = 0; i < bytes.length; i++) result += ('0' + bytes[i].toString(16)).slice(-2).toUpperCase();
    }
    try {
      localStorage.setItem('airtizen.receiverId', result);
      stable = stable || localStorage.getItem('airtizen.receiverId') === result;
    } catch (ignore2) {}
    if (!stable) { fail('Receiver identity cannot be saved and the TV did not provide a network MAC address.'); return ''; }
    return result;
  }
  /* Receiver name chosen in Settings (printable ASCII, no dots, 1-48 chars). */
  function savedName() {
    var name;
    try { name = localStorage.getItem('airtizen.receiverName'); } catch (ignore) {}
    return name && /^[\x20-\x2d\x2f-\x7e]{1,48}$/.test(name) && !/^ | $/.test(name) ? name : 'AirTizen TV';
  }
  global.AirTizenValidName = function (name) { return /^[\x20-\x2d\x2f-\x7e]{1,48}$/.test(name) && !/^ | $/.test(name); };
  function launch(network) {
    var random = new Uint8Array(32), index, receiverId = identity(network);
    if (!receiverId) return;
    if (!global.crypto || !global.crypto.getRandomValues) { fail('Secure random generation is unavailable on this TV.'); return; }
    try { global.crypto.getRandomValues(random); }
    catch (error) { fail('Secure receiver initialization failed.'); return; }
    for (index = 0; index < random.length; index++) token += ('0' + random[index].toString(16)).slice(-2);
    var container = document.createElement('div');
    container.id = 'receiver-module'; container.style.position = 'absolute';
    container.style.width = '1px'; container.style.height = '1px';
    container.addEventListener('load', function () { state.phase = 'loaded'; }, true);
    container.addEventListener('error', function () { fail('The bundled native receiver could not load: ' + (module.lastError || 'NaCl unavailable')); }, true);
    container.addEventListener('crash', function () { fail('The bundled native receiver stopped unexpectedly.'); if (global.AirTizenBridge) global.AirTizenBridge.restart('the receiver crashed'); }, true);
    /* Status pushed by the receiver when something changes (replaces polling). */
    container.addEventListener('message', function (event) {
      var data = event.data;
      if (typeof data === 'string' && data.indexOf('airtizen-levels:') === 0) { if (global.AirTizenViz) global.AirTizenViz.levels(data.slice(16)); return; }
      if (typeof data !== 'string' || data.indexOf('airtizen-status') !== 0 || !global.AirTizenBridge) return;
      global.AirTizenBridge.push(data === 'airtizen-status-same' ? null : data.slice(16));
    }, true);
    module = document.createElement('embed');
    module.setAttribute('type', 'application/x-nacl'); module.setAttribute('src', 'receiver/receiver.nmf');
    module.setAttribute('width', '1'); module.setAttribute('height', '1');
    module.setAttribute('receiver-token', token);
    module.setAttribute('receiver-ip', network.ipAddress); module.setAttribute('receiver-id', receiverId);
    module.setAttribute('receiver-name', savedName());
    if (global.AirTizenPlatform && global.AirTizenPlatform.softwareVideo) module.setAttribute('receiver-software-video', '1');
    state.phase = 'loading'; container.appendChild(module); document.body.appendChild(container);
  }
  function start() {
    var names = ['ETHERNET_NETWORK', 'WIFI_NETWORK'];
    if (!global.tizen || !global.tizen.systeminfo) return;
    state.phase = 'network';
    function query(index) {
      var finished = false, timer;
      if (index === names.length) { fail('No active TV IPv4 network. Connect the TV to the same LAN as your Apple device.'); return; }
      function next(data) {
        if (finished) return; finished = true; clearTimeout(timer);
        if (data && validIp(data.ipAddress)) launch(data); else query(index + 1);
      }
      timer = setTimeout(function () { next(null); }, 2500);
      try { global.tizen.systeminfo.getPropertyValue(names[index], next, function () { next(null); }); }
      catch (error) { next(null); }
    }
    query(0);
  }
  global.AirTizenEmbedded = state;
  document.addEventListener('DOMContentLoaded', start, false);
})(window);
