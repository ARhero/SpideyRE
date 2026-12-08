// List (and optionally extract) a Spider-Man PC .pkr archive. Usage: node pkr_list.mjs <pkr> [filter] [outDir]
import fs from 'fs'; import zlib from 'zlib'; import path from 'path';
const [,, file, filter = '', outDir] = process.argv;
const fd = fs.openSync(file, 'r');
const rd = (off, len) => { const b = Buffer.alloc(len); fs.readSync(fd, b, 0, len, off); return b; };
const h = rd(0, 8); const dirOff = h.readUInt32LE(4);
const f = rd(dirOff, 12); const numDirs = f.readUInt32LE(4), numFiles = f.readUInt32LE(8);
const dirs = rd(dirOff + 12, numDirs * 0x28); const files = rd(dirOff + 12 + numDirs * 0x28, numFiles * 0x34);
const cstr = (b) => b.toString('latin1').split('\0')[0];
let fi = 0;
for (let d = 0; d < numDirs; d++) {
  const db = dirs.subarray(d * 0x28, d * 0x28 + 0x28); const dn = cstr(db.subarray(0, 0x20));
  const first = db.readUInt32LE(0x20), n = db.readUInt32LE(0x24);
  for (let k = 0; k < n; k++) {
    const e = files.subarray((first + k) * 0x34, (first + k) * 0x34 + 0x34);
    const name = cstr(e.subarray(0, 0x20)); const comp = e.readInt32LE(0x24), off = e.readUInt32LE(0x28), usz = e.readUInt32LE(0x2c), csz = e.readUInt32LE(0x30);
    const full = dn + name;
    if (filter && !full.toLowerCase().includes(filter.toLowerCase())) continue;
    console.log(full, comp, usz, csz);
    if (outDir) {
      let data = rd(off, comp === -2 ? usz : csz);
      if (comp !== -2) data = zlib.inflateSync(data);
      const out = path.join(outDir, full.split(/[\\/:]/).join('_')); fs.writeFileSync(out, data);
    }
  }
}
