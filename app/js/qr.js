/* QR code (ISO/IEC 18004), byte mode, error correction M, versions 1-10:
 * enough for the phone remote's pairing link. */
(function (global) {
  'use strict';
  /* Per version: EC codewords per block, then [blocks, data codewords] groups. */
  var EC = [null, [10, [1, 16]], [16, [1, 28]], [26, [1, 44]], [18, [2, 32]], [24, [2, 43]], [16, [4, 27]],
    [18, [4, 31]], [22, [2, 38], [2, 39]], [22, [3, 36], [2, 37]], [26, [4, 43], [1, 44]]];
  var ALIGN = [null, [], [6, 18], [6, 22], [6, 26], [6, 30], [6, 34], [6, 22, 38], [6, 24, 42], [6, 26, 46], [6, 28, 50]];

  function mul(x, y) {
    var z = 0, i;
    for (i = 7; i >= 0; i--) { z = (z << 1) ^ ((z >>> 7) * 0x11D); z ^= ((y >>> i) & 1) * x; }
    return z & 0xFF;
  }
  function divisor(degree) {
    var d = [], root = 1, i, j;
    for (i = 0; i < degree; i++) d.push(0);
    d[degree - 1] = 1;
    for (i = 0; i < degree; i++) {
      for (j = 0; j < degree; j++) { d[j] = mul(d[j], root); if (j + 1 < degree) d[j] ^= d[j + 1]; }
      root = mul(root, 2);
    }
    return d;
  }
  function remainder(data, d) {
    var r = [], i, k, factor;
    for (i = 0; i < d.length; i++) r.push(0);
    for (i = 0; i < data.length; i++) {
      factor = data[i] ^ r.shift(); r.push(0);
      for (k = 0; k < d.length; k++) r[k] ^= mul(d[k], factor);
    }
    return r;
  }
  function utf8(text) {
    var s = unescape(encodeURIComponent(text)), out = [], i;
    for (i = 0; i < s.length; i++) out.push(s.charCodeAt(i));
    return out;
  }
  function capacity(v) { var e = EC[v], n = 0, g; for (g = 1; g < e.length; g++) n += e[g][0] * e[g][1]; return n; }

  function codewords(bytes, v) {
    var bits = [], i, k, cap = capacity(v), data = [], blocks = [], e = EC[v], d = divisor(e[0]), out = [], g, b, max = 0, pos = 0;
    function put(value, n) { for (k = n - 1; k >= 0; k--) bits.push((value >>> k) & 1); }
    put(4, 4); put(bytes.length, v < 10 ? 8 : 16);
    for (i = 0; i < bytes.length; i++) put(bytes[i], 8);
    put(0, Math.min(4, cap * 8 - bits.length));
    while (bits.length % 8) bits.push(0);
    for (i = 0; i < bits.length; i += 8) { b = 0; for (k = 0; k < 8; k++) b = (b << 1) | bits[i + k]; data.push(b); }
    for (i = 0; data.length < cap; i++) data.push(i % 2 ? 0x11 : 0xEC);
    for (g = 1; g < e.length; g++)
      for (b = 0; b < e[g][0]; b++) { blocks.push({ data: data.slice(pos, pos + e[g][1]) }); pos += e[g][1]; max = Math.max(max, e[g][1]); }
    for (b = 0; b < blocks.length; b++) blocks[b].ec = remainder(blocks[b].data, d);
    for (i = 0; i < max; i++) for (b = 0; b < blocks.length; b++) if (i < blocks[b].data.length) out.push(blocks[b].data[i]);
    for (i = 0; i < e[0]; i++) for (b = 0; b < blocks.length; b++) out.push(blocks[b].ec[i]);
    return out;
  }

  function Grid(v) {
    var size = v * 4 + 17, y, x;
    this.size = size; this.m = []; this.f = [];
    for (y = 0; y < size; y++) { this.m.push([]); this.f.push([]); for (x = 0; x < size; x++) { this.m[y].push(false); this.f[y].push(false); } }
  }
  Grid.prototype.set = function (x, y, dark) { this.m[y][x] = dark; this.f[y][x] = true; };
  function functionPatterns(g, v) {
    var s = g.size, i, j, dx, dy, a = ALIGN[v], x, y;
    for (i = 0; i < s; i++) { g.set(6, i, i % 2 === 0); g.set(i, 6, i % 2 === 0); }
    [[3, 3], [s - 4, 3], [3, s - 4]].forEach(function (c) {
      for (dy = -4; dy <= 4; dy++) for (dx = -4; dx <= 4; dx++) {
        var d = Math.max(Math.abs(dx), Math.abs(dy)); x = c[0] + dx; y = c[1] + dy;
        if (x >= 0 && x < s && y >= 0 && y < s) g.set(x, y, d !== 2 && d !== 4);
      }
    });
    for (i = 0; i < a.length; i++) for (j = 0; j < a.length; j++) {
      if ((i === 0 && j === 0) || (i === 0 && j === a.length - 1) || (i === a.length - 1 && j === 0)) continue;
      for (dy = -2; dy <= 2; dy++) for (dx = -2; dx <= 2; dx++) g.set(a[i] + dx, a[j] + dy, Math.max(Math.abs(dx), Math.abs(dy)) !== 1);
    }
    formatBits(g, 0);
    if (v >= 7) {
      var r = v, bits;
      for (i = 0; i < 12; i++) r = (r << 1) ^ ((r >>> 11) * 0x1F25);
      bits = v << 12 | r;
      for (i = 0; i < 18; i++) { var dark = ((bits >>> i) & 1) === 1; x = s - 11 + i % 3; y = Math.floor(i / 3); g.set(x, y, dark); g.set(y, x, dark); }
    }
  }
  /* Error correction M (00) and the mask, BCH-protected. */
  function formatBits(g, mask) {
    var data = mask, r = data, bits, i, s = g.size;
    for (i = 0; i < 10; i++) r = (r << 1) ^ ((r >>> 9) * 0x537);
    bits = ((data << 10) | r) ^ 0x5412;
    function bit(k) { return ((bits >>> k) & 1) === 1; }
    for (i = 0; i <= 5; i++) g.set(8, i, bit(i));
    g.set(8, 7, bit(6)); g.set(8, 8, bit(7)); g.set(7, 8, bit(8));
    for (i = 9; i < 15; i++) g.set(14 - i, 8, bit(i));
    for (i = 0; i < 8; i++) g.set(s - 1 - i, 8, bit(i));
    for (i = 8; i < 15; i++) g.set(8, s - 15 + i, bit(i));
    g.set(8, s - 8, true);
  }
  function place(g, data) {
    var s = g.size, i = 0, right, vert, j, x, y, up;
    for (right = s - 1; right >= 1; right -= 2) {
      if (right === 6) right = 5;
      for (vert = 0; vert < s; vert++) for (j = 0; j < 2; j++) {
        x = right - j; up = ((right + 1) & 2) === 0; y = up ? s - 1 - vert : vert;
        if (!g.f[y][x]) { g.m[y][x] = i < data.length * 8 && ((data[i >>> 3] >>> (7 - (i & 7))) & 1) === 1; i++; }
      }
    }
  }
  function masked(mask, x, y) {
    switch (mask) {
    case 0: return (x + y) % 2 === 0;
    case 1: return y % 2 === 0;
    case 2: return x % 3 === 0;
    case 3: return (x + y) % 3 === 0;
    case 4: return (Math.floor(x / 3) + Math.floor(y / 2)) % 2 === 0;
    case 5: return x * y % 2 + x * y % 3 === 0;
    case 6: return (x * y % 2 + x * y % 3) % 2 === 0;
    default: return ((x + y) % 2 + x * y % 3) % 2 === 0;
    }
  }
  function applyMask(g, mask) {
    var x, y;
    for (y = 0; y < g.size; y++) for (x = 0; x < g.size; x++) if (!g.f[y][x] && masked(mask, x, y)) g.m[y][x] = !g.m[y][x];
  }
  function penalty(g) {
    var s = g.size, p = 0, x, y, run, dark = 0, line, k;
    function lines(get) {
      var all = [], i, j, row;
      for (i = 0; i < s; i++) { row = ''; for (j = 0; j < s; j++) row += get(i, j) ? '1' : '0'; all.push(row); }
      return all;
    }
    var rows = lines(function (i, j) { return g.m[i][j]; }).concat(lines(function (i, j) { return g.m[j][i]; }));
    for (k = 0; k < rows.length; k++) {
      line = rows[k]; run = 1;
      for (x = 1; x <= s; x++) {
        if (x < s && line.charAt(x) === line.charAt(x - 1)) run++;
        else { if (run >= 5) p += run - 2; run = 1; }
      }
      p += 40 * (line.split('10111010000').length - 1 + line.split('00001011101').length - 1);
    }
    for (y = 0; y < s - 1; y++) for (x = 0; x < s - 1; x++) {
      var c = g.m[y][x];
      if (c === g.m[y][x + 1] && c === g.m[y + 1][x] && c === g.m[y + 1][x + 1]) p += 3;
    }
    for (y = 0; y < s; y++) for (x = 0; x < s; x++) if (g.m[y][x]) dark++;
    return p + Math.floor(Math.abs(dark * 20 - s * s * 10) / (s * s)) * 10;
  }

  /* Rows of booleans (true = dark), without the quiet zone. */
  function matrix(text) {
    var bytes = utf8(text), v, data, best = null, bestScore = 0, mask, g, score;
    for (v = 1; v <= 10 && capacity(v) < bytes.length + (v < 10 ? 2 : 3); v++) {}
    if (v > 10) throw new Error('Text too long for a QR code');
    data = codewords(bytes, v);
    for (mask = 0; mask < 8; mask++) {
      g = new Grid(v); functionPatterns(g, v); place(g, data); applyMask(g, mask); formatBits(g, mask);
      score = penalty(g);
      if (!best || score < bestScore) { best = g; bestScore = score; }
    }
    return best.m;
  }
  /* Draws the code centered on the canvas: dark modules on white, 4-module quiet zone. */
  function draw(canvas, text) {
    var m = matrix(text), ctx = canvas.getContext('2d'), n = m.length + 8, cell = Math.floor(Math.min(canvas.width, canvas.height) / n),
      off = Math.floor((canvas.width - cell * n) / 2), x, y;
    ctx.fillStyle = '#fff'; ctx.fillRect(0, 0, canvas.width, canvas.height);
    ctx.fillStyle = '#000';
    for (y = 0; y < m.length; y++) for (x = 0; x < m.length; x++) if (m[y][x]) ctx.fillRect(off + (x + 4) * cell, off + (y + 4) * cell, cell, cell);
    return m.length;
  }
  global.AirTizenQR = { matrix: matrix, draw: draw };
})(window);
