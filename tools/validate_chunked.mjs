// Float64 reference validator for the chunked InfoNCE engine.
//
// This is a line-by-line algorithmic model of `chunked_infonce.py`'s
// RoutePlan / block grid / online-stats forward / recomputed chunked backward
// and RemoteGrad slot routing. It is dependency-free (Node >= 18) and is used
// to prove that arbitrary uneven partitions, empty shards, permutations,
// source masks, zero norms and extreme scales route loss/gradients exactly
// like a dense single-batch baseline before the PyTorch module is graded.
//
// Run: node tools/validate_chunked.mjs

let failures = 0;
let checks = 0;

function assertClose(actual, expected, tol, label) {
  checks++;
  let maxAbs = 0;
  if (typeof actual === "number") {
    maxAbs = Math.abs(actual - expected);
    const bound = tol * Math.max(1, Math.abs(expected));
    if (!Number.isFinite(actual) || maxAbs > bound) {
      failures++;
      console.error(`FAIL ${label}: actual=${actual} expected=${expected} abs=${maxAbs}`);
    }
  } else {
    const n = Math.min(actual.length, expected.length);
    for (let i = 0; i < n; i++) {
      const a = actual[i], e = expected[i];
      const d = Math.abs(a - e);
      if (d > maxAbs) maxAbs = d;
      const scale = Math.max(1, Math.abs(e));
      if (!Number.isFinite(a) || d > tol * scale + 1e-12) {
        failures++;
        if (failures <= 25) {
          console.error(`FAIL ${label}[${i}]: actual=${a} expected=${e} abs=${d} rel=${d / scale}`);
        }
      }
    }
  }
  return maxAbs;
}

