const fs = require('fs');

function crc16(data) {
  let crc = 0;
  for (const b of data) {
    crc ^= b;
    for (let i = 0; i < 8; ++i) {
      crc = (crc & 1) ? ((crc >> 1) ^ 0xa001) : (crc >> 1);
    }
  }
  return crc;
}

function make(crcAt) {
  const a = [];
  const w16 = (v) => a.push(v & 255, (v >> 8) & 255);
  const w32 = (v) => a.push(v & 255, (v >> 8) & 255, (v >> 16) & 255, (v >>> 24) & 255);
  w16(0);
  if (crcAt === 2) {
    w16(0);
  }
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
  const bodyOffset = crcAt === 2 ? 4 : 2;
  // file CRC field is fixed relative to method start
  a[bodyOffset + 19] = crc16(Buffer.from('A')) & 255;
  a[bodyOffset + 20] = (crc16(Buffer.from('A')) >> 8) & 255;
  fs.writeFileSync('_probe/l2data_crc' + crcAt + '.lzh', Buffer.concat([Buffer.from(a), Buffer.from('A'), Buffer.from([0, 0])]));
  console.log(crcAt, h, crc16(Buffer.from('A')).toString(16));
}

make(0);
make(2);
