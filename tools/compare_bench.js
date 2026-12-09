const fs = require('fs');
function load(path) {
  const text = fs.readFileSync(path, 'utf8');
  return JSON.parse(text.slice(text.indexOf('{'), text.lastIndexOf('}') + 1));
}
const a = load(process.argv[2]);
const b = load(process.argv[3]);
let maxRel = 0;
for (let i = 0; i < a.results.length; ++i) {
  const wa = a.results[i].weight;
  const wb = b.results[i].weight;
  const rel = Math.abs(wa - wb) / Math.max(1, Math.abs(wa), Math.abs(wb));
  maxRel = Math.max(maxRel, rel);
  if (rel > 1e-12 || a.results[i].count !== b.results[i].count) {
    console.log(i, 'R', a.results[i].radius, 'tiny', wa, a.results[i].count,
      'full', wb, b.results[i].count, 'rel', rel,
      'centers', a.results[i].cx, a.results[i].cy, '|', b.results[i].cx, b.results[i].cy);
  }
}
console.log('maxRel', maxRel);
