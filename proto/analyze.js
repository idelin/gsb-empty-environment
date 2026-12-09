const fs = require('fs');
const rows = [];
for (const path of process.argv.slice(2)) {
  for (const line of fs.readFileSync(path, 'utf8').split('\n')) {
    const m = line.match(/P=(\d+) N=(\d+) M=(\d+) m=(\d+) b=([0-9.e+-]+) k=(\d+) cl=(\d+) err=([0-9.e+-]+)/);
    if (m) rows.push({P:+m[1],N:+m[2],M:+m[3],m:+m[4],b:+m[5],k:+m[6],cl:+m[7],e:+m[8],line});
  }
}
for (const r of [...rows].sort((a,b)=>a.e-b.e).slice(0,40)) {
  console.log(`err=${r.e.toExponential(3)} m=${String(r.m).padStart(2)} beta=${r.b.toFixed(2).padStart(6)} ratio=${(r.b/r.m).toFixed(2)} N=${String(r.N).padStart(4)} M=${String(r.M).padStart(4)} cl=${r.cl} k=${r.k}`);
}
console.log('\nbest by m/cl for N=128');
for (const cl of [0,1]) for (const mm of [...new Set(rows.filter(r=>r.N===128).map(r=>r.m))].sort((a,b)=>a-b)) {
  const rr = rows.filter(r=>r.N===128&&r.cl===cl&&r.m===mm).sort((a,b)=>a.e-b.e)[0];
  console.log(`m=${String(mm).padStart(2)} best=${rr.e.toExponential(3)} beta=${rr.b.toFixed(2)} ratio=${(rr.b/mm).toFixed(2)}`);
}
