const fs = require('fs');

function make(headerCrc) {
  const a = [];
  const w16 = (v) => a.push(v & 255, (v >> 8) & 255);
  const w32 = (v) => a.push(v & 255, (v >> 8) & 255, (v >> 16) & 255, (v >>> 24) & 255);
  w16(0);
  w16(headerCrc);
  for (const c of '-lh0-') a.push(c.charCodeAt(0));
  w32(1);
  w32(1);
  w32(0x5a000000);
  a.push(0x20, 2);
  w16(0);
  a.push('U'.charCodeAt(0));
  w16(0);
  const h = a.length;
  a[0] = h & 255;
  a[1] = (h >> 8) & 255;
  fs.writeFileSync('_probe/l2h_' + headerCrc.toString(16) + '.lzh',
    Buffer.concat([Buffer.from(a), Buffer.from('A'), Buffer.from([0, 0])]));
}

make(0);
