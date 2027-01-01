/* Legacy Tizen 3.0: use the native HLS decoder instead of the broken MSE path. */
(function (global) {
  'use strict';
  var video, overlay, timer, epoch = 0, generation = -1, active = false, stopped = true, held = 0;
  var initialized = false, updateShared, lastError = '', base = 'http://127.0.0.1:45110';
  function log(message) { if (global.AirTizenBridge) global.AirTizenBridge.log(message); }
  function schedule(ms) { clearTimeout(timer); if (!stopped) timer = setTimeout(poll, ms); }
  function dispose(reason) {
    epoch++; generation = -1; active = false; held = 0;
    if (video) { video.pause(); video.removeAttribute('src'); video.load(); }
    if (overlay) overlay.className = 'hidden';
    if (reason) log('HLS reset: ' + reason);
  }
  /* Between two photos the sender ends one stream and starts the next: the last
   * picture stays until then, or for 5 s when none comes. */
  function hold(ending) {
    var now = new Date().getTime();
    if (!active) { dispose('stream ended'); return; }
    if (!held) { held = now; video.pause(); log('HLS picture held'); }
    if (!ending) held = now; else if (now - held > 5000) dispose('stream ended');
  }
  function poll() {
    var xhr = new XMLHttpRequest(), token = epoch;
    xhr.open('GET', base + '/status', true); xhr.timeout = 2000;
    if (global.AirTizenControl) global.AirTizenControl.authorize(xhr);
    xhr.onload = function () {
      if (stopped || token !== epoch) return;
      var result, state;
      if (xhr.status !== 200) { dispose(); schedule(500); return; }
      try { result = JSON.parse(xhr.responseText); } catch (ignore) { schedule(300); return; }
      if (updateShared(result)) { if (generation !== -1) dispose('shared media'); schedule(200); return; }
      state = result.video;
      if (!state || !state.available) {
        if (generation !== -1) { if (result.status && result.status.connected) hold(true); else dispose('stream ended'); }
        schedule(200); return;
      }
      if (state.generation !== generation) {
        if (generation !== -1) hold(false);
        if (state.latest >= 15) {
          generation = state.generation; held = 0;
          video.src = global.AirTizenControl ? global.AirTizenControl.url(base + '/video/live.m3u8') : base + '/video/live.m3u8';
          video.load();
          var playing = video.play(); if (playing && playing.catch) playing.catch(function () {});
          log('HLS video opened generation=' + generation);
        }
      }
      schedule(200);
    };
    xhr.onerror = xhr.ontimeout = function () { if (!stopped && token === epoch) schedule(500); };
    xhr.send(null);
  }
  global.AirTizenHLSVideo = {
    start: function (shared) {
      if (!stopped) return;
      video = document.getElementById('mirror-video'); overlay = document.getElementById('video-overlay');
      stopped = false; updateShared = shared;
      if (!initialized) {
        video.addEventListener('playing', function () {
          if (!stopped && generation !== -1) { active = true; overlay.className = ''; log('HLS playing time=' + video.currentTime); }
        });
        video.addEventListener('error', function () {
          if (!stopped && generation !== -1 && !held) {
            lastError = 'HLS decoder error code=' + (video.error ? video.error.code : 0);
            log(lastError); dispose(); schedule(1000);
          }
        });
      }
      initialized = true; schedule(0);
    },
    stop: function () { stopped = true; clearTimeout(timer); dispose('stopped'); },
    isActive: function () { return active; },
    debugSnapshot: function () { return {mode:'native-hls', generation:generation, active:active, lastError:lastError, time:video ? video.currentTime : 0, ready:video ? video.readyState : 0}; }
  };
})(window);

