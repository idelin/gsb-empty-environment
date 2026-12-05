const fs = require('fs');

const base = fs.readFileSync('_probe/l0.lzh'); // 25-byte header + 'A' data
const ranges = {
  r2_h: (h) => [2, h - 1],
  r2_h1: (h) => [2, h],
  r2_h2: (h) => [2, h + 1],
  r1_h: (h) => [1, h - 1],
  r0_h: (h) => [0, h - 1],
};
for (let h = 22; h <= 29; ++h) {
  for (const [rn, range] of Object.entries(ranges)) {
    const [start, end] = range(h);
    if (end > base.length) continue;
    let sum = 0;
    for (let i = start; i <= end; ++i) sum += base[i];
    const out = Buffer.from(base);
    out[0] = h;
    out[1] = sum & 255;
    fs.writeFileSync(`_probe/b_${h}_${rn}.lzh`, Buffer.concat([out, Buffer.from([0])]));
  }
}
