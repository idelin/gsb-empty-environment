const fs = require('fs');

function crc16(data) {
  let crc = 0;
  for (const b of data) {
    crc ^= b;
    for (let i = 0; i < 8; ++i) crc = (crc & 1) ? ((crc >> 1) ^ 0xa001) : (crc >> 1);
  }
  return crc;
}

function make(extSize, trailingTerm) {
  const a = [];
  const w16 = (v) => a.push(v & 255, (v >> 8) & 255);
  const w32 = (v) => a.push(v & 255, (v >> 8) & 255, (v >> 16) & 255, (v >>> 24) & 255);
  w16(0);
  for (const c of '-lh0-') a.push(c.charCodeAt(0));
  w32(1);
  w32(1);
  w32(0x5a000000);
  a.push(0x20, 2);
  w16(crc16(Buffer.from('A')));
  a.push('U'.charCodeAt(0));
  w16(extSize);
  a.push(1, 'a'.charCodeAt(0));
  if (trailingTerm) w16(0);
  const h = a.length;
  a[0] = h & 255;
  a[1] = (h >> 8) & 255;
  fs.writeFileSync(`_probe/l2ext_${extSize}_${trailingTerm}.lzh`, Buffer.concat([Buffer.from(a), Buffer.from('A'), Buffer.from([0, 0])]));
}

for (const sz of [3, 4, 5, 6]) {
  make(sz, false);
  make(sz, true);
}
