const fs = require('fs');

function make(level, hMode) {
  const a = [0, 0];
  const w16 = (v) => a.push(v & 255, (v >> 8) & 255);
  const w32 = (v) => a.push(v & 255, (v >> 8) & 255, (v >> 16) & 255, (v >>> 24) & 255);
  for (const c of '-lh0-') a.push(c.charCodeAt(0));
  w32(3);
  w32(1);
  w32(0x5a000000);
  a.push(0x20, level);
  a.push(1, 'a'.charCodeAt(0));
  w16(0);
  a.push('U'.charCodeAt(0));
  w16(0);
  const total = a.length;
  a[0] = hMode === 'minus2' ? total - 2 : total;
  let sum = 0;
  for (let i = 2; i < total; ++i) sum += a[i];
  a[1] = sum & 255;
  fs.writeFileSync(`_probe/l1_${hMode}.lzh`, Buffer.concat([Buffer.from(a), Buffer.from('A'), Buffer.from([0])]));
  console.log(hMode, total, a[0], a[1]);
}

make(1, 'minus2');
make(1, 'total');
