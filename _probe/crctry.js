const fs = require('fs');

function crc16(data, init, xorout) {
  let crc = init;
  for (const b of data) {
    crc ^= b;
    for (let i = 0; i < 8; ++i) crc = (crc & 1) ? ((crc >> 1) ^ 0xa001) : (crc >> 1);
  }
  return (crc ^ xorout) & 0xffff;
}

const base = fs.readFileSync('_probe/l2data_crc0.lzh');
const data = Buffer.from('A');
const vals = {
  i0x0: crc16(data, 0, 0),
  i0xffff: crc16(data, 0xffff, 0),
  i0xfffx: crc16(data, 0xffff, 0xffff),
  i0x0x: crc16(data, 0, 0xffff),
};
for (const [name, crc] of Object.entries(vals)) {
  const out = Buffer.from(base);
  out[21] = crc & 255;
  out[22] = crc >> 8;
  fs.writeFileSync('_probe/c_' + name + '.lzh', out);
  console.log(name, crc.toString(16));
}
