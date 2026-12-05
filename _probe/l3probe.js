const fs = require('fs');

function crc16(data, init = 0, xorout = 0) {
  let crc = init;
  for (const b of data) {
    crc ^= b;
    for (let i = 0; i < 8; ++i) crc = (crc & 1) ? ((crc >> 1) ^ 0xa001) : (crc >> 1);
  }
  return (crc ^ xorout) & 0xffff;
}

function make(wordSize, hcrc, options = {}) {
  const a = [];
  const w16 = (v) => a.push(v & 255, (v >> 8) & 255);
  const w32 = (v) => a.push(v & 255, (v >> 8) & 255, (v >> 16) & 255, (v >>> 24) & 255);
  w32(wordSize);
  w32(0);
  w16(hcrc);
  for (const c of '-lh0-') a.push(c.charCodeAt(0));
  w32(options.packed ?? 0);
  w32(options.original ?? 0);
  w32(0x5a000000);
  a.push(0x20, 3);
  w16(options.fileCrc ?? 0);
  a.push('U'.charCodeAt(0));
  w32(0);
  const h = a.length;
  a[4] = h & 255;
  a[5] = (h >> 8) & 255;
  a[6] = (h >> 16) & 255;
  a[7] = (h >> 24) & 255;
  fs.writeFileSync(`_probe/l3_${wordSize}_${hcrc}_${options.tag || ''}.lzh`,
    Buffer.concat([Buffer.from(a), options.data || Buffer.alloc(0), Buffer.from([0])]));
  console.log(wordSize, hcrc, h);
}

make(4, 0);
make(2, 0);
make(4, crc16(Buffer.from('A')));
make(4, crc16(Buffer.from('A'), 0xffff));
