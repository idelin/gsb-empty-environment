const fs = require('fs');

function w16(a, v) {
  a.push(v & 255, (v >> 8) & 255);
}

function w32(a, v) {
  a.push(v & 255, (v >> 8) & 255, (v >> 16) & 255, (v >>> 24) & 255);
}

function build(level, options) {
  const name = options.name || 'a';
  const dir = options.dir || false;
  const ext = options.ext || [];
  const dataLength = options.dataLength || 0;
  const extWidth = level >= 3 ? 4 : 2;
  const a = [];
  if (level === 0 || level === 1) {
    a.push(0, 0);
  } else if (level === 2) {
    w16(a, 0);
  } else {
    w32(a, 4);
    w32(a, 0);
  }
  for (const c of dir ? '-lhd-' : '-lh0-') a.push(c.charCodeAt(0));
  w32(a, dataLength);
  w32(a, dataLength);
  w32(a, 0x5a000000);
  a.push(0x20, level);
  if (level === 0 || level === 1) {
    a.push(name.length);
    for (const c of name) a.push(c.charCodeAt(0));
  }
  w16(a, 0);
  if (level >= 1) a.push('U'.charCodeAt(0));

  const exts = [];
  for (const [type, data] of ext) {
    const sz = extWidth + 1 + data.length + extWidth;
    exts.push({size: sz, type, data});
  }
  if (level !== 0 && exts.length === 0) {
    if (level >= 3) w32(a, 0); else w16(a, 0);
  }
  for (let i = 0; i < exts.length; ++i) {
    const e = exts[i];
    if (level >= 3) w32(a, e.size); else w16(a, e.size);
    a.push(e.type);
    for (const b of e.data) a.push(b);
    if (level >= 3) w32(a, i + 1 < exts.length ? exts[i + 1].size : 0);
    else w16(a, i + 1 < exts.length ? exts[i + 1].size : 0);
  }

  const hsize = a.length;
  if (level === 0 || level === 1) {
    a[0] = hsize & 255;
    let sum = 0;
    for (let i = 2; i < hsize; ++i) sum += a[i];
    a[1] = sum & 255;
  } else if (level === 2) {
    a[0] = hsize & 255;
    a[1] = (hsize >> 8) & 255;
  } else {
    a[4] = hsize & 255;
    a[5] = (hsize >> 8) & 255;
    a[6] = (hsize >> 16) & 255;
    a[7] = (hsize >>> 24) & 255;
  }
  // Level 1's packed size includes the extension header area.
  let packed = dataLength;
  if (level === 1) packed += extWidth + exts.reduce((n, e) => n + e.size, 0);
  const packedOffset = level === 0 || level === 1 ? 7 : (level === 2 ? 7 : 13);
  a[packedOffset] = packed & 255;
  a[packedOffset + 1] = (packed >> 8) & 255;
  a[packedOffset + 2] = (packed >> 16) & 255;
  a[packedOffset + 3] = (packed >>> 24) & 255;
  const out = Buffer.from(a);
  if (dataLength > 0) {
    const data = Buffer.alloc(dataLength, 0x41);
    return Buffer.concat([out, data]);
  }
  return out;
}

const samples = {
  l0: build(0, {name: 'a', dataLength: 1}),
  l1: build(1, {name: 'a', dataLength: 1}),
  l1dir: build(1, {name: 'a', dataLength: 1, ext: [[2, Buffer.from([0x64, 0x69, 0x72, 0xff])], [1, Buffer.from('file.txt')]]}),
  l2: build(2, {dataLength: 1, ext: [[1, Buffer.from('a')], [2, Buffer.from([0x64, 0x69, 0x72, 0xff])]]}),
  l3: build(3, {dataLength: 1, ext: [[1, Buffer.from('a')], [2, Buffer.from([0x64, 0x69, 0x72, 0xff])]]})
};

for (const [name, data] of Object.entries(samples)) {
  fs.writeFileSync('_probe/' + name + '.lzh', data);
  console.log(name, data.length, data.subarray(0, 34).toString('hex'));
}
