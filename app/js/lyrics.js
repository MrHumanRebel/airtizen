/* Lyrics style: the song's time-synced lyrics from LRCLIB (free, no key),
 * found by the AirPlay metadata. Only the current song's lyrics are kept;
 * no cache (the TV has little memory and storage). Only while the Lyrics
 * style is chosen does anything leave the TV: artist, title, album, length. */
(function (global) {
  'use strict';
  var API = 'https://lrclib.net/api/';
  var LEAD = 0.25; /* a line lights a little before it is sung, as in a karaoke bar */
  var key = '', lines = [], synced = false, xhr = null, timer = null, now = null, playing = false, current = -2, onState = null;

  function $(id) { return document.getElementById(id); }
  function get(path, done) {
    var old = xhr;
    xhr = null; if (old) old.abort(); /* its late answer is ignored below */
    xhr = new XMLHttpRequest();
    var mine = xhr;
    xhr.open('GET', API + path, true); xhr.timeout = 8000;
    xhr.onreadystatechange = function () {
      var result = null;
      if (mine.readyState !== 4 || mine !== xhr) return;
      xhr = null;
      try { result = mine.status === 200 ? JSON.parse(mine.responseText) : null; } catch (ignore) {}
      done(result);
    };
    xhr.send(null);
  }
  function query(o) {
    var out = [], k;
    for (k in o) if (o[k]) out.push(k + '=' + encodeURIComponent(o[k]));
    return out.join('&');
  }
  /* "[01:02.34]text", several stamps per line allowed; sorted by time. */
  function parse(lrc) {
    var out = [], rows = String(lrc || '').split(/\r?\n/), i, m, stamps, text, re = /\[(\d+):(\d+(?:\.\d+)?)\]/g, s;
    for (i = 0; i < rows.length; i++) {
      stamps = []; re.lastIndex = 0;
      while ((m = re.exec(rows[i]))) stamps.push(Number(m[1]) * 60 + Number(m[2]));
      if (!stamps.length) continue;
      text = rows[i].replace(re, '').replace(/^\s+|\s+$/g, '');
      for (s = 0; s < stamps.length; s++) out.push({ t: stamps[s], text: text });
    }
    out.sort(function (a, b) { return a.t - b.t; });
    for (i = 0; i < out.length; i++) out[i].end = i + 1 < out.length ? out[i + 1].t : out[i].t + 5;
    return out;
  }
  function plain(text) {
    var rows = String(text || '').split(/\r?\n/), out = [], i;
    for (i = 0; i < rows.length; i++) out.push({ t: 0, end: 0, text: rows[i].replace(/^\s+|\s+$/g, '') });
    return out;
  }
  /* The best of several search results: synced first, then the closest length. */
  function pick(list, duration) {
    var best = null, i, score, bestScore = 1e9;
    for (i = 0; list && i < list.length; i++) {
      if (list[i].instrumental) continue;
      score = (list[i].syncedLyrics ? 0 : 1000) + (duration ? Math.abs((list[i].duration || 0) - duration) : 0);
      if (score < bestScore && (list[i].syncedLyrics || list[i].plainLyrics)) { best = list[i]; bestScore = score; }
    }
    return best && (!duration || !best.duration || Math.abs(best.duration - duration) < 8 || !best.syncedLyrics) ? best : null;
  }
  function use(found) {
    if (found && found.syncedLyrics) { lines = parse(found.syncedLyrics); synced = lines.length > 0; }
    if (found && !synced && found.plainLyrics) lines = plain(found.plainLyrics);
    if (!found || !lines.length) { lines = []; synced = false; }
    /* Shown first: a hidden column has no line positions to scroll to. */
    report(lines.length ? (synced ? 'synced' : 'plain') : 'none');
    build();
  }
  function report(state) { if (onState) onState(state); }

  /* ---------- view ---------- */
  function build() {
    var box = $('lyrics-lines'), i, el, words, w, span;
    if (!box) return;
    box.innerHTML = ''; current = -2; box.className = synced ? '' : 'plain';
    for (i = 0; i < lines.length; i++) {
      el = document.createElement('div'); el.className = 'lyric' + (lines[i].text ? '' : ' gap');
      if (!lines[i].text) el.textContent = '\u2022 \u2022 \u2022';
      else if (synced) {
        /* Words light in turn across the line's time, in proportion to their length. */
        words = lines[i].text.split(/\s+/);
        for (w = 0; w < words.length; w++) { span = document.createElement('span'); span.textContent = words[w] + (w + 1 < words.length ? ' ' : ''); el.appendChild(span); }
      } else el.textContent = lines[i].text;
      box.appendChild(el);
    }
    box.style.webkitTransform = box.style.transform = 'translateY(0)';
    schedule();
  }
  function lineAt(t) {
    var lo = 0, hi = lines.length - 1, mid, at = -1;
    while (lo <= hi) { mid = (lo + hi) >> 1; if (lines[mid].t <= t) { at = mid; lo = mid + 1; } else hi = mid - 1; }
    return at;
  }
  function setLine(index) {
    var box = $('lyrics-lines'), rows = box.children, i, y;
    if (index === current) return;
    for (i = 0; i < rows.length; i++) {
      rows[i].className = rows[i].className.replace(/ (now|past|near)\b/g, '') +
        (i === index ? ' now' : i < index ? ' past' : i - index <= 2 ? ' near' : '');
    }
    current = index;
    /* Centre the current line in the column's upper third. */
    y = index < 0 ? 0 : -rows[index].offsetTop;
    box.style.webkitTransform = box.style.transform = 'translateY(' + y + 'px)';
  }
  /* One timeout to the next change (word or line), not a 60 fps loop: the TV's page thread also feeds Dolby/DTS. */
  function schedule() {
    var t, index, row, words, w, chars = 0, total = 0, next = 1e9, lit, line;
    clearTimeout(timer); timer = null;
    if (!lines.length || !now) return;
    t = now() + LEAD;
    if (!synced) {
      /* Plain lyrics: scroll along with the song. */
      index = Math.floor(Math.max(0, Math.min(0.999, now.ratio())) * lines.length);
      setLine(Math.max(0, index - 2));
      if (playing) timer = setTimeout(schedule, 2000);
      return;
    }
    index = lineAt(t);
    setLine(index);
    if (index + 1 < lines.length) next = lines[index + 1].t;
    if (index >= 0) {
      line = lines[index]; row = $('lyrics-lines').children[index]; words = row.children;
      for (w = 0; w < words.length; w++) total += words[w].textContent.length;
      for (w = 0; w < words.length; w++) {
        var start = line.t + (line.end - line.t) * 0.85 * chars / Math.max(1, total);
        lit = start <= t;
        if (!lit && start < next) next = start;
        if ((words[w].className === 'lit') !== lit) words[w].className = lit ? 'lit' : '';
        chars += words[w].textContent.length;
      }
    }
    if (playing && next < 1e9) timer = setTimeout(schedule, Math.max(40, (next - t) * 1000 + 15));
  }

  global.AirTizenLyrics = {
    /* clock(): seconds into the song; clock.ratio(): 0..1 */
    start: function (clock, changed) { now = clock; onState = changed; },
    /* A song (or nothing). Empty artist and title: no lookup. */
    track: function (artist, title, album, duration) {
      var k = [artist, title, album].join('|');
      if (k === key) return;
      key = k; lines = []; synced = false; build();
      if (!title) { report('none'); return; }
      report('loading');
      get('get?' + query({ artist_name: artist, track_name: title, album_name: album, duration: duration ? Math.round(duration) : '' }), function (found) {
        if (k !== key) return;
        if (found && !found.instrumental && (found.syncedLyrics || found.plainLyrics)) { use(found); return; }
        /* Album names and lengths differ between services: search by artist and title. */
        get('search?' + query({ artist_name: artist, track_name: title }), function (list) { if (k === key) use(pick(list, duration)); });
      });
    },
    /* Playing or paused, or the position jumped. */
    sync: function (isPlaying) { playing = isPlaying; schedule(); },
    stop: function () { var old = xhr; xhr = null; if (old) old.abort(); clearTimeout(timer); timer = null; key = ''; lines = []; build(); },
    parse: parse
  };
})(this);
