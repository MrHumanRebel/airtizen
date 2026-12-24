/* Dolby Digital / DTS music through the TV's own media player. The receiver
 * encodes the music as fragmented MP4 (/audio/...); played through Media
 * Source Extensions, the TV sends it to the optical / HDMI ARC output as a
 * bitstream when its Digital Output Audio Format is Dolby Digital, DTS or
 * Auto, and decodes it itself for its speakers. */
(function (global) {
  'use strict';
  /* [MSE type, the receiver's packing for it, its /audio/variant number]. TVs
   * differ in which Dolby Digital packing their player reads: each is tried
   * in turn, and the one that played is tried first next time. */
  var MIMES = {
    ac3: [['audio/mp4; codecs="ac-3"', 'ac3', 0], ['audio/mp4; codecs="mp4a.a5"', 'ac3-mp4a', 1], ['audio/mp4; codecs="ec-3"', 'eac3', 2]],
    dts: [['audio/mp4; codecs="mp4a.a9"', 'dts', 0], ['audio/mp4; codecs="dtsc"', 'dts', 0]]
  };
  var KEY = 'airtizen.bitstream.type';
  var base = 'http://127.0.0.1:45110', audio, media, source, url, timer, epoch = 0, generation = -1, next = 0;
  var refused = {}; /* types this TV's player failed to open */
  var stopped = true, active = false, mime = '', lastError = '', name = '', phase = 'idle', appended = 0, checkAt = 0;
  function log(message) { if (global.AirTizenBridge) global.AirTizenBridge.log(message); }
  function pick(codec) {
    var list = MIMES[codec] || [], i, saved = '', order = [];
    if (!global.MediaSource || !global.MediaSource.isTypeSupported) return null;
    try { saved = global.localStorage.getItem(KEY) || ''; } catch (ignore) {}
    for (i = 0; i < list.length; i++) if (list[i][0] === saved) order.push(list[i]);
    for (i = 0; i < list.length; i++) if (list[i][0] !== saved) order.push(list[i]);
    for (i = 0; i < order.length; i++) if (!refused[order[i][0]] && global.MediaSource.isTypeSupported(order[i][0])) return order[i];
    return null;
  }
  function post(path) {
    var xhr = new XMLHttpRequest();
    xhr.open('POST', base + path, true); xhr.timeout = 2000;
    xhr.setRequestHeader('X-AirTizen-Control', global.AirTizenControl ? global.AirTizenControl.header() : '1');
    xhr.send(null);
  }
  function ranges() {
    var out = [], i, b = audio && audio.buffered;
    for (i = 0; b && i < b.length; i++) out.push(b.start(i).toFixed(2) + '-' + b.end(i).toFixed(2));
    return out.join(' ') || 'none';
  }
  /* One line with everything needed to see where the TV's player stops. */
  function describe() {
    return name + ' ' + phase + ': appended ' + appended + ', buffered ' + ranges() + ', time ' + (audio ? audio.currentTime.toFixed(2) : '-') +
      ', readyState ' + (audio ? audio.readyState : '-') + ', paused ' + (audio ? audio.paused : '-') + (audio && audio.error ? ', error ' + audio.error.code : '');
  }
  function step(value) { phase = value; log(name + ' stream ' + generation + ': ' + value); }
  function schedule(delay) { clearTimeout(timer); if (!stopped) timer = setTimeout(poll, delay); }
  function request(path, binary, token, cb) {
    var xhr = new XMLHttpRequest(), done = false;
    xhr.open('GET', base + path, true); xhr.timeout = 2000;
    if (global.AirTizenControl) global.AirTizenControl.authorize(xhr);
    if (binary) xhr.responseType = 'arraybuffer';
    function finish(error) {
      if (done) return; done = true;
      if (stopped || token !== epoch) return;
      if (error || xhr.status !== 200) { cb(null, xhr.status); return; }
      if (binary) { cb(xhr.response); return; }
      var data; try { data = JSON.parse(xhr.responseText); } catch (ignore) { data = null; } cb(data);
    }
    xhr.onload = function () { finish(false); }; xhr.onerror = xhr.ontimeout = function () { finish(true); };
    xhr.send(null);
  }
  function dispose() {
    epoch++; clearTimeout(timer); generation = -1; source = null; media = null; active = false; phase = 'idle'; appended = 0;
    if (audio) { audio.pause(); audio.removeAttribute('src'); audio.load(); }
    if (url) { global.URL.revokeObjectURL(url); url = null; }
  }
  function failed(message, delay) {
    if (message !== lastError) log(message); lastError = message;
    dispose(); schedule(delay || 1500);
  }
  function append(data) {
    try { source.appendBuffer(data); appended++; } catch (error) { failed(name + ' buffer error: ' + error.message + ' (' + describe() + ')'); }
  }
  function play() {
    var playing = audio.play();
    if (playing && playing.catch) playing.catch(function (error) { log(name + ' play() refused: ' + (error && error.message) + ' (' + describe() + ')'); });
  }
  function begin(state) {
    var token, family = state.codec === 'dts' ? 'dts' : 'ac3', choice = pick(family), type;
    dispose(); token = epoch; name = family === 'dts' ? 'DTS' : 'Dolby Digital';
    if (!choice) { failed('This TV\'s media player does not play ' + name + ' (MP4)', 5000); return; }
    type = choice[0];
    if (choice[1] !== state.codec) {
      /* The receiver repacks; its next stream generation arrives in this packing. */
      if (lastError !== 'repack ' + choice[1]) { lastError = 'repack ' + choice[1]; log(name + ': asking the receiver for ' + type); }
      post('/audio/variant/' + choice[2]); schedule(400); return;
    }
    mime = type; generation = state.generation; checkAt = Date.now() + 5000;
    /* Start half a second behind the newest fragment: low delay, no underrun. */
    next = Math.max(state.start, state.latest - 1);
    step('opening ' + type);
    media = new global.MediaSource(); url = global.URL.createObjectURL(media);
    /* Chromium 47 opens a MediaSource only once the element loads: never with preload none. */
    audio.preload = 'auto'; audio.src = url; audio.load();
    setTimeout(function () {
      if (stopped || token !== epoch || source) return;
      step('source not open after 3 s, starting playback to open it');
      play();
      setTimeout(function () { if (!stopped && token === epoch && !source) failed(name + ' player never opened (' + describe() + ')', 1500); }, 3000);
    }, 3000);
    media.addEventListener('sourceopen', function () {
      if (stopped || token !== epoch || source) return;
      step('source open');
      try {
        source = media.addSourceBuffer(type);
        source.addEventListener('error', function () { if (token === epoch) failed(name + ' source buffer error (' + describe() + ')'); });
        source.addEventListener('updateend', function () {
          if (token !== epoch) return;
          if (appended === 1) step('init appended');
          if (audio.buffered.length) {
            var first = audio.buffered.start(0), end = audio.buffered.end(audio.buffered.length - 1);
            /* Stay near the live edge: a stall or a slow start must not add delay. */
            if (audio.currentTime < first || end - audio.currentTime > 1.5) audio.currentTime = Math.max(first, end - 0.5);
            if (audio.paused && end - audio.currentTime >= 0.4) play();
            if (audio.currentTime - first > 30) { source.remove(0, audio.currentTime - 10); return; }
          } else if (audio.paused && appended >= 4) play(); /* some players report buffered only once playing */
          schedule(0);
        });
      } catch (error) { failed('Cannot open the ' + name + ' player: ' + error.message, 5000); return; }
      request('/audio/init/' + generation, true, token, function (data) {
        if (!data) { dispose(); schedule(200); return; }
        append(data);
      });
    });
  }
  function poll() {
    var token = epoch;
    if (generation !== -1 && !active && Date.now() > checkAt) { checkAt = Date.now() + 5000; log(name + ' not playing yet: ' + describe()); }
    /* The play position lets the receiver's visualizer and meter show what plays now. */
    var at = generation !== -1 && audio && !audio.paused ? '?generation=' + generation + '&position=' + Math.round(audio.currentTime * 1000) : '';
    request('/audio/state' + at, false, token, function (state) {
      if (!state || !state.available) { if (generation !== -1) dispose(); schedule(500); return; }
      if (state.generation !== generation) { begin(state); return; }
      if (!source || source.updating) { schedule(50); return; }
      if (next < state.start) next = Math.max(state.start, state.latest - 1); /* fell behind the ring */
      if (next > state.latest) { schedule(80); return; }
      request('/audio/segment/' + generation + '/' + next, true, token, function (data) {
        if (!data) { schedule(100); return; }
        if (appended === 1) step('first fragment ' + next);
        next++; append(data);
      });
    });
  }
  global.AirTizenAudioStream = {
    /* The MSE type this TV plays for "ac3" or "dts", or ''. */
    supported: function (codec) { var choice = pick(codec); return choice ? choice[0] : ''; },
    start: function () {
      if (!stopped) return;
      stopped = false;
      if (!audio) {
        audio = document.getElementById('bitstream-audio');
        audio.addEventListener('playing', function () {
          if (active || generation === -1) return;
          active = true; lastError = ''; step('playing (' + mime + ')');
          try { global.localStorage.setItem(KEY, mime); } catch (ignore) {}
        });
        audio.addEventListener('error', function () {
          if (generation === -1) return;
          /* Never played with this type: try the next candidate. */
          if (!active) refused[mime] = true;
          failed(name + ' media error ' + (audio.error && audio.error.code) + ' (' + describe() + ')', 500);
        });
      }
      schedule(0);
    },
    stop: function () { stopped = true; dispose(); },
    debugSnapshot: function () { return { active: active, generation: generation, mime: mime, lastError: lastError, detail: generation === -1 ? 'idle' : describe() }; }
  };
})(window);
