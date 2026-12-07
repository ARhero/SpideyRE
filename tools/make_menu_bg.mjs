// Widescreen menu background from the game's menubg texture (dumped by SpideyMod).
// The 4:3 art is scaled to the target height, then cut along a ring around the emblem: the inside stays
// centred, the outside (side markings) moves out to the screen edges, and the gap is filled with each
// row's plain scanline colour, so the horizontal bars between emblem and markings get longer.
// Usage: node make_menu_bg.mjs [src.bmp] [width] [height] [out.bmp]
import fs from 'fs';

const [,, src = 'C:/SpideyRE/game-work/SpideyMod/menubg_dump_0.bmp', W0 = '2560', H0 = '1440',
  out = 'C:/SpideyRE/game-work/SpideyMod/menu_bg.bmp'] = process.argv;
const W = +W0, H = +H0;

function readBmp(path) {
  const b = fs.readFileSync(path);
  const w = b.readInt32LE(18), hr = b.readInt32LE(22), h = Math.abs(hr), off = b.readUInt32LE(10), bpp = b.readUInt16LE(28);
  const st = ((w * bpp / 8) + 3) & ~3, px = new Float32Array(w * h * 3);
  for (let y = 0; y < h; y++) {
    const row = off + st * (hr > 0 ? h - 1 - y : y);
    for (let x = 0; x < w; x++) {
      const o = row + x * bpp / 8, i = (y * w + x) * 3;
      px[i] = b[o + 2]; px[i + 1] = b[o + 1]; px[i + 2] = b[o];
    }
  }
  return { w, h, px };
}
function writeBmp(path, w, h, px) {
  const st = (w * 3 + 3) & ~3, b = Buffer.alloc(54 + st * h);
  b.write('BM'); b.writeUInt32LE(b.length, 2); b.writeUInt32LE(54, 10); b.writeUInt32LE(40, 14);
  b.writeInt32LE(w, 18); b.writeInt32LE(h, 22); b.writeUInt16LE(1, 26); b.writeUInt16LE(24, 28); b.writeUInt32LE(st * h, 34);
  for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) {
    const o = 54 + st * (h - 1 - y) + x * 3, i = (y * w + x) * 3;
    const c = (v) => Math.max(0, Math.min(255, Math.round(v)));
    b[o] = c(px[i + 2]); b[o + 1] = c(px[i + 1]); b[o + 2] = c(px[i]);
  }
  fs.writeFileSync(path, b);
}
// Bilinear resize.
function resize(img, w, h) {
  const out = new Float32Array(w * h * 3);
  for (let y = 0; y < h; y++) {
    const fy = Math.min(img.h - 1, Math.max(0, (y + 0.5) * img.h / h - 0.5)), y0 = Math.floor(fy), y1 = Math.min(img.h - 1, y0 + 1), ay = fy - y0;
    for (let x = 0; x < w; x++) {
      const fx = Math.min(img.w - 1, Math.max(0, (x + 0.5) * img.w / w - 0.5)), x0 = Math.floor(fx), x1 = Math.min(img.w - 1, x0 + 1), ax = fx - x0;
      for (let c = 0; c < 3; c++) {
        const p = (xx, yy) => img.px[(yy * img.w + xx) * 3 + c];
        out[(y * w + x) * 3 + c] = (p(x0, y0) * (1 - ax) + p(x1, y0) * ax) * (1 - ay) + (p(x0, y1) * (1 - ax) + p(x1, y1) * ax) * ay;
      }
    }
  }
  return { w, h, px: out };
}

const art = resize(readBmp(src), Math.round(H * 4 / 3), H);
const extra = Math.max(0, W - art.w), extraL = Math.floor(extra / 2), extraR = extra - extraL;