function mulberry32(seed) {
  let a = seed >>> 0;
  return function () {
    a |= 0; a = (a + 0x6D2B79F5) | 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

// ---- matrix helpers (row-major Float64Array) -----------------------------

function dotRows(A, m, dA, B, n, dB) {
  // C = A @ B^T, A: m x dA (dA == dB), B: n x dB -> C: m x n
  const d = dA;
  const C = new Float64Array(m * n);
  for (let i = 0; i < m; i++) {
    const ao = i * d;
    for (let j = 0; j < n; j++) {
      const bo = j * d;
      let s = 0;
      for (let k = 0; k < d; k++) s += A[ao + k] * B[bo + k];
      C[i * n + j] = s;
    }
  }
  return C;
}

function gemmNN(G, m, n, d, B, dB, C, cOffset) {
  // G (m x n) += C (m x d) @ B (d x n) where B stored row-major d x n.
  for (let i = 0; i < m; i++) {
    for (let k = 0; k < d; k++) {
      const cik = C[i * d + k];
      if (cik === 0) continue;
      const bo = k * n;
      const go = i * n;
      for (let j = 0; j < n; j++) G[go + j] += cik * B[bo + j];
    }
  }
}

function gemmTN(G, m, n, d, Q, qd, K, kd) {
  // G (d? ) generic: compute G = G + Q^T @ K where Q: m x dq, K: m x dk
  // Here used for dK (kc x D) += G^T(kc x qc) @ Q(qc x D):
  // caller passes Gt as (n=kc) x (m=qc) ... we implement explicit below.
}

function normalizeRows(X, n, d, eps) {
  const Z = new Float64Array(n * d);
  for (let i = 0; i < n; i++) {
    let norm = 0;
    for (let k = 0; k < d; k++) { const v = X[i * d + k]; norm += v * v; }
    norm = Math.sqrt(norm);
    const c = Math.max(norm, eps);
    for (let k = 0; k < d; k++) Z[i * d + k] = X[i * d + k] / c;
  }
  return Z;
}

function concatShards(side) {
  // side: array of {z: Float64Array(m*D), m, D}
  const D = side[0] ? side[0].D : 0;
  const n = side.reduce((a, s) => a + s.m, 0);
  const Z = new Float64Array(n * D);
  const codes = new Int32Array(n).fill(-1);
  let off = 0;
  for (const s of side) {
    Z.set(s.z, off * D);
    if (s.codes) codes.set(s.codes, off);
    off += s.m;
  }
  return { Z, n, D, codes };
}

// ---- mask ----------------------------------------------------------------

function buildExclude(qOrd, kOrd, qCodes, kCodes, selfDiag, sameSource) {
  const qc = qOrd.length, kc = kOrd.length;
  const E = new Uint8Array(qc * kc);
  for (let r = 0; r < qc; r++) {
    const qa = qOrd[r];
    for (let c = 0; c < kc; c++) {
      const kb = kOrd[c];
      let ex = 0;
      if (selfDiag && qa === kb) ex = 1;
      if (!ex && sameSource && qCodes[qa] >= 0 && kCodes[kb] >= 0 &&
          qCodes[qa] === kCodes[kb]) ex = 1;
      E[r * kc + c] = ex;
    }
  }
  return E;
}

function forcePositive(E, qOrd, kc, pos, kStart) {
  for (let r = 0; r < qOrd.length; r++) {
    const p = pos[qOrd[r]];
    const lc = p - kStart;
    if (lc >= 0 && lc < kc) E[r * kc + lc] = 0;
  }
}

// ---- dense baseline ------------------------------------------------------

function denseBaseline(qSide, kSide, scale, opts) {
  const { Z: Zq, n: A, D, codes: qCodes } = concatShards(qSide);
  const { Z: Zk, n: B, codes: kCodes } = concatShards(kSide);
  const pos = opts.pos || Array.from({ length: A }, (_, i) => i);
  const selfDiag = !!opts.selfDiag;
  const sameSource = opts.sameSource !== false;
  const eps = opts.eps || 1e-12;

  const S = dotRows(Zq, A, D, Zk, B, D); // A x B
  const L = new Float64Array(A * B);
  for (let i = 0; i < A * B; i++) L[i] = scale * S[i];

  const E = buildExclude(
    Array.from({ length: A }, (_, i) => i),
    Array.from({ length: B }, (_, i) => i),
    qCodes, kCodes, selfDiag, sameSource);
  for (let a = 0; a < A; a++) {
    const p = pos[a];
    E[a * B + p] = 0; // designated positive always survives
  }

  const rowMax = new Float64Array(A).fill(-Infinity);
  const rowZ = new Float64Array(A);
  const rowLoss = new Float64Array(A);
  for (let a = 0; a < A; a++) {
    let mx = -Infinity;
    for (let j = 0; j < B; j++) if (!E[a * B + j]) mx = Math.max(mx, L[a * B + j]);
    let z = 0;
    for (let j = 0; j < B; j++) if (!E[a * B + j]) z += Math.exp(L[a * B + j] - mx);
    rowMax[a] = mx; rowZ[a] = z;
    rowLoss[a] = mx + Math.log(z) - L[a * B + pos[a]];
  }
  const reduction = opts.reduction || "mean";
  let loss;
  if (reduction === "sum") loss = rowLoss.reduce((x, y) => x + y, 0);
  else if (reduction === "none") loss = Float64Array.from(rowLoss);
  else loss = rowLoss.reduce((x, y) => x + y, 0) / A;

  // analytic gradients w.r.t. Zq, Zk, scale
  const G = new Float64Array(A * B);
  const coef = reduction === "mean" ? 1 / A : 1;
  for (let a = 0; a < A; a++) {
    for (let j = 0; j < B; j++) {
      let g = 0;
      if (!E[a * B + j]) g += Math.exp(L[a * B + j] - rowMax[a]) / rowZ[a];
      if (j === pos[a]) g -= 1;
      G[a * B + j] = g * (reduction === "none" ? 1 : coef);
    }
  }
  if (reduction === "none") {
    // grad_output = ones per row in this harness comparison
  }
  const dZq = new Float64Array(A * D);
  // dZq = scale * G @ Zk
  for (let i = 0; i < A; i++)
    for (let j = 0; j < B; j++) {
      const g = G[i * B + j] * scale;
      if (g === 0) continue;
      for (let k = 0; k < D; k++) dZq[i * D + k] += g * Zk[j * D + k];
    }
  const dZk = new Float64Array(B * D);
  for (let j = 0; j < B; j++)
    for (let i = 0; i < A; i++) {
      const g = G[i * B + j] * scale;
      if (g === 0) continue;
      for (let k = 0; k < D; k++) dZk[j * D + k] += g * Zq[i * D + k];
    }
  let dScale = 0;
  for (let i = 0; i < A * B; i++) dScale += G[i] * S[i];
  if (reduction === "none") {
    // per-row upstream ones: G already unweighted; dScale is vector-ish; not used here
  }
  return { loss, dZq, dZk, dScale, rowLoss, E };
}

// ---- chunked engine (mirrors the PyTorch custom Function) ----------------

function makeBlocks(side, chunkSize) {
  const blocks = [];
  let ord = 0;
  side.forEach((s, slot) => {
    const steps = chunkSize == null ? [0] : [];
    if (chunkSize == null) {
      blocks.push({ slot, ls: 0, le: s.m, os: ord, oe: ord + s.m });
    } else {
      for (let ls = 0; ls < s.m; ls += chunkSize) {
        const le = Math.min(s.m, ls + chunkSize);
        blocks.push({ slot, ls, le, os: ord + ls, oe: ord + le });
      }
    }
    ord += s.m;
  });
  return blocks;
}

function gatherRows(slotZ, slotM, ls, le, D) {
  const qc = le - ls;
  const out = new Float64Array(qc * D);
  out.set(slotZ.subarray(ls * D, le * D), 0);
  return out;
}

function chunkedEngine(qSide, kSide, scale, opts) {
  const D = qSide[0] ? qSide[0].D : (kSide[0] ? kSide[0].D : 0);
  const qBlocks = makeBlocks(qSide, opts.chunkSize ?? null);
  const kBlocks = makeBlocks(kSide, opts.chunkSize ?? null);
  const A = qSide.reduce((a, s) => a + s.m, 0);
  const B = kSide.reduce((a, s) => a + s.m, 0);
  const qCodes = new Int32Array(A).fill(-1);
  const kCodes = new Int32Array(B).fill(-1);
  { let o = 0; for (const s of qSide) { if (s.codes) qCodes.set(s.codes, o); o += s.m; } }
  { let o = 0; for (const s of kSide) { if (s.codes) kCodes.set(s.codes, o); o += s.m; } }
  const pos = opts.pos || Array.from({ length: A }, (_, i) => i);
  const selfDiag = !!opts.selfDiag;
  const sameSource = opts.sameSource !== false;
  const reduction = opts.reduction || "mean";
  const gradOut = opts.gradOut || null; // Float64Array(A) for reduction none

  // slot gradient accumulators keyed by shard object identity
  const gradSlot = new Map();
  const slotOf = new Map();
  qSide.concat(kSide).forEach((s, idx) => {
    if (!slotOf.has(s)) {
      slotOf.set(s, gradSlot.size);
      gradSlot.set(s, new Float64Array(s.m * D));
    }
  });

  const gmax = new Float64Array(A).fill(-Infinity);
  const gsum = new Float64Array(A);
  const posLogit = new Float64Array(A);
  let peakBlock = 0;

  const blockData = (qb, kb) => {
    const qs = qSide[qb.slot], ks = kSide[kb.slot];
    const Qb = gatherRows(qs.z, qs.m, qb.ls, qb.le, D);
    const Kb = gatherRows(ks.z, ks.m, kb.ls, kb.le, D);
    const qc = qb.le - qb.ls, kc = kb.le - kb.ls;
    const S = dotRows(Qb, qc, D, Kb, kc, D);
    const L = new Float64Array(qc * kc);
    for (let i = 0; i < L.length; i++) L[i] = scale * S[i];
    const qOrd = Array.from({ length: qc }, (_, r) => qb.os + r);
    const kOrd = Array.from({ length: kc }, (_, c) => kb.os + c);
    const E = buildExclude(qOrd, kOrd, qCodes, kCodes, selfDiag, sameSource);
    forcePositive(E, qOrd, kc, pos, kb.os);
    peakBlock = Math.max(peakBlock, qc * kc);
    return { Qb, Kb, qc, kc, S, L, E, qOrd, kOrd };
  };

  // ---- forward: online stable stats + positive gather -------------------
  for (const qb of qBlocks) {
    for (const kb of kBlocks) {
      const d = blockData(qb, kb);
      const { qc, kc, L, E, qOrd } = d;
      const bmax = new Float64Array(qc).fill(-Infinity);
      for (let r = 0; r < qc; r++) {
        for (let c = 0; c < kc; c++) if (!E[r * kc + c]) bmax[r] = Math.max(bmax[r], L[r * kc + c]);
      }
      for (let r = 0; r < qc; r++) {
        const qa = qOrd[r];
        const oldM = gmax[qa];
        const newM = Math.max(oldM, bmax[r]);
        const decay = Number.isFinite(oldM) ? Math.exp(oldM - newM) : 0;
        let blockSum = 0;
        for (let c = 0; c < kc; c++) {
          let e = 0;
          if (!E[r * kc + c] && Number.isFinite(newM)) e = Math.exp(L[r * kc + c] - newM);
          blockSum += e;
        }
        gsum[qa] = gsum[qa] * decay + blockSum;
        gmax[qa] = newM;
        // positive gather
        const p = pos[qa];
        const lc = p - kb.os;
        if (lc >= 0 && lc < kc) posLogit[qa] = L[r * kc + lc];
      }
    }
  }

  const rowLoss = new Float64Array(A);
  for (let a = 0; a < A; a++) {
    rowLoss[a] = gmax[a] + Math.log(gsum[a]) - posLogit[a];
  }
  let loss;
  if (reduction === "sum") loss = rowLoss.reduce((x, y) => x + y, 0);
  else if (reduction === "none") loss = Float64Array.from(rowLoss);
  else loss = rowLoss.reduce((x, y) => x + y, 0) / A;

  // ---- backward: recompute blocks, route gradients ---------------------
  let gradScale = 0;
  const coefScalar = reduction === "mean" ? 1 / A : 1;
  for (const qb of qBlocks) {
    for (const kb of kBlocks) {
      const d = blockData(qb, kb);
      const { Qb, Kb, qc, kc, S, L, E, qOrd } = d;
      const G = new Float64Array(qc * kc);
      const dQ = new Float64Array(qc * D);
      const dK = new Float64Array(kc * D);
      for (let r = 0; r < qc; r++) {
        const qa = qOrd[r];
        const coef = reduction === "none" ? (gradOut ? gradOut[qa] : 1) : coefScalar;
        const m = gmax[qa], z = gsum[qa];
        const p = pos[qa];
        const pLocal = p - kb.os;
        for (let c = 0; c < kc; c++) {
          let g = 0;
          if (!E[r * kc + c]) g += Math.exp(L[r * kc + c] - m) / z;
          if (c === pLocal) g -= 1;
          G[r * kc + c] = g * coef;
          gradScale += G[r * kc + c] * S[r * kc + c];
        }
      }
      // dQ = scale * G @ Kb
      for (let r = 0; r < qc; r++)
        for (let c = 0; c < kc; c++) {
          const g = G[r * kc + c] * scale;
          if (g === 0) continue;
          for (let k = 0; k < D; k++) dQ[r * D + k] += g * Kb[c * D + k];
        }
      // dK = scale * G^T @ Qb
      for (let c = 0; c < kc; c++)
        for (let r = 0; r < qc; r++) {
          const g = G[r * kc + c] * scale;
          if (g === 0) continue;
          for (let k = 0; k < D; k++) dK[c * D + k] += g * Qb[r * D + k];
        }
      const gQSlot = gradSlot.get(qSide[qb.slot]);
      for (let r = 0; r < qc; r++)
        for (let k = 0; k < D; k++) gQSlot[(qb.ls + r) * D + k] += dQ[r * D + k];
      const gKSlot = gradSlot.get(kSide[kb.slot]);
      for (let c = 0; c < kc; c++)
        for (let k = 0; k < D; k++) gKSlot[(kb.ls + c) * D + k] += dK[c * D + k];
    }
  }

  return { loss, rowLoss, gradSlot, gradScale, peakBlock, A, B, D };
}

// ---- symmetric model -----------------------------------------------------

function symmetricDense(img, txt, scale, opts) {
  const ab = denseBaseline(img, txt, scale, { ...opts, selfDiag: false });
  const ba = denseBaseline(txt, img, scale, { ...opts, selfDiag: false, pos: opts.posBA || undefined });
  const loss = 0.5 * (ab.loss + ba.loss);
  // grads w.r.t. raw normalized shards are assembled per shard by the caller
  return { ab, ba, loss };
}

// ---- finite difference check of analytic dense gradients -----------------

function finiteDiffCheck() {
  const rnd = mulberry32(1234);
  const N = 5, D = 4;
  const Xq = Float64Array.from({ length: N * D }, () => (rnd() - 0.5) * 2);
  const Xk = Float64Array.from({ length: N * D }, () => (rnd() - 0.5) * 2);
  const eps = 1e-12;
  const q = [{ z: normalizeRows(Xq, N, D, eps), m: N, D, codes: null }];
  const k = [{ z: normalizeRows(Xk, N, D, eps), m: N, D, codes: null }];
  const scale = 0.7;
  const base = denseBaseline(q, k, scale, { sameSource: false });
  const h = 1e-6;
  let maxErrQ = 0, maxErrK = 0, maxErrS = 0;
  for (let i = 0; i < N * D; i++) {
    const saved = q[0].z[i];
    q[0].z[i] = saved + h;
    const lp = denseBaseline(q, k, scale, { sameSource: false }).loss;
    q[0].z[i] = saved - h;
    const lm = denseBaseline(q, k, scale, { sameSource: false }).loss;
    q[0].z[i] = saved;
    const fd = (lp - lm) / (2 * h);
    maxErrQ = Math.max(maxErrQ, Math.abs(fd - base.dZq[i]));
  }
  for (let i = 0; i < N * D; i++) {
    const saved = k[0].z[i];
    k[0].z[i] = saved + h;
    const lp = denseBaseline(q, k, scale, { sameSource: false }).loss;
    k[0].z[i] = saved - h;
    const lm = denseBaseline(q, k, scale, { sameSource: false }).loss;
    k[0].z[i] = saved;
    const fd = (lp - lm) / (2 * h);
    maxErrK = Math.max(maxErrK, Math.abs(fd - base.dZk[i]));
  }
  {
    const lp = denseBaseline(q, k, scale + h, { sameSource: false }).loss;
    const lm = denseBaseline(q, k, scale - h, { sameSource: false }).loss;
    const fd = (lp - lm) / (2 * h);
    maxErrS = Math.abs(fd - base.dScale);
  }
  console.log(`[fd] dZq maxerr=${maxErrQ.toExponential(3)} dZk maxerr=${maxErrK.toExponential(3)} dScale err=${maxErrS.toExponential(3)}`);
  if (maxErrQ > 1e-7 || maxErrK > 1e-7 || maxErrS > 1e-7) { failures++; console.error("FAIL finite-difference gradient check"); }
  checks += 3;
}

// ---- randomized equivalence trials --------------------------------------

function randomPartition(rnd, N) {
  // random cuts; may produce empty shards; returns sizes summing N
  const cuts = [];
  const K = 1 + Math.floor(rnd() * 5);
  for (let i = 0; i < K - 1; i++) cuts.push(Math.floor(rnd() * (N + 1)));
  cuts.sort((a, b) => a - b);
  const sizes = [];
  let prev = 0;
  for (const c of cuts) { sizes.push(c - prev); prev = c; }
  sizes.push(N - prev);
  return sizes;
}

function makeShards(rnd, sizes, D, opts = {}) {
  const shards = [];
  for (const m of sizes) {
    if (m === 0) { shards.push({ z: new Float64Array(0), m: 0, D, codes: null }); continue; }
    const X = new Float64Array(m * D);
    for (let i = 0; i < m * D; i++) {
      let v = (rnd() - 0.5) * 2;
      if (opts.zeroRows && rnd() < 0.15) v = 0;
      if (opts.extreme && rnd() < 0.1) v *= 1e6;
      X[i] = v;
    }
    const z = normalizeRows(X, m, D, 1e-12);
    let codes = null;
    if (opts.sourceGroups) {
      const G = opts.sourceGroups;
      codes = new Int32Array(m);
      for (let i = 0; i < m; i++) codes[i] = Math.floor(rnd() * G);
    }
    shards.push({ z, m, D, codes });
  }
  return shards;
}

function flattenGradBySide(shards, gradSlot, sideCount) {
  // concatenate per-shard slot grads in shard order
  const D = shards[0] ? shards[0].D : 0;
  const n = shards.reduce((a, s) => a + s.m, 0);
  const out = new Float64Array(n * D);
  let o = 0;
  for (const s of shards) {
    const g = gradSlot.get(s);
    if (g) out.set(g, o * D);
    o += s.m;
  }
  return out;
}

function trialPaired(rnd, trial) {
  const D = 1 + Math.floor(rnd() * 7);
  const N = 1 + Math.floor(rnd() * 30);
  const sizes = randomPartition(rnd, N);
  const img = makeShards(rnd, sizes, D, { sourceGroups: rnd() < 0.6 ? 2 + Math.floor(rnd() * 4) : 0, zeroRows: true, extreme: rnd() < 0.3 });
  const txt = makeShards(rnd, sizes, D, { sourceGroups: rnd() < 0.6 ? 2 + Math.floor(rnd() * 4) : 0, zeroRows: true, extreme: rnd() < 0.3 });
  // align source codes by ordinal? give both sides same group assignment sometimes
  if (rnd() < 0.5) {
    let o = 0;
    const globalCodes = new Int32Array(N);
    const G = 2 + Math.floor(rnd() * 4);
    for (let i = 0; i < N; i++) globalCodes[i] = Math.floor(rnd() * G);
    for (const s of img) { if (s.m) s.codes = Int32Array.from(globalCodes.subarray(o, o + s.m)); o += s.m; }
    o = 0;
    for (const s of txt) { if (s.m) s.codes = Int32Array.from(globalCodes.subarray(o, o + s.m)); o += s.m; }
  }
  const scales = [1e-4, 1e-2, 1.0, 14.2857142857, 1e3, 1e6];
  const scale = scales[Math.floor(rnd() * scales.length)] * (rnd() < 0.5 ? 1 : 1);
  const chunkSize = [null, 1, 2, 3, 5][Math.floor(rnd() * 5)];
  const sameSource = rnd() < 0.7;
  const opts = { chunkSize, sameSource, eps: 1e-12 };

  const ref = denseBaseline(img, txt, scale, { sameSource });
  const ch = chunkedEngine(img, txt, scale, opts);
  const tol = 1e-9;
  const le = assertClose(ch.loss, ref.loss, tol, `paired#${trial} loss N=${N} sizes=${sizes} cs=${chunkSize} s=${scale}`);
  const dQ = flattenGradBySide(img, ch.gradSlot);
  const dK = flattenGradBySide(txt, ch.gradSlot);
  const geQ = assertClose(dQ, ref.dZq, 1e-8, `paired#${trial} dQ`);
  const geK = assertClose(dK, ref.dZk, 1e-8, `paired#${trial} dK`);
  const geS = assertClose(ch.gradScale, ref.dScale, 1e-8, `paired#${trial} dScale`);
  // memory bound: block elements <= max shard product (or chunk^2)
  const maxM = Math.max(0, ...sizes);
  const bound = chunkSize == null ? maxM * maxM : Math.min(chunkSize, maxM) ** 2;
  checks++;
  if (ch.peakBlock > bound) { failures++; console.error(`FAIL paired#${trial} peakBlock ${ch.peakBlock} > bound ${bound}`); }
  return { le, geQ, geK, geS, peak: ch.peakBlock, bound };
}

function trialSelf(rnd, trial) {
  const D = 1 + Math.floor(rnd() * 6);
  const N = 1 + Math.floor(rnd() * 24);
  let sizes = randomPartition(rnd, N);
  if (rnd() < 0.4) sizes = [N]; // single replica
  const pool = makeShards(rnd, sizes, D, { sourceGroups: 2 + Math.floor(rnd() * 5), zeroRows: true, extreme: rnd() < 0.3 });
  // explicit positive permutation (never rely on diagonal); sometimes cyclic
  const pos = Array.from({ length: N }, (_, i) => {
    if (rnd() < 0.5) return (i + 1) % N;
    let j = Math.floor(rnd() * N);
    if (N > 1) while (j === i) j = Math.floor(rnd() * N);
    return j;
  });
  const scale = [1e-3, 1.0, 10.0, 1e4][Math.floor(rnd() * 4)];
  const chunkSize = [null, 1, 2, 4][Math.floor(rnd() * 4)];
  const opts = { chunkSize, selfDiag: true, sameSource: true, pos };

  // dense self baseline on concatenated pool
  const ref = denseBaseline(pool, pool, scale, opts);
  // dense total grad w.r.t. shared Z = dZq + dZk
  const refTotal = new Float64Array(N * D);
  for (let i = 0; i < N * D; i++) refTotal[i] = ref.dZq[i] + ref.dZk[i];

  const ch = chunkedEngine(pool, pool, scale, opts);
  const gotTotal = flattenGradBySide(pool, ch.gradSlot);
  assertClose(ch.loss, ref.loss, 1e-9, `self#${trial} loss sizes=${sizes} cs=${chunkSize}`);
  assertClose(gotTotal, refTotal, 1e-8, `self#${trial} total grad (alias routing)`);
  assertClose(ch.gradScale, ref.dScale, 1e-8, `self#${trial} dScale`);
  const maxM = Math.max(0, ...sizes);
  const bound = chunkSize == null ? maxM * maxM : Math.min(chunkSize, maxM) ** 2;
  checks++;
  if (ch.peakBlock > bound) { failures++; console.error(`FAIL self#${trial} peakBlock ${ch.peakBlock} > ${bound}`); }
}

function trialSymmetric(rnd, trial) {
  const D = 2 + Math.floor(rnd() * 6);
  const N = 2 + Math.floor(rnd() * 24);
  const sizes = randomPartition(rnd, N);
  const img = makeShards(rnd, sizes, D, { sourceGroups: 3, zeroRows: true });
  const txt = makeShards(rnd, sizes, D, { sourceGroups: 3, zeroRows: true });
  const scale = [0.5, 14.2857, 100][Math.floor(rnd() * 3)];
  const chunkSize = [null, 2, 3][Math.floor(rnd() * 3)];
  const o = { chunkSize, sameSource: true };
  const ab = denseBaseline(img, txt, scale, o);
  const ba = denseBaseline(txt, img, scale, o);
  const refLoss = 0.5 * (ab.loss + ba.loss);
  const chAB = chunkedEngine(img, txt, scale, o);
  const chBA = chunkedEngine(txt, img, scale, o);
  const chLoss = 0.5 * (chAB.loss + chBA.loss);
  assertClose(chLoss, refLoss, 1e-9, `sym#${trial} loss`);
  // image grad = 0.5*(dZq_ab + dZk_ba); text grad = 0.5*(dZk_ab + dZq_ba)
  const imgQab = flattenGradBySide(img, chAB.gradSlot);
  const imgKba = flattenGradBySide(img, chBA.gradSlot);
  const txtKab = flattenGradBySide(txt, chAB.gradSlot);
  const txtQba = flattenGradBySide(txt, chBA.gradSlot);
  const imgRef = new Float64Array(N * D), txtRef = new Float64Array(N * D);
  for (let i = 0; i < N * D; i++) {
    imgRef[i] = 0.5 * (ab.dZq[i] + ba.dZk[i]);
    txtRef[i] = 0.5 * (ab.dZk[i] + ba.dZq[i]);
  }
  const imgGot = new Float64Array(N * D), txtGot = new Float64Array(N * D);
  for (let i = 0; i < N * D; i++) { imgGot[i] = 0.5 * (imgQab[i] + imgKba[i]); txtGot[i] = 0.5 * (txtKab[i] + txtQba[i]); }
  assertClose(imgGot, imgRef, 1e-8, `sym#${trial} img grad`);
  assertClose(txtGot, txtRef, 1e-8, `sym#${trial} txt grad`);
  const gsRef = 0.5 * (ab.dScale + ba.dScale);
  const gsGot = 0.5 * (chAB.gradScale + chBA.gradScale);
  assertClose(gsGot, gsRef, 1e-8, `sym#${trial} scale grad`);
}

function edgeCases() {
  // exactly one sample total, one replica
  {
    const rnd = mulberry32(7);
    const sh = makeShards(rnd, [1], 4, {});
    const ref = denseBaseline(sh, sh, 2.0, { selfDiag: true, pos: [0] });
    const ch = chunkedEngine(sh, sh, 2.0, { selfDiag: true, pos: [0] });
    assertClose(ch.loss, ref.loss, 1e-12, "edge N=1 self pos=diag");
    const got = flattenGradBySide(sh, ch.gradSlot);
    const tot = new Float64Array(4); for (let i=0;i<4;i++) tot[i]=ref.dZq[i]+ref.dZk[i];
    assertClose(got, tot, 1e-10, "edge N=1 grad");
  }
  // all empty
  {
    const empty = [{ z: new Float64Array(0), m: 0, D: 4, codes: null }];
    let threw = false;
    try { chunkedEngine(empty, empty, 1.0, {}); } catch (e) { threw = true; }
    checks++;
    if (!threw) console.log("INFO all-empty engine returned (public API should raise a clear error in Python)");
  }
  // empties around a single real sample, paired
  {
    const rnd = mulberry32(11);
    const sizes = [0, 1, 0, 0];
    const img = makeShards(rnd, sizes, 5, {});
    const txt = makeShards(rnd, sizes, 5, {});
    const ref = denseBaseline(img, txt, 0.3, {});
    const ch = chunkedEngine(img, txt, 0.3, { chunkSize: 1 });
    assertClose(ch.loss, ref.loss, 1e-12, "edge one-sample amid empties");
    assertClose(flattenGradBySide(img, ch.gradSlot), ref.dZq, 1e-10, "edge one-sample img grad");
    assertClose(flattenGradBySide(txt, ch.gradSlot), ref.dZk, 1e-10, "edge one-sample txt grad");
  }
  // zero vectors everywhere -> uniform softmax, no NaN
  {
    const z = new Float64Array(3 * 4); // all zero
    const sh = [{ z, m: 3, D: 4, codes: null }];
    const ref = denseBaseline(sh, sh, 5.0, { selfDiag: true, pos: [1, 2, 0] });
    const ch = chunkedEngine(sh, sh, 5.0, { selfDiag: true, pos: [1, 2, 0] });
    assertClose(ch.loss, ref.loss, 1e-12, "edge all-zero loss");
    const got = flattenGradBySide(sh, ch.gradSlot);
    const tot = new Float64Array(12); for (let i=0;i<12;i++) tot[i]=ref.dZq[i]+ref.dZk[i];
    assertClose(got, tot, 1e-10, "edge all-zero grad");
    checks++;
    if (!Number.isFinite(ch.gradScale)) { failures++; console.error("FAIL zero-vector scale grad NaN"); }
  }
  // extreme scale 1e6 with saturating logits
  {
    const rnd = mulberry32(99);
    const sh = makeShards(rnd, [8], 6, { extreme: true });
    const ref = denseBaseline(sh, sh, 1e6, { selfDiag: true, pos: [2,0,5,1,7,3,4,6] });
    const ch = chunkedEngine(sh, sh, 1e6, { selfDiag: true, pos: [2,0,5,1,7,3,4,6], chunkSize: 2 });
    assertClose(ch.loss, ref.loss, 1e-6, "edge scale=1e6 loss");
    const got = flattenGradBySide(sh, ch.gradSlot);
    const tot = new Float64Array(8*6); for (let i=0;i<tot.length;i++) tot[i]=ref.dZq[i]+ref.dZk[i];
    assertClose(got, tot, 1e-6, "edge scale=1e6 grad");
  }
  // tiny scale 1e-8
  {
    const rnd = mulberry32(100);
    const sh = makeShards(rnd, [6], 4, {});
    const ref = denseBaseline(sh, sh, 1e-8, { selfDiag: true, pos: [1,2,3,4,5,0] });
    const ch = chunkedEngine(sh, sh, 1e-8, { selfDiag: true, pos: [1,2,3,4,5,0] });
    assertClose(ch.loss, ref.loss, 1e-10, "edge scale=1e-8 loss");
    assertClose(ch.gradScale, ref.dScale, 1e-8, "edge scale=1e-8 scale grad");
  }
}

function main() {
  finiteDiffCheck();
  const rnd = mulberry32(20261209);
  const TRIALS = 400;
  let worst = { q: 0, k: 0, s: 0, loss: 0 };
  for (let t = 0; t < TRIALS; t++) {
    trialPaired(rnd, t);
    trialSelf(rnd, t);
    if (t < 150) trialSymmetric(rnd, t);
  }
  edgeCases();
  console.log(`\n${checks} checks, ${failures} failures`);
  if (failures > 0) process.exit(1);
  console.log("ALL CHUNKED MATH/R outward CHECKS PASSED");
}

main();
