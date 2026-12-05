const fs = require('fs');

function base(level, headerExtra) {
  const a = [];
  const w16 = (v) => a.push(v & 255, (v >> 8) & 255);
  const w32 = (v) => a.push(v & 255, (v >> 8) & 255, (v >> 16) & 255, (v >>> 24) & 255);
  if (level === 2) w16(0); else w32(0);
  for (const c of '-lh0-') a.push(c.charCodeAt(0));
  w32(0);
  w32(0);
  w32(0x5a000000);
  a.push(0x20, level);
  w16(0);
  a.push('U'.charCodeAt(0));
  return a;
}

for (const layout of ['p1', 'p2', 'p3']) {
  for (let x = 1; x <= 12; ++x) {
    const a = base(2);
    const type = 1;
    const name = 'a'.charCodeAt(0);
    if (layout === 'p1') {
      a.push(x & 255, (x >> 8) & 255, type, name, 0, 0);
    } else if (layout === 'p2') {
      a.push(type, name, x & 255, (x >> 8) & 255);
    } else {
      a.push(x & 255, (x >> 8) & 255, type, name);
    }
    const h = a.length;
    a[0] = h & 255;
    a[1] = (h >> 8) & 255;
    fs.writeFileSync(`_probe/e2_${layout}_${x}.lzh`, Buffer.concat([Buffer.from(a), Buffer.from([0, 0])]));
  }
}

const plain = base(2);
plain.push(0, 0);
const plainH = plain.length;
plain[0] = plainH & 255;
plain[1] = (plainH >> 8) & 255;
fs.writeFileSync('_probe/e2_plain.lzh', Buffer.concat([Buffer.from(plain), Buffer.from([0, 0])]));
