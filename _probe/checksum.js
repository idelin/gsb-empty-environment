const fs = require('fs');

const base = fs.readFileSync('_probe/l0.lzh');
const h = base[0];
const variants = {
  all: 0,
  from1: 1,
  from2: 2,
  from0minus1: 0,
  from2tohIncl: 2,
  from2tohMinus3: 2,
};
for (const [name, start] of Object.entries(variants)) {
  let sum = 0;
  let end = h;
  if (name === 'from0minus1') end = h - 1;
  if (name === 'from2tohIncl') end = h + 1;
  if (name === 'from2tohMinus3') end = h - 3;
  for (let i = start; i < end; ++i) sum += base[i];
  const out = Buffer.from(base);
  out[1] = sum & 255;
  fs.writeFileSync('_probe/sum_' + name + '.lzh', Buffer.concat([out, Buffer.from([0])]));
  console.log(name, start, end, out[1].toString(16));
}
