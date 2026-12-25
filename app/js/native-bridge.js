(function (global) {
  function now(){ return new Date().toISOString(); }
  var logLines = [];
  var runtimeBase = 'http://127.0.0.1:45110';
  var pollTimeoutMs = 1800;
  var discoveryPreferenceKey = 'airtizen.discovery-profile';

  function preferredDiscoveryProfile() {
    var saved;
    try { saved = global.localStorage.getItem(discoveryPreferenceKey); } catch (ignore) {}
    /* Local QE49Q7C fork: this profile completed the Mac's pairing and audio. */
    return saved === 'native' ? 'native' : 'uxplay-test';
  }
  function saveDiscoveryProfile(profile) {
    try { global.localStorage.setItem(discoveryPreferenceKey, profile); } catch (ignore) {}
  }

  var logging = false; /* Developer mode only: no log work on the TV otherwise */
  var lastLogKey = 'airtizen.last-log', previousLog = '';
  try { previousLog = global.localStorage.getItem(lastLogKey) || ''; } catch (ignore) {}
  function fullLog(remote) { return (remote || []).concat(logLines, previousLog ? ['', '--- previous session ---', previousLog] : []).join('\n'); }
  function log(msg){
    if (!logging) return;
    logLines.push(now() + ' ' + msg);
    if (logLines.length > 220) logLines.shift();
    /* Kept across a restart: a frozen TV can only be read afterwards. */
    try { global.localStorage.setItem(lastLogKey, logLines.slice(-40).join('\n')); } catch (ignore) {}
  }

  function copyStatus(src) {
    var dst = {
      mdns: 'stopped',
      raop: 'stopped',
      pair: 'idle',
      audio: 'idle',
      connected: false,
      device: '',
      codec: '—',
      rate: '—',
      buffer: '—',
      detail: 'AirTizen native runtime is not reachable.'
    };
    if (!src) return dst;
    for (var k in src) {
      if (src.hasOwnProperty(k)) dst[k] = src[k];
    }
    return dst;
  }

  function xhrJson(method, path, payload, cb) {
    var xhr;
    try { xhr = new XMLHttpRequest(); }
    catch (ex) { cb({ ok:false, error:'XMLHttpRequest unavailable: ' + ex.message }); return; }

    var done = false;
    var timer = setTimeout(function(){
      if (done) return;
      done = true;
      try { xhr.abort(); } catch (ignore) {}
      cb({ ok:false, error:'runtime timeout' });
    }, pollTimeoutMs);

    xhr.onreadystatechange = function(){
      if (xhr.readyState !== 4 || done) return;
      done = true;
      clearTimeout(timer);
      if (xhr.status < 200 || xhr.status >= 300) {
        var reason = '';
        try {
          var failure = JSON.parse(xhr.responseText || '{}');
          var errorCode = failure && (failure.error || (failure.status && failure.status.lastError));
          // Show only machine error identifiers, never arbitrary response data
          // or request headers (which contain the private control nonce).
          if (typeof errorCode === 'string' && /^[a-z_][a-z0-9_]{0,95}$/.test(errorCode)) reason = ' (' + errorCode + ')';
        } catch (ignoreJSON) {}
        cb({ ok:false, error:'runtime HTTP ' + xhr.status + reason });
        return;
      }
      var parsed;
      try { parsed = JSON.parse(xhr.responseText || '{}'); }
      catch (ex) { cb({ ok:false, error:'invalid runtime JSON: ' + ex.message }); return; }
      cb(parsed);
    };

    try {
      xhr.open(method, runtimeBase + path, true);
      xhr.setRequestHeader('Accept', 'application/json');
      if (method !== 'POST' && global.AirTizenControl) global.AirTizenControl.authorize(xhr);
      if (method === 'POST') xhr.setRequestHeader('X-AirTizen-Control', global.AirTizenControl ? global.AirTizenControl.header() : '1');
      if (payload) xhr.setRequestHeader('Content-Type', typeof payload === 'string' ? 'text/plain' : 'application/json');
      xhr.send(payload ? (typeof payload === 'string' ? payload : JSON.stringify(payload)) : null);
    } catch (ex2) {
      done = true;
      clearTimeout(timer);
      cb({ ok:false, error:ex2.message });
    }
  }

  function NativeBridge(){
    this.remoteLogs = [];
    this.discoveryRestoreAttempted = false;
    this.statusRequestInFlight = false;
    this.statusWaiters = [];
    this.runtimeReachable = false;
    this.lastStatus = copyStatus({
      mdns: 'checking',
      raop: 'checking',
      detail: 'Checking AirTizen native runtime on 127.0.0.1:45110…'
    });
    log('AirTizen bridge loaded');
    log('Native runtime endpoint: ' + runtimeBase);
  }

  NativeBridge.prototype.applyRuntimeResult = function(res, source){
    if (res && res.ok && res.status) {
      this.lastFailure = null;
      this.runtimeReachable = true;
      this.lastStatus = copyStatus(res.status);
      if (res.logs && res.logs instanceof Array && res.logs.length) this.remoteLogs = res.logs.slice(-32);
      if (res.log) {
        var remoteLines = String(res.log).split('\n');
        for (var i=0; i<remoteLines.length; i++) {
          if (remoteLines[i]) log('[runtime] ' + remoteLines[i]);
        }
      }
      return { ok:true, remote:res.remote || {}, playback:res.playback, photo:res.photo, status:this.lastStatus, service:res.service || "running", discovery:res.discovery || {}, protocols:res.protocols || {}, nowPlaying:res.nowPlaying || {}, capabilities:res.capabilities || {}, audio:res.audio || {}, video:res.video || {}, receiverName:res.receiverName || "AirTizen TV" };
    }

    this.runtimeReachable = false;
    this.lastStatus = copyStatus({
      mdns: 'offline',
      raop: 'offline',
      pair: 'idle',
      audio: 'idle',
      connected: false,
      detail: 'The receiver service is unavailable. Check the bundled receiver loader and network status in diagnostics.'
    });
    var failure = res && res.error ? res.error : 'runtime unavailable';
    if (this.lastFailure !== failure) log(source + ' failed: ' + failure);
    this.lastFailure = failure;
    return { ok:false, status:this.lastStatus, error:res && res.error ? res.error : 'runtime unavailable' };
  };

  NativeBridge.prototype.start = function(cb){
    var self = this;
    log('start requested');
    xhrJson('POST', '/start', null, function(res){
      var result = self.applyRuntimeResult(res, 'start');
      if (cb) cb(result);
    });
  };

  NativeBridge.prototype.stop = function(cb){
    var self = this;
    log('stop requested');
    xhrJson('POST', '/stop', null, function(res){
      if (cb) cb(self.applyRuntimeResult(res, 'stop'));
    });
  };
  NativeBridge.prototype.discovery = function(profile, cb){
    var self = this;
    if (profile !== 'native' && profile !== 'uxplay-test') { if (cb) cb({ok:false,error:'invalid discovery profile'}); return; }
    /* An explicit selection takes precedence over automatic startup restore. */
    self.discoveryRestoreAttempted = true;
    log('discovery profile requested: ' + profile);
    xhrJson('POST', '/discovery/' + profile, null, function(res){
      var result = self.applyRuntimeResult(res, 'discovery');
      if (result.ok) saveDiscoveryProfile(profile);
      if (cb) cb(result);
    });
  };

  NativeBridge.prototype.logging = function(on){
    logging = !!on; if (!logging) logLines = []; else log('Developer mode: logging on');
    xhrJson('POST', '/logging/' + (logging ? 1 : 0), null, function(){});
  };

  /* Deletes the page's and the receiver's logs (turning logging off clears
   * the native ring); Developer mode keeps logging afterwards. */
  NativeBridge.prototype.deleteLogs = function(cb){
    var self = this, keep = logging;
    logLines = []; self.remoteLogs = []; previousLog = '';
    try { global.localStorage.removeItem(lastLogKey); } catch (ignore) {}
    xhrJson('POST', '/logging/0', null, function(res){
      if (!keep) { if (cb) cb(res); return; }
      xhrJson('POST', '/logging/1', null, function(again){ if (cb) cb(again); });
    });
  };

  /* Music as PCM or as a Dolby Digital/DTS bitstream (see airtizen_bitstream.h). */
  NativeBridge.prototype.output = function(name, cb){
    if (!/^(pcm|(ac3|dts)-[24]\.1)(\/\d{1,5}\/\d{2,3}(\/\d{1,5}\/\d{1,5}\/[0-3](\/-?\d{1,3}){3}\/(12|24|48))?)?$/.test(name)) { if (cb) cb({ok:false}); return; }
    xhrJson('POST', '/output/' + name, null, function(res){
      if (!res || !res.ok) log('audio output change failed: ' + (res && res.error ? res.error : 'unknown'));
      if (cb) cb(res || {ok:false});
    });
  };

  NativeBridge.prototype.eq = function(settings, cb){
    if (!/^[01],-?\d{1,3}(,-?\d{1,3}){32}(,[01],[01](,\d{1,3})?)?$/.test(settings)) { if (cb) cb({ok:false,error:'invalid eq settings'}); return; }
    xhrJson('POST', '/eq/' + settings, null, function(res){
      if (!res || !res.ok) log('eq update failed: ' + (res && res.error ? res.error : 'unknown'));
      if (cb) cb(res || {ok:false});
    });
  };

  /* Settings and colours for the room light; null only asks for its state. */
  /* path: '/lights' (Govee) or '/wled'. */
  NativeBridge.prototype.lights = function(settings, cb, path){
    if (path !== '/wled') path = '/lights';
    if (settings !== null && !/^[0-2],\d{1,3},[0-7](,[0-9a-f]{6}){0,6}$/.test(settings)) { if (cb) cb({ok:false}); return; }
    xhrJson(settings === null ? 'GET' : 'POST', path + (settings === null ? '' : '/' + settings), null, function(res){ if (cb) cb(res || {ok:false}); });
  };

  /* Snapcast client: "0", "1" or "1,a.b.c.d[:port]"; null only asks for its state. */
  /* MQTT: six lines (on, broker, port, user, password, topic); null only asks for its state. */
  NativeBridge.prototype.mqtt = function(settings, cb){
    xhrJson(settings === null ? 'GET' : 'POST', '/mqtt', settings, function(res){ if (cb) cb(res || {ok:false}); });
  };
  /* Parametric points in the body: up to 32 do not fit in a path. */
  NativeBridge.prototype.peq = function(settings, cb){
    if (!/^[01],\d{1,2}(,-?\d{1,5})*$/.test(settings)) { if (cb) cb({ok:false,error:'invalid peq settings'}); return; }
    xhrJson('POST', '/peq', settings, function(res){ if (cb) cb(res || {ok:false}); });
  };
  NativeBridge.prototype.testSignal = function(signal, hz, channels, cb){
    if (!/^(off|pink|sine|sweep)$/.test(signal) || !(hz >= 20 && hz <= 20000) || !(channels >= 1 && channels <= 31)) { if (cb) cb({ok:false}); return; }
    xhrJson('POST', '/test/' + signal + '/' + Math.round(hz) + '/' + Math.round(channels), null, function(res){ if (cb) cb(res || {ok:false}); });
  };
  NativeBridge.prototype.transition = function(mode, cb){
    if (!/^(off|gapless|fade)$/.test(mode)) { if (cb) cb({ok:false}); return; }
    xhrJson('POST', '/transition/' + mode, null, function(res){ if (cb) cb(res || {ok:false}); });
  };
  NativeBridge.prototype.dlna = function(on, cb){
    xhrJson('POST', '/dlna/' + (on ? '1' : '0'), null, function(res){ if (cb) cb(res || {ok:false}); });
  };
  NativeBridge.prototype.snapcast = function(settings, cb){
    if (settings !== null && !/^[01](,\d{1,3}(\.\d{1,3}){3}(:\d{1,5})?)?$/.test(settings)) { if (cb) cb({ok:false}); return; }
    xhrJson(settings === null ? 'GET' : 'POST', '/snapcast' + (settings === null ? '' : '/' + settings), null, function(res){ if (cb) cb(res || {ok:false}); });
  };

  /* Full status (with the native log ring) only while diagnostics are open;
   * regular polls use the small "lite" document. A result younger than
   * 150 ms is shared by every caller (UI and video controller). */
  NativeBridge.prototype.wantLogs = false;
  NativeBridge.prototype.status = function(cb){
    var self = this;
    var now = new Date().getTime();
    /* Pushed status is current while the receiver keeps its heartbeat, once
     * the saved discovery profile has been checked/restored. */
    var pushed = self.pushAt && now - self.pushAt < 3500 && !self.wantLogs;
    if (cb && self.cached && !self.fresh && self.discoveryRestoreAttempted && (pushed || now - self.cachedAt < 150)) { self.cached.log = logging ? fullLog(self.remoteLogs) : ''; cb(self.cached); return; }
    self.fresh = false;
    if (cb) self.statusWaiters.push(cb);
    if (self.statusRequestInFlight) return;
    self.statusRequestInFlight = true;
    function finish(result) {
      var callbacks = self.statusWaiters, i;
      self.statusWaiters = []; self.statusRequestInFlight = false;
      result.log = logging ? fullLog(self.remoteLogs) : '';
      self.cached = result; self.cachedAt = new Date().getTime();
      for (i = 0; i < callbacks.length; i++) callbacks[i](result);
    }
    xhrJson('GET', self.wantLogs ? '/status' : '/status?lite=1', null, function(res){
      var result = self.applyRuntimeResult(res, 'status'), preferred;
      if (result.ok && !self.discoveryRestoreAttempted) {
        /* Mark before POST: a failed restore must not restart on every poll. */
        self.discoveryRestoreAttempted = true;
        preferred = preferredDiscoveryProfile();
        if (result.discovery.profile !== preferred) {
          log('restoring discovery profile: ' + preferred);
          xhrJson('POST', '/discovery/' + preferred, null, function(restored){
            finish(self.applyRuntimeResult(restored, 'discovery restore'));
          });
          return;
        }
      }
      finish(result);
    });
  };

  /* json: a status document from the receiver, or null for "unchanged". */
  NativeBridge.prototype.push = function(json){
    var res;
    this.pushAt = new Date().getTime();
    if (json === null) return;
    try { res = JSON.parse(json); } catch (ignore) { return; }
    if (!res || !res.ok) return;
    var result = this.applyRuntimeResult(res, 'push');
    result.log = logging ? fullLog(this.remoteLogs) : '';
    this.cached = result; this.cachedAt = this.pushAt;
    if (this.onPushVideo) this.onPushVideo(result);
    if (this.onPush) this.onPush(result);
  };
  NativeBridge.prototype.remote = function(command, cb){
    if (!/^(playpause|nextitem|previtem)$/.test(command)) { if (cb) cb({ok:false}); return; }
    xhrJson('POST', '/remote/' + command, null, function(res){ if (cb) cb(res || {ok:false}); });
  };
  NativeBridge.prototype.rename = function(name, cb){
    var self = this;
    xhrJson('POST', '/name/' + encodeURIComponent(name), null, function(res){
      var result = self.applyRuntimeResult(res, 'rename');
      if (result.ok) { try { global.localStorage.setItem('airtizen.receiverName', name); } catch (ignore) {} }
      self.fresh = true;
      if (cb) cb(result);
    });
  };

  NativeBridge.prototype.clearLog = function(){ logLines = []; previousLog = ''; log('log cleared'); };
  NativeBridge.prototype.log = log;
  /* The receiver reports at least every 2 s. If it crashed or stays silent
   * while this page keeps running, the picture on screen is dead: start over.
   * Ticks are counted, not clock time, so a TV that was asleep is no reason. */
  var silent = 0, seen = 0, uptime = 0;
  NativeBridge.prototype.restart = function(reason){ log('restarting the app: ' + reason); if (uptime >= 10) global.location.reload(); };
  setInterval(function () {
    var bridge = global.AirTizenBridge, at = bridge.pushAt || 0;
    uptime++;
    if (!at) return;
    if (at !== seen) { seen = at; silent = 0; } else if (++silent === 6) bridge.restart('the receiver stopped responding');
  }, 2000);
  global.AirTizenBridge = new NativeBridge();
})(window);
