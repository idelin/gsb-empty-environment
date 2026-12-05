const fs = require('fs');

function crc16(data, init = 0, xorout = 0, poly = 0xa001) {
  let crc = init;
  for (const b of data) {
    crc ^= b;
    for (let i = 0; i < 8; ++i) crc = (crc & 1) ? ((crc >> 1) ^ poly) : (crc >> 1);
  }
  return (crc ^ xorout) & 0xffff;
}

const src = fs.readFileSync('_probe/l2ext_4_true.lzh');
const h = src[0] | (src[1] << 8);
const field = 21;
const candidates = {};
for (const [name, data] of Object.entries({
  data: Buffer.from('A'),
  hdr0: src.subarray(0, h),
  hdr2: src.subarray(2, h),
  hdr4: src.subarray(4, h),
  hdrNoField: Buffer.concat([src.subarray(0, field), src.subarray(field + 2, h)]),
  hdr2NoField: Buffer.concat([src.subarray(2, field), src.subarray(field + 2, h)]),
})) {
  for (const init of [0, 0xffff]) {
    for (const xorout of [0, 0xffff]) {
      candidates[`${name}_${init}_${xorout}`] = crc16(data, init, xorout);
    }
  }
}
for (const [name, crc] of Object.entries(candidates)) {
  const out = Buffer.from(src);
  out[field] = crc & 255;
  out[field + 1] = crc >> 8;
  fs.writeFileSync('_probe/l2c_' + name + '.lzh', out);
}
console.log(Object.keys(candidates).length);