// Ring cut: per row, the emblem's outer extent (red pixels and their glow, R > 0.55*B), dilated over
// nearby rows and widened by a margin, gives a smooth ring around the emblem. Inside the ring stays
// centred, outside moves out to the screen edges, and the gap is filled with the row's plain colour.
const isEmb = (row, x) => row[x * 3] > 0.55 * row[x * 3 + 2] + 4;
const isPlain = (row, x) => { const r = row[x * 3], g = row[x * 3 + 1], b = row[x * 3 + 2]; return b >= 62 && r < 0.55 * b && g < 40; };
// The emblem is the connected red region grown from its body on the centre column; the side markings
// have red outlines too but are not connected to it, so they stay outside the ring.
const mask = new Uint8Array(art.w * art.h);
{
  const cx = Math.round(art.w / 2); let sy = -1;
  for (let y = 0; y < art.h; y++) if (isEmb(art.px.subarray(y * art.w * 3, (y + 1) * art.w * 3), cx)) { sy = y; break; }
  const st = [sy * art.w + cx]; mask[st[0]] = 1;
  while (st.length) {
    const i = st.pop(), x = i % art.w, y = (i / art.w) | 0;
    for (const [dx, dy] of [[1, 0], [-1, 0], [0, 1], [0, -1]]) {
      const nx = x + dx, ny = y + dy; if (nx < 0 || ny < 0 || nx >= art.w || ny >= art.h) continue;
      const j = ny * art.w + nx;
      if (!mask[j] && art.px[j * 3] > 0.55 * art.px[j * 3 + 2] + 4) { mask[j] = 1; st.push(j); }
    }
  }
}
const ext = [];
for (let y = 0; y < art.h; y++) {
  let l = -1, r = -1;
  for (let x = 0; x < art.w; x++) if (mask[y * art.w + x]) { if (l < 0) l = x; r = x; }
  ext.push([l, r]);
}
const win = Math.round(art.h * 0.03), margin = Math.round(art.w * 0.012);
const cuts = [];
for (let y = 0; y < art.h; y++) {
  let l = Infinity, r = -Infinity;
  for (let k = Math.max(0, y - win); k <= Math.min(art.h - 1, y + win); k++) {
    if (ext[k][0] >= 0) l = Math.min(l, ext[k][0]);
    if (ext[k][1] >= 0) r = Math.max(r, ext[k][1]);
  }
  if (l === Infinity) l = r = art.w / 2;     // above/below the emblem the ring closes in the middle
  cuts.push([Math.max(1, Math.round(l - margin)), Math.min(art.w - 1, Math.round(r + margin))]);
}
// Smooth the ring so it is one curve, not a staircase.
for (let pass = 0; pass < 3; pass++) for (let y = 1; y < art.h - 1; y++) for (const s of [0, 1])
  cuts[y][s] = Math.round((cuts[y - 1][s] + 2 * cuts[y][s] + cuts[y + 1][s]) / 4);

const outPx = new Float32Array(W * H * 3);
for (let y = 0; y < H; y++) {
  const row = art.px.subarray(y * art.w * 3, (y + 1) * art.w * 3);
  const [cl, cr] = cuts[y];
  // Row's plain colour: mean of the plain pixels in the row.
  let n = 0; const fill = [0, 0, 0];
  for (let x = 0; x < art.w; x++) if (isPlain(row, x)) { n++; for (let c = 0; c < 3; c++) fill[c] += row[x * 3 + c]; }
  if (n) for (let c = 0; c < 3; c++) fill[c] /= n; else for (let c = 0; c < 3; c++) fill[c] = row[cl * 3 + c];
  let o = y * W * 3;
  const put = (x) => { outPx[o++] = row[x * 3]; outPx[o++] = row[x * 3 + 1]; outPx[o++] = row[x * 3 + 2]; };
  // Gap: blend from the colour at the outer side of the cut, through the row's plain colour, to the colour
  // at the inner side, so the soft glow around the emblem fades out without a seam.
  const putFill = (a, b, t) => {
    for (let c = 0; c < 3; c++) {
      const ea = row[a * 3 + c], eb = row[b * 3 + c];
      outPx[o++] = t < 0.5 ? ea + (fill[c] - ea) * Math.min(1, t * 4) : eb + (fill[c] - eb) * Math.min(1, (1 - t) * 4);
    }
  };
  for (let x = 0; x < cl; x++) put(x);
  for (let i = 0; i < extraL; i++) putFill(cl - 1, cl, (i + 0.5) / extraL);
  for (let x = cl; x < cr; x++) put(x);
  for (let i = 0; i < extraR; i++) putFill(cr - 1, cr, (i + 0.5) / extraR);
  for (let x = cr; x < art.w; x++) put(x);
}
writeBmp(out, W, H, outPx);
console.log(`saved ${out} (${W}x${H}); ring left ${Math.min(...cuts.map(c => c[0]))}..${Math.max(...cuts.map(c => c[0]))}, right ${Math.min(...cuts.map(c => c[1]))}..${Math.max(...cuts.map(c => c[1]))} of ${art.w}`);
