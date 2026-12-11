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

function fail(msg, ctx) {
  if (ctx) console.error(ctx);
  throw new Error(msg);
}

function run(binary, n, edges) {
  const input = `${n} ${edges.length}\n${edges.map((e) => `${e[0]} ${e[1]}`).join('\n')}\n`;
  const p = spawnSync(binary, [], { input, encoding: 'utf8', maxBuffer: 256 * 1024 * 1024 });
  if (p.status !== 0) fail(p.stderr || `exit ${p.status}`);
  return p.stdout;
}

function parsePlanar(text, n, edges) {
  const lines = text.trim().split('\n');
  let at = 0;
  if (lines[at++] !== 'PLANAR 1') fail('not planar output');
  const N = Number(lines[at++].split(' ')[1]);
  const M = Number(lines[at++].split(' ')[1]);
  const C = Number(lines[at++].split(' ')[1]);
  if (N !== n || M !== edges.length) fail('header mismatch');
  if (lines[at++] !== 'ROTATION') fail('rotation header');
  const next = new Int32Array(2 * M).fill(-1);
  const first = new Int32Array(N).fill(-1);
  for (let v = 0; v < N; ++v) {
    const p = lines[at++].split(' ').map(Number);
    if (p[0] !== v) fail('rotation vertex');
    const deg = p[1];
    if (deg !== p.length - 2) fail('rotation degree');
    if (deg === 0) continue;
    first[v] = p[2];
    for (let i = 0; i < deg; ++i) {
      const d = p[2 + i];
      const from = d & 1 ? edges[d >> 1][1] : edges[d >> 1][0];
      if (from !== v) fail('dart tail');
      if (next[d] !== -1) fail('dart repeated in rotation');
      next[d] = p[2 + (i + 1) % deg];
    }
  }
  for (let d = 0; d < 2 * M; ++d) if (next[d] < 0) fail('dart missing from rotation');

  const faceCount = Number(lines[at++].split(' ')[1]);
  const faceRings = [];
  const ringDarts = [];
  for (let f = 0; f < faceCount; ++f) {
    const p = lines[at++].split(' ');
    if (p[0] !== 'FACE' || Number(p[1]) !== f) fail('face id');
    const rings = [];
    for (let r = 0; r < Number(p[2]); ++r) {
      const q = lines[at++].split(' ');
      if (q[0] !== 'RING' || Number(q[1]) !== q.length - 3) fail('ring length');
      const iso = Number(q[2]);
      const darts = q.slice(3).map(Number);
      if (darts.length === 0) {
        if (iso < 0 || iso >= N) fail('isolated ring');
      } else {
        if (iso !== -1) fail('nonempty isolated marker');
        for (let i = 0; i < darts.length; ++i) {
          const d = darts[i];
          const hd = (d & 1) ? edges[d >> 1][0] : edges[d >> 1][1];
          const nd = darts[(i + 1) % darts.length];
          const nt = (nd & 1) ? edges[nd >> 1][1] : edges[nd >> 1][0];
          if (hd !== nt) fail('ring is not a closed walk');
          if (ringDarts[d]) fail('dart appears in multiple rings');
          ringDarts[d] = 1;
        }
      }
      rings.push(darts);
    }
    faceRings.push(rings);
  }
  for (let d = 0; d < 2 * M; ++d) if (!ringDarts[d]) fail('dart missing from faces');

  const dual = [];
  const dl = lines[at++];
  if (!dl.startsWith('DUAL ')) fail('dual header');
  if (Number(dl.split(' ')[1]) !== M) fail('dual count');
  for (let e = 0; e < M; ++e) {
    const p = lines[at++].split(' ').map(Number);
    if (p[0] !== e) fail('dual edge id');
    dual.push([p[1], p[2]]);
  }
  if (at !== lines.length) fail('trailing planar output');

  const dartFace = new Int32Array(2 * M).fill(-1);
  for (let f = 0; f < faceCount; ++f) {
    for (const ring of faceRings[f]) for (const d of ring) dartFace[d] = f;
  }
  for (let e = 0; e < M; ++e) {
    if (dual[e][0] !== dartFace[2 * e] || dual[e][1] !== dartFace[2 * e + 1]) {
      fail('dual face mismatch');
    }
  }

  const expectedFaces = n === 0 ? 0 : 1 + edges.length - n + C;
  if (faceCount !== expectedFaces) {
    fail(`Euler face count ${faceCount} != ${expectedFaces}`);
  }
}

