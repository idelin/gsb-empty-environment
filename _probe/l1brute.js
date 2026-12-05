const fs = require('fs');

function build(h) {
  const a = [h, 0];
  const w16 = (v) => a.push(v & 255, (v >> 8) & 255);
  const w32 = (v) => a.push(v & 255, (v >> 8) & 255, (v >> 16) & 255, (v >>> 24) & 255);
  for (const c of '-lh0-') a.push(c.charCodeAt(0));
  w32(3);
  w32(1);
  w32(0x5a000000);
  a.push(0x20, 1, 1, 'a'.charCodeAt(0));
  w16(0);
  a.push('U'.charCodeAt(0));
  w16(0);
  let sum = 0;
  for (let i = 2; i < a.length; ++i) sum += a[i];
  a[1] = sum & 255;
  fs.writeFileSync(`_probe/l1b_${h}.lzh`, Buffer.concat([Buffer.from(a), Buffer.from('ABC'), Buffer.from([0])]));
}

for (let h = 20; h <= 28; ++h) build(h);