/* Keep the validated HTTP HLS player as fallback; native PPAPI presents frames. */
(function (global) {
  'use strict';
  var module, container, timer, attachTimer, active = false, stopped = true, initialized = false;
  var attached = false, sharedActive = false, player = null, mode = 'direct-ppapi', last = {}, epoch = 0, fit = 'zoom', delay = 0, compatible = false;
  function log(message) { if (global.AirTizenBridge) global.AirTizenBridge.log(message); }
  var shown = null, large = false, esMode = false, esSurface = false, esFallbackCode = null;
  function setEsSurface(on) {
    var root = document.documentElement, body = document.body;
    if (on === esSurface || !root || !body) return;
    esSurface = on;
    var cleanRoot = (' ' + root.className + ' ').replace(' es-video-active ', ' ').replace(/^\s+|\s+$/g, '');
    var cleanBody = (' ' + body.className + ' ').replace(' es-video-active ', ' ').replace(/^\s+|\s+$/g, '');
    root.className = on ? (cleanRoot ? cleanRoot + ' ' : '') + 'es-video-active' : cleanRoot;
    body.className = on ? (cleanBody ? cleanBody + ' ' : '') + 'es-video-active' : cleanBody;
  }
  function leaveEs() { esMode = false; shown = null; setEsSurface(false); }
  /* The plugin grows to full screen once, for the first picture, and keeps that
   * size: resizing it resets its video view and can freeze the TV app. To hide
   * it, it moves off the screen. With Samsung ESPlayer, video renders on the
   * hardware plane behind the page, so the embed stays at z-index 0 while the
   * page turns transparent. */
  function size(full) {
    if (!container || !module) return;
    if (esMode) {
      if (!large) {
        large = true;
        container.style.width = '1920px'; container.style.height = '1080px';
        module.setAttribute('width', '1920'); module.setAttribute('height', '1080');
      }
      container.style.position = 'absolute'; container.style.top = '0'; container.style.left = '0';
      container.style.zIndex = '0'; container.style.background = 'transparent';
      document.getElementById('backdrop').style.zIndex = '1'; /* covers the plugin while nothing plays */
      if (shown === full) return;
      shown = full;
      setEsSurface(full);
      return;
    }
    if (shown === full) return;
    shown = full;
    if (full && !large) {
      large = true;
      container.style.width = '1920px'; container.style.height = '1080px';
      module.setAttribute('width', '1920'); module.setAttribute('height', '1080');
    }
    container.style.position = 'absolute'; container.style.top = '0'; container.style.zIndex = full ? '5' : '';
    container.style.left = full || !large ? '0' : '-1920px';
  }
  function updateShared(result) {
    /* Both sessions must receive inactive states when switching media types. */
    if (global.AirTizenShare) global.AirTizenShare.update(result && result.playback);
    if (global.AirTizenPhoto) global.AirTizenPhoto.update(result && result.photo);
    sharedActive = !!(global.AirTizenShare && global.AirTizenShare.isActive()) || !!(global.AirTizenPhoto && global.AirTizenPhoto.isActive());
    if (!player) size(active && !sharedActive);
    return sharedActive;
  }
  /* Shares the bridge's status request with the UI (one HTTP poll, one JSON
   * parse). Faster only while shared media or a photo needs quick reaction. */
  function pushed() { var b = global.AirTizenBridge; return !!(b && b.pushAt && new Date().getTime() - b.pushAt < 3500); }
  /* With pushed status, changes arrive through the bridge listener below. */
  function schedule() { clearTimeout(timer); if (!stopped && !player) timer = setTimeout(poll, pushed() ? 1500 : sharedActive ? 250 : 400); }
  function poll() {
    var token = epoch;
    global.AirTizenBridge.status(function (result) {
      if (stopped || player || token !== epoch) return;
      updateShared(result && result.ok ? result : null);
      schedule();
    });
  }
  function detach() {
    if (module && attached) {
      module.removeEventListener('message', message);
      module.postMessage('airtizen-video-off');
    }
    attached = false; active = false;
    if (esMode) leaveEs();
    size(false);
  }
  function useFallback(reason) {
    if (player || stopped) return;
    clearTimeout(timer); clearTimeout(attachTimer); epoch++; detach();
    mode = 'native-hls-fallback'; player = global.AirTizenHLSVideo;
    log('Direct video unavailable; HLS fallback: ' + reason); player.start(updateShared);
  }
  /* Tizen 2.4 decodes in software and needs three things of its own. Its HLS
   * player cannot take over after an error, so the app restarts by itself once
   * the sender has left (the module goes first, or the TV may crash). */
  var software = !!(global.AirTizenPlatform && global.AirTizenPlatform.softwareVideo), restarting = false, waits = 0;
  function restartWhenIdle() {
    if (restarting) return;
    restarting = true;
    (function whenFree() {
      var status = global.AirTizenBridge && global.AirTizenBridge.lastStatus, box;
      if (status && status.connected) { setTimeout(whenFree, 1000); return; }
      box = document.getElementById('receiver-module');
      if (box && box.parentNode) box.parentNode.removeChild(box);
      setTimeout(function () { global.location.reload(); }, 1500);
    })();
  }
  function softwareState(value) {
    if (value.state === 'error') { restartWhenIdle(); return; }
    if (value.state === 'initializing') waits = 0;
    if (value.state === 'waiting' && !value.frames) {
      if (++waits > 5) { restartWhenIdle(); useFallback('nothing shown'); return; }
      /* A first picture the TV never confirmed: a new size makes it draw again. */
      if (value.painting && module) {
        var height = module.getAttribute('height') === '1080' ? '1079' : '1080';
        module.setAttribute('height', height); container.style.height = height + 'px';
      }
    }
    /* It confirms no picture drawn while the plugin is 1x1: full screen first. */
    if (!/^(parked|closing|closed|idle)$/.test(value.state)) { active = true; size(!sharedActive); }
  }
  /* The page redraws as soon as the picture starts or stops. */
  function message(event) {
    var before = active || !!player, bridge = global.AirTizenBridge;
    handle(event);
    if (before !== (active || !!player) && bridge && bridge.onPush && bridge.cached) bridge.onPush(bridge.cached);
  }
  function handle(event) {
    if (stopped || player || typeof event.data !== 'string') return;
    var value; try { value = JSON.parse(event.data); } catch (ignore) { return; }
    if (value.type !== 'airtizen-native-video') return;
    last = value;
    if (value.state !== 'playing' || value.frames === 1)
      log('Video ' + (value.backend ? '[' + value.backend + '] ' : '') + value.state + ' code=' + value.code + ' decoded=' + value.decoded + ' pictures=' + value.pictures +
          ' shown=' + value.frames + ' queued=' + value.queuedFrames + ' ready=' + value.ready +
          ' decoding=' + value.decoding + ' painting=' + value.painting +
          (value.width ? ' size=' + value.width + 'x' + value.height : '') +
          (value.buffering != null ? ' buf=' + value.buffering + '%' : ''));
    if (value.backend === 'esplayer') {
      esMode = true;
      if (value.state === 'es-error') {
        esFallbackCode = value.code != null ? value.code : -1;
        leaveEs(); active = false; size(false);
        log('ESPlayer failed (code=' + value.code + '); switching to software decoder');
        return;
      }
      if (value.state === 'es-rebuild') {
        log('ESPlayer transient error (code=' + value.code + '); reopening hardware player');
        return;
      }
      if (value.state === 'initializing') { size(false); return; }
      if (value.state === 'playing') {
        esFallbackCode = null;
        active = true; size(!sharedActive);
        if (value.frames <= 1) log('Samsung ESPlayer hardware video playing');
      } else if (value.state === 'idle' || value.state === 'ended') {
        active = false; size(false);
      }
      return;
    }
    if (esMode) leaveEs();
    if (software) { softwareState(value); if (player) return; }
    if (value.state === 'playing') {
      active = true; size(!sharedActive);
      if (value.frames === 1) log('Direct hardware video playing');
    } else if (value.state === 'parked' || value.state === 'idle') { active = false; size(false); }
    else if (value.state === 'error') useFallback('code=' + value.code);
  }
  function attach() {
    if (stopped || player || attached) return;
    module = document.querySelector('#receiver-module embed'); container = document.getElementById('receiver-module'); shown = null;
    if (!module || !global.AirTizenEmbedded || global.AirTizenEmbedded.phase !== 'loaded') {
      if (global.AirTizenEmbedded && global.AirTizenEmbedded.phase === 'failed') { log('Direct video waiting stopped: embedded receiver failed'); return; }
      attachTimer = setTimeout(attach, 100); return;
    }
    if (typeof module.postMessage !== 'function') { useFallback('module messaging unavailable'); return; }
    module.addEventListener('message', message); attached = true;
    if (fit !== 'zoom') module.postMessage('airtizen-video-fit-' + fit); /* zoom is the receiver's default */
    if (delay) module.postMessage('airtizen-video-delay-' + delay);
    module.postMessage('airtizen-video-on'); log('Direct hardware video enabled');
  }
  global.AirTizenVideo = {
    start: function () {
      if (!stopped) return;
      stopped = false; player = null; last = {}; esFallbackCode = null; epoch++;
      if (!initialized) {
        if (global.AirTizenShare) global.AirTizenShare.start();
        if (global.AirTizenPhoto) global.AirTizenPhoto.start();
        initialized = true;
      }
      if (!global.AirTizenEmbedded || global.AirTizenEmbedded.phase === 'host') {
        mode = 'browser-mse'; player = global.AirTizenMSEVideo; player.start(updateShared);
      } else if (compatible && !software) useFallback('chosen in Receiver');
      else {
        mode = 'direct-ppapi'; attach(); schedule();
        if (global.AirTizenBridge) global.AirTizenBridge.onPushVideo = function (result) { if (!stopped && !player) updateShared(result); };
      }
    },
    stop: function () {
      stopped = true; epoch++; clearTimeout(timer); clearTimeout(attachTimer); detach();
      if (player) player.stop();
      if (global.AirTizenShare) global.AirTizenShare.update(null);
      if (global.AirTizenPhoto) global.AirTizenPhoto.stop();
      sharedActive = false;
    },
    isActive: function () { return (player ? player.isActive() : active) || sharedActive; },
    /* original, zoom or stretch, for pictures squarer than the TV (iPad). */
    setFit: function (value) { if (value === fit) return; fit = value; if (module && attached) module.postMessage('airtizen-video-fit-' + value); },
    /* Milliseconds the picture waits for a sound that comes later. */
    setDelay: function (value) { if (value === delay) return; delay = value; if (module && attached) module.postMessage('airtizen-video-delay-' + value); },
    /* The TV's own HLS player instead of the direct decoder, for a TV whose
     * decoder shows blocks. Tizen 2.4 has no such player that works. */
    hasCompatible: !software,
    setCompatible: function (on) {
      if (on === compatible) return;
      compatible = on;
      if (!stopped) { this.stop(); this.start(); }
    },
    /* Fewer mirrored frames while the menu is open, so the TV can draw it. */
    menu: function (open) { if (module && attached) module.postMessage(open ? 'airtizen-video-pace-menu' : 'airtizen-video-pace-full'); },
    debugSnapshot: function () { return {mode:esMode ? 'samsung-esplayer' : mode, active:active, stopped:stopped, metrics:last, esFallbackCode:esFallbackCode, fallback:player ? player.debugSnapshot() : null}; }
  };
})(window);
