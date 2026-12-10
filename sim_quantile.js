const EPS = 0.0007;
const CAP = 7000;
const BATCH = 1024;

function makeSummary(eps = EPS, cap = CAP) {
  return {
    vals: [], gs: [], ds: [], W: 0, eps, cap,
    pending: [], pendingW: [],
  };
}

function compress(s) {
  const limit = 2 * s.eps * s.W;
  let i = s.vals.length - 2;
  while (i >= 1) {
    if (s.gs[i] + s.gs[i + 1] + s.ds[i + 1] <= limit) {
      s.gs[i + 1] += s.gs[i];
      s.vals.splice(i, 1);
      s.gs.splice(i, 1);
      s.ds.splice(i, 1);
    }
    i--;
  }
}

function flush(s) {
  if (!s.pending.length) return;
  const order = Array.from({length: s.pending.length}, (_, i) => i);
  order.sort((a, b) => s.pending[a] - s.pending[b]);
  const nv = [], ng = [], nd = [];
  let i = 0, j = 0;
  while (i < s.vals.length || j < order.length) {
    if (j >= order.length || (i < s.vals.length && s.vals[i] <= s.pending[order[j]])) {
      nv.push(s.vals[i]); ng.push(s.gs[i]); nd.push(s.ds[i]); i++;
    } else {
      const p = order[j++];
      nv.push(s.pending[p]); ng.push(s.pendingW[p]); nd.push(0);
    }
  }
  s.vals = nv; s.gs = ng; s.ds = nd;
  s.pending = []; s.pendingW = [];
  if (s.vals.length > s.cap) compress(s);
}

function append(s, v, w = 1) {
  if (w === 0) return;
  s.pending.push(v); s.pendingW.push(w); s.W += w;
  if (s.pending.length >= BATCH) flush(s);
}

function query(s, p) {
  flush(s);
  if (!s.vals.length) throw new Error("empty");
  if (p <= 0) return s.vals[0];
  if (p >= 1) return s.vals[s.vals.length - 1];
  const r = p * s.W;
  let cum = 0;
  for (let i = 0; i < s.vals.length; i++) {
    cum += s.gs[i];
    if (r <= cum + s.ds[i]) return s.vals[i];
  }
  return s.vals[s.vals.length - 1];
}

function merge(a, b) {
  flush(a); flush(b);
  if (!a.vals.length) {
    a.vals = b.vals.slice(); a.gs = b.gs.slice(); a.ds = b.ds.slice(); a.W = b.W;
    return a;
  }
  if (!b.vals.length) return a;
  const W = a.W + b.W;
  const nv = [], ng = [], nd = [];
  let i = 0, j = 0;
  while (i < a.vals.length || j < b.vals.length) {
    if (j >= b.vals.length || (i < a.vals.length && a.vals[i] <= b.vals[j])) {
      nv.push(a.vals[i]); ng.push(a.gs[i]); nd.push(a.ds[i]); i++;
    } else {
      nv.push(b.vals[j]); ng.push(b.gs[j]); nd.push(b.ds[j]); j++;
    }
  }
  a.vals = nv; a.gs = ng; a.ds = nd; a.W = W;
  compress(a);
  while (a.vals.length > a.cap) {
    // Fallback compaction for the simulation.
    let merged = false;
    for (let k = 1; k < a.vals.length - 1; k++) {
      if (a.gs[k] + a.gs[k + 1] + a.ds[k + 1] <= 2 * 0.005 * a.W) {
        a.gs[k + 1] += a.gs[k];
        a.vals.splice(k, 1); a.gs.splice(k, 1); a.ds.splice(k, 1);
        merged = true;
        break;
      }
    }
    if (!merged) break;
  }
  return a;
}

function gen(n, mode) {
  let seed = 123456789;
  function rand() {
    seed = (1664525 * seed + 1013904223) >>> 0;
    return seed / 4294967296;
  }
  const vals = [];
  for (let j = 0; j < n; j++) {
    let v;
    if (mode === "random") v = rand();
    else if (mode === "asc") v = j;
    else if (mode === "desc") v = n - j;
    else if (mode === "tail") v = 1 / Math.pow(1 - rand(), 1 / 1.5);
    else if (mode === "dyndyn") v = rand() < 0.5 ? rand() * 1e-200 : rand() * 1e200;
    else if (mode === "evenodd") v = (j % 2) ? j : -j;
    else if (mode === "shift") v = 1e15 + j * 1e-3;
    vals.push(v);
  }
  return vals;
}

function cdf(sorted, x) {
  let lo = 0, hi = sorted.length;
  while (lo < hi) {
    const mid = (lo + hi) >>> 1;
    if (sorted[mid] <= x) lo = mid + 1;
    else hi = mid;
  }
  return lo / sorted.length;
}

function check(mode, n = 200000) {
  const orig = gen(n, mode);
  const s = makeSummary();
  for (const v of orig) append(s, v);
  flush(s);
  const sorted = orig.slice().sort((a, b) => a - b);
  const ps = [0, 0.01, 0.1, 0.25, 0.5, 0.75, 0.9, 0.95, 0.99, 0.999, 1];
  let maxErr = 0, worst = null;
  let prev = -Infinity;
  for (const p of ps) {
    const q = query(s, p);
    if (q < prev) throw new Error("not monotone");
    prev = q;
    if (p === 0) {
      if (q !== sorted[0]) throw new Error("min mismatch");
    } else if (p === 1) {
      if (q !== sorted[n - 1]) throw new Error("max mismatch");
    } else {
      const e = Math.abs(cdf(sorted, q) - p);
      if (e > maxErr) { maxErr = e; worst = p; }
    }
  }
  return {mode, n, entries: s.vals.length, bytes: 24 * s.vals.length, maxErr, worst};
}

for (const mode of ["random", "asc", "desc", "tail", "dyndyn", "evenodd", "shift"]) {
  console.log(check(mode, 1000000));
}

function checkMerge(mode, n = 200000, shards = 8) {
  const orig = gen(n, mode);
  const ss = [];
  for (let i = 0; i < shards; i++) ss.push(makeSummary());
  for (let i = 0; i < n; i++) append(ss[i % shards], orig[i]);
  const merged = makeSummary();
  for (const s of ss) merge(merged, s);
  flush(merged);
  const sorted = orig.slice().sort((a, b) => a - b);
  let maxErr = 0, worst = null, prev = -Infinity;
  for (let k = 0; k <= 1000; k++) {
    const p = k / 1000;
    const q = query(merged, p);
    if (q < prev) throw new Error("not monotone");
    prev = q;
    if (p > 0 && p < 1) {
      const e = Math.abs(cdf(sorted, q) - p);
      if (e > maxErr) { maxErr = e; worst = p; }
    }
  }
  return {mode, shards, entries: merged.vals.length, maxErr, worst};
}
for (const mode of ["random", "asc", "tail", "dyndyn"]) {
  console.log(checkMerge(mode, 1000000, 100));
}
