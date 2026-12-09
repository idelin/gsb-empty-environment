const fs = require('fs');
const path = process.argv[2];
const lines = fs.readFileSync(path, 'utf8').split(/\r?\n/);
const vertices = [];
const faces = [];
for (const line of lines) {
  if (line.startsWith('v ')) vertices.push(line.trim().split(/\s+/).slice(1).map(Number));
  else if (line.startsWith('f ')) faces.push(line.trim().split(/\s+/).slice(1, 4).map(x => Number(x.split('/')[0]) - 1));
}
const edgeMap = new Map();
function key(a,b){ return a<b ? `${a}:${b}` : `${b}:${a}`; }
faces.forEach((f, fi) => {
  for (let e=0;e<3;e++) {
    const a=f[e], b=f[(e+1)%3], k=key(a,b);
    if (!edgeMap.has(k)) edgeMap.set(k, []);
    edgeMap.get(k).push({fi, local:e, a,b, directed:`${a}->${b}`});
  }
});
let boundary=[], nonman=[], inconsistent=[];
for (const [k, inc] of edgeMap) {
  if (inc.length===1) boundary.push([k,inc]);
  else if (inc.length!==2) nonman.push([k,inc]);
  else if (inc[0].a===inc[1].a && inc[0].b===inc[1].b) inconsistent.push([k,inc]);
}
console.log({path, vertices:vertices.length, faces:faces.length, edges:edgeMap.size, boundary:boundary.length, nonman:nonman.length, inconsistent:inconsistent.length});
function coord(id){ const p=vertices[id]; return `#${id}(${p.map(x=>x.toFixed(6)).join(',')})`; }
for (const [k,inc] of boundary.slice(0,30)) {
  const e=inc[0];
  console.log('BOUNDARY', k, 'face', e.fi+1, 'edge', e.directed, coord(e.a), coord(e.b), 'face', JSON.stringify(faces[e.fi].map(x=>x+1)));
}
for (const [k,inc] of nonman.slice(0,30)) {
  console.log('NONMAN', k, 'count', inc.length, inc.map(e=>`f${e.fi+1}:${e.directed}`).join(' '));
  const e=inc[0]; console.log('  coords', coord(e.a), coord(e.b));
}
for (const [k,inc] of inconsistent.slice(0,20)) console.log('INCONSISTENT', k, inc.map(e=>`f${e.fi+1}:${e.directed}`).join(' '));
const parent=vertices.map((_,i)=>i);
function find(x){ while(parent[x]!==x){parent[x]=parent[parent[x]];x=parent[x];} return x; }
function unite(a,b){a=find(a);b=find(b); if(a!==b) parent[b]=a;}
for (const inc of edgeMap.values()) for (const e of inc) unite(e.a,e.b);
const compMap=new Map();
faces.forEach((f,fi)=>{ const r=find(f[0]); if(!compMap.has(r)) compMap.set(r,{faces:0,verts:new Set(),edges:new Set()}); const c=compMap.get(r); c.faces++; f.forEach(v=>c.verts.add(v)); for(let e=0;e<3;e++) c.edges.add(key(f[e],f[(e+1)%3])); });
let ci=0;
for (const c of compMap.values()) {
  const chi=c.verts.size-c.edges.size-c.faces;
  console.log('COMP', ++ci, 'F',c.faces,'V',c.verts.size,'E',c.edges.size,'chi',chi);
}