function verifyCertificate(lines, at, n, edges) {
  if (lines[at++] !== 'CERTIFICATE 1') fail('certificate missing');
  const type = lines[at++].split(' ')[1];
  const coreTokens = lines[at++].split(' ');
  const core = coreTokens.slice(2).map(Number);
  if (Number(coreTokens[1]) !== core.length) fail('core count');
  const partATokens = lines[at++].split(' ');
  const partA = partATokens.slice(2).map(Number);
  if (Number(partATokens[1]) !== partA.length) fail('part A count');
  const partBTokens = lines[at++].split(' ');
  const partB = partBTokens.slice(2).map(Number);
  if (Number(partBTokens[1]) !== partB.length) fail('part B count');
  const parsed = [];
  while (lines[at].startsWith('COREEDGE ')) {
    const p = lines[at++].split(' ').map(Number);
    const cnt = p[3];
    if (cnt !== p.length - 4) fail('coreedge length');
    parsed.push(p.slice(4));
  }
  const tokens = lines[at++].split(' ');
  if (tokens[0] !== 'CERTEDGES') fail('cert edge line');
  const ids = tokens.slice(2).map(Number);
  if (Number(tokens[1]) !== ids.length) fail('cert edge count');
  if (at !== lines.length) fail('trailing certificate output');

  const unique = new Set(ids);
  if (unique.size !== ids.length) fail('duplicate certificate edge');
  for (const id of ids) if (id < 0 || id >= edges.length) fail('cert edge range');
  for (const p of parsed) for (const id of p) if (!unique.has(id)) fail('path edge outside cert');

  const selected = ids.map((id) => edges[id]);
  const adj = new Map();
  for (let i = 0; i < selected.length; ++i) {
    const [u, v] = selected[i];
    if (!adj.has(u)) adj.set(u, []);
    if (!adj.has(v)) adj.set(v, []);
    adj.get(u).push([v, i]);
    adj.get(v).push([u, i]);
  }
  let branch = [...adj.keys()].filter((v) => adj.get(v).length !== 2);
  if (type === 'K5') {
    if (branch.length !== 5 || ids.length < 10) fail('K5 branch count');
    for (const v of branch) if (adj.get(v).length !== 4) fail('K5 branch degree');
  } else if (type === 'K3,3') {
    if (branch.length !== 6 || ids.length < 9) fail('K33 branch count');
    for (const v of branch) if (adj.get(v).length !== 3) fail('K33 branch degree');
  } else {
    fail('certificate type');
  }
  if (core.length !== branch.length) fail('core vertex count');
  if (partA.length + partB.length !== core.length) fail('partition size');

  const branchSet = new Set(branch);
  const used = new Uint8Array(ids.length);
  const pairs = [];
  for (const b of branch) {
    for (const [nbr, eid] of adj.get(b)) {
      if (used[eid]) continue;
      used[eid] = 1;
      let prev = b;
      let cur = nbr;
      let steps = 1;
      while (!branchSet.has(cur)) {
        if (adj.get(cur).length !== 2) fail('bad subdivision degree');
        const options = adj.get(cur).filter(([_, id]) => !used[id]);
        if (options.length !== 1) fail('broken subdivision path');
        const [nxt, id] = options[0];
        used[id] = 1;
        prev = cur;
        cur = nxt;
        if (++steps > ids.length + 1) fail('subdivision cycle');
      }
      if (cur === b) fail('subdivision loop');
      pairs.push([b, cur]);
    }
  }
  if (used.some((x) => !x)) fail('unused certificate edge');
  const expectedPaths = type === 'K5' ? 10 : 9;
  if (pairs.length !== expectedPaths) fail('wrong core path count');
  return { type, core, partA, partB, ids };
}

function parseNonplanar(text, n, edges) {
  const lines = text.trim().split('\n');
  let at = 0;
  if (lines[at++] !== 'NONPLANAR 1') fail('not nonplanar output');
  if (Number(lines[at++].split(' ')[1]) !== n) fail('nonplanar N');
  if (Number(lines[at++].split(' ')[1]) !== edges.length) fail('nonplanar M');
  const info = verifyCertificate(lines, at, n, edges);
  return info;
}

function main() {
  const binary = process.argv[2] || './build/planarity_cli';
  const count = Number(process.argv[3] || '200');
  const rng = makeRng(0x1234567);
  let planarCount = 0;
  let nonplanarCount = 0;
  for (let it = 0; it < count; ++it) {
    const n = 1 + Math.floor(rng() * 40);
    const p = 0.03 + rng() * 0.25;
    const edges = [];
    for (let u = 0; u < n; ++u) {
      for (let v = u; v < n; ++v) {
        if (rng() < p * (u === v ? 0.1 : 1)) {
          edges.push([u, v]);
          if (rng() < 0.03) edges.push([u, v]);
        }
      }
    }
    try {
      const text = run(binary, n, edges);
      if (text.startsWith('PLANAR')) {
        parsePlanar(text, n, edges);
        ++planarCount;
      } else {
        parseNonplanar(text, n, edges);
        ++nonplanarCount;
      }
    } catch (e) {
      console.error('iteration', it, 'n', n, 'edges', JSON.stringify(edges));
      throw e;
    }
  }
  console.log(`output fuzz ok: ${planarCount} planar, ${nonplanarCount} nonplanar`);
}

main();
