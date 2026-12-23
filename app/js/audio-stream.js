/* Dolby Digital / DTS music through the TV's own media player. The receiver
 * encodes the music as fragmented MP4 (/audio/...); played through Media
 * Source Extensions, the TV sends it to the optical / HDMI ARC output as a
 * bitstream when its Digital Output Audio Format is Dolby Digital, DTS or
 * Auto, and decodes it itself for its speakers. */
(function (global) {
  'use strict';
  var MIMES = {
    ac3: ['audio/mp4; codecs="ac-3"', 'audio/mp4; codecs="mp4a.a5"'],
    dts: ['audio/mp4; codecs="mp4a.a9"', 'audio/mp4; codecs="dtsc"']
  };
  var base = 'http://127.0.0.1:45110', audio, media, source, url, timer, epoch = 0, generation = -1, next = 0;
  var stopped = true, active = false, mime = '', lastError = '';
  function log(message) { if (global.AirTizenBridge) global.AirTizenBridge.log(message); }
  function pick(codec) {
    var list = MIMES[codec] || [], i;
    if (!global.MediaSource || !global.MediaSource.isTypeSupported) return '';
    for (i = 0; i < list.length; i++) if (global.MediaSource.isTypeSupported(list[i])) return list[i];
    return '';
  }
  function schedule(delay) { clearTimeout(timer); if (!stopped) timer = setTimeout(poll, delay); }
  function request(path, binary, token, cb) {
    var xhr = new XMLHttpRequest(), done = false;
    xhr.open('GET', base + path, true); xhr.timeout = 2000;
    if (global.AirTizenControl) global.AirTizenControl.authorize(xhr);
    if (binary) xhr.responseType = 'arraybuffer';
    function finish(error) {
      if (done) return; done = true;
      if (stopped || token !== epoch) return;
      if (error || xhr.status !== 200) { cb(null); return; }
      if (binary) { cb(xhr.response, Number(xhr.getResponseHeader('X-AirTizen-Generation'))); return; }
      var data; try { data = JSON.parse(xhr.responseText); } catch (ignore) { data = null; } cb(data);
    }
    xhr.onload = function () { finish(false); }; xhr.onerror = xhr.ontimeout = function () { finish(true); };
    xhr.send(null);
  }
  function dispose() {
    epoch++; clearTimeout(timer); generation = -1; source = null; media = null; active = false;
    if (audio) { audio.pause(); audio.removeAttribute('src'); audio.load(); }
    if (url) { global.URL.revokeObjectURL(url); url = null; }
  }
  function failed(message, delay) {
    if (message !== lastError) log(message); lastError = message;
    dispose(); schedule(delay || 1500);
  }
  function append(data) {
    try { source.appendBuffer(data); } catch (error) { failed('Bitstream buffer error: ' + error.message); }
  }
  function begin(state) {
    var token, type = pick(state.codec), name = state.codec === 'dts' ? 'DTS' : 'Dolby Digital';
    dispose(); token = epoch;
    if (!type) { failed('This TV\'s media player does not play ' + name + ' (MP4)', 5000); return; }
    mime = type; generation = state.generation;
    /* Start half a second behind the newest fragment: low delay, no underrun. */
    next = Math.max(state.start, state.latest - 1);
    media = new global.MediaSource(); url = global.URL.createObjectURL(media); audio.src = url;
    media.addEventListener('sourceopen', function () {
      if (stopped || token !== epoch) return;
      try {
        source = media.addSourceBuffer(type);
        source.addEventListener('error', function () { if (token === epoch) failed(name + ' playback failed'); });
        source.addEventListener('updateend', function () {
          if (token !== epoch) return;
          if (audio.buffered.length) {
            var first = audio.buffered.start(0), end = audio.buffered.end(audio.buffered.length - 1);
            /* Stay near the live edge: a stall or a slow start must not add delay. */
            if (audio.currentTime < first || end - audio.currentTime > 1.5) audio.currentTime = Math.max(first, end - 0.5);
            if (audio.paused && end - audio.currentTime >= 0.4) {
              var playing = audio.play(); if (playing && playing.catch) playing.catch(function () {});
            }
            if (!active && !audio.paused) { active = true; lastError = ''; log(name + ' playing through the TV media player (' + type + ')'); }
            if (audio.currentTime - first > 30) { source.remove(0, audio.currentTime - 10); return; }
          }
          schedule(0);
        });
      } catch (error) { failed('Cannot open the ' + name + ' player: ' + error.message, 5000); return; }
      request('/audio/init', true, token, function (data, received) {
        if (!data || received !== generation) { dispose(); schedule(200); return; }
        append(data);
      });
    });
  }
  function poll() {
    var token = epoch;
    /* The play position lets the receiver's visualizer and meter show what plays now. */
    var at = generation !== -1 && audio && !audio.paused ? '?generation=' + generation + '&position=' + Math.round(audio.currentTime * 1000) : '';
    request('/audio/state' + at, false, token, function (state) {
      if (!state || !state.available) { if (generation !== -1) dispose(); schedule(500); return; }
      if (state.generation !== generation) { begin(state); return; }
      if (!source || source.updating) { schedule(50); return; }
      if (next < state.start) next = Math.max(state.start, state.latest - 1); /* fell behind the ring */
      if (next > state.latest) { schedule(80); return; }
      request('/audio/segment/' + next, true, token, function (data, received) {
        if (!data || received !== generation) { schedule(100); return; }
        next++; append(data);
      });
    });
  }
  global.AirTizenAudioStream = {
    /* The MSE type this TV plays for "ac3" or "dts", or ''. */
    supported: pick,
    start: function () {
      if (!stopped) return;
      stopped = false; audio = document.getElementById('bitstream-audio');
      schedule(0);
    },
    stop: function () { stopped = true; dispose(); },
    debugSnapshot: function () { return { active: active, generation: generation, mime: mime, lastError: lastError }; }
  };
})(window);
