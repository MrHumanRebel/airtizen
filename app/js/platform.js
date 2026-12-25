/* Capability evidence only: presence of an API does not prove usable sockets or playback. */
(function (global) {
  'use strict';
  var version = 'unknown';
  try { version = global.tizen.systeminfo.getCapability('http://tizen.org/feature/platform.version'); } catch (ignore) {}
  global.AirTizenPlatform = {
    version: version,
    /* 2016 TVs (Tizen 2.4) decode mirroring in software; the receiver adapts. */
    softwareVideo: /^2\./.test(version),
    userAgent: navigator.userAgent,
    webAssembly: typeof global.WebAssembly !== 'undefined',
    mediaSource: typeof global.MediaSource !== 'undefined'
  };
})(window);
