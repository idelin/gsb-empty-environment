#!/usr/bin/env node
'use strict';

const { spawnSync } = require('node:child_process');

function makeRng(seed) {
  let x = seed >>> 0;
  return () => {
    x ^= x << 13;
    x ^= x >>> 17;
    x ^= x << 5;
    return (x >>> 0) / 0x100000000;
  };
}

function permutations(items) {
  if (items.length <= 1) return [items.slice()];
  const out = [];
  for (let i = 0; i < items.length; ++i) {
    const rest = items.slice(0, i).concat(items.slice(i + 1));
    for (const p of permutations(rest)) out.push([items[i], ...p]);
  }
  return out;
}

function components(n, adj) {
  const seen = new Uint8Array(n);
  const out = [];
  for (let s = 0; s < n; ++s) {
    if (seen[s]) continue;
    const stack = [s];
    seen[s] = 1;
    const vs = [];
    const es = new Set();
    while (stack.length) {
      const v = stack.pop();
      vs.push(v);
      for (const [w, id] of adj[v]) {
        es.add(id);
        if (!seen[w]) {
          seen[w] = 1;
          stack.push(w);
        }
      }
    }
    out.push({ vs, es: [...es] });
  }
  return out;
}

function planarComponent(vs, edgeIds, edges) {
  const vset = new Set(vs);
  const local = [...vset];
  const index = new Map(local.map((v, i) => [v, i]));
  const n = local.length;
  const m = edgeIds.length;
  if (n <= 2) return true;
  if (m > 3 * n - 6) return false;

  const adj = Array.from({ length: n }, () => []);
  const eu = [];
  const ev = [];
  for (const id of edgeIds) {
    const e = edges[id];
    const a = index.get(e[0]);
    const b = index.get(e[1]);
    const ei = eu.length;
    eu.push(a);
    ev.push(b);
    adj[a].push(b);
    adj[b].push(a);
  }

  const options = [];
  let total = 1;
  for (let v = 0; v < n; ++v) {
    const neigh = adj[v].slice().sort((a, b) => a - b);
    if (neigh.length <= 1) {
      options.push([neigh]);
      continue;
    }
    const first = neigh[0];
    const rest = neigh.slice(1);
    const perms = permutations(rest).map((p) => [first, ...p]);
    options.push(perms);
    total *= perms.length;
    if (total > 2000000) return null;
  }

  const target = m - n + 2;
  const order = new Int32Array(n);
  const dart = Array.from({ length: n }, () => new Int32Array(n).fill(-1));
  for (let e = 0; e < m; ++e) {
    dart[eu[e]][ev[e]] = e * 2;
    dart[ev[e]][eu[e]] = e * 2 + 1;
  }
  const succ = Array.from({ length: n }, () => new Int32Array(n).fill(-1));

  function check() {
    for (let v = 0; v < n; ++v) {
      const a = options[v][order[v]];
      if (a.length === 0) continue;
      for (let i = 0; i < a.length; ++i) {
        succ[v][a[i]] = a[(i + 1) % a.length];
      }
    }
    const seen = new Set();
    let faces = 0;
    for (let e = 0; e < m; ++e) {
      for (let side = 0; side < 2; ++side) {
        const h = e * 2 + side;
        if (seen.has(h)) continue;
        ++faces;
        let cur = h;
        while (!seen.has(cur)) {
          seen.add(cur);
          const ce = cur >> 1;
          const from = cur & 1 ? ev[ce] : eu[ce];
          const to = cur & 1 ? eu[ce] : ev[ce];
          const nxt = succ[to][from];
          if (nxt < 0) return false;
          cur = dart[to][nxt];
          if (cur < 0) return false;
        }
      }
    }
    return faces === target;
  }

  function rec(v) {
    if (v === n) return check();
    for (let i = 0; i < options[v].length; ++i) {
      order[v] = i;
      if (rec(v + 1)) return true;
    }
    return false;
  }

  const oldLog = console.log;
  return rec(0);
}

function isPlanarBrute(n, edges) {
  const simple = new Map();
  const adj = Array.from({ length: n }, () => []);
  const dedup = [];
  for (const [u, v] of edges) {
    if (u === v) continue;
    const a = Math.min(u, v);
    const b = Math.max(u, v);
    const key = a * 100000 + b;
    if (simple.has(key)) continue;
    simple.set(key, dedup.length);
    dedup.push([a, b]);
    adj[a].push([b, dedup.length - 1]);
    adj[b].push([a, dedup.length - 1]);
  }
  for (const c of components(n, adj)) {
    const r = planarComponent(c.vs, c.es, dedup);
    if (r === null) return null;
    if (!r) return false;
  }
  return true;
}

function runCli(binary, n, edges) {
  const input = `${n} ${edges.length}\n${edges.map((e) => `${e[0]} ${e[1]}`).join('\n')}\n`;
  const p = spawnSync(binary, ['--decision'], { input, encoding: 'utf8' });
  if (p.status !== 0) throw new Error(p.stderr || `exit ${p.status}`);
  return p.stdout.trim() === 'PLANAR';
}

function main() {
  const binary = process.argv[2] || './build/planarity_cli';
  const count = Number(process.argv[3] || '1000');
  const rng = makeRng(0x9e3779b9);
  for (let it = 0; it < count; ++it) {
    const n = 1 + Math.floor(rng() * 7);
    const p = 0.1 + rng() * 0.6;
    const edges = [];
    for (let u = 0; u < n; ++u) {
      for (let v = u; v < n; ++v) {
        if (rng() < p * (u === v ? 0.08 : 1)) {
          edges.push([u, v]);
          if (rng() < 0.04) edges.push([u, v]);
        }
      }
    }
    const oracle = isPlanarBrute(n, edges);
    if (oracle === null) continue;
    const got = runCli(binary, n, edges);
    if (got !== oracle) {
      console.error('MISMATCH', { it, n, oracle, got, edges });
      process.exit(1);
    }
  }
  console.log(`fuzz ok (${count} iterations)`);
}

if (require.main === module) main();

module.exports = { isPlanarBrute };
