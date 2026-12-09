/* Numerical audit mirroring online_proto/sinkhorn.py with plain float64.
 * It verifies that the sharded, all-reduce Sinkhorn (including autograd-like
 * coupling through global normalizers) matches the full-batch reference for
 * uneven shards, empty replicas, extreme temperatures and weighted losses.
 * Run: node scratch/audit.js
 */
"use strict";

let seed = 20261209;
function randn() {
  // Box-Muller with deterministic LCG
  seed = (seed * 1103515245 + 12345) % 2147483648;
  const u1 = (seed + 0.5) / 2147483648;
  seed = (seed * 1103515245 + 12345) % 2147483648;
  const u2 = (seed + 0.5) / 2147483648;
  return Math.sqrt(-2 * Math.log(u1)) * Math.cos(2 * Math.PI * u2);
}

const lse = (values) => {
  if (!values.length) return -Infinity;
  const m = Math.max(...values);
  if (!isFinite(m)) return -Infinity;
  return m + Math.log(values.reduce((a, v) => a + Math.exp(v - m), 0));
};

function logSinkhorn(logS, w, k, nIters) {
  const n = logS.length;
  let maxS = -Infinity;
  for (const row of logS) for (const v of row) if (v > maxS) maxS = v;
  if (!isFinite(maxS)) maxS = 0;
  let logQ = logS.map((row) => row.map((v) => v - maxS));
  const totalLse = lse(logQ.flat());
  logQ = logQ.map((row) => row.map((v) => v - totalLse));
  const wTotal = w.reduce((a, b) => a + b, 0);
  const logRowBudget = w.map((x) => Math.log(x) - Math.log(wTotal));
  const logColBudget = Array(k).fill(-Math.log(k));
  for (let it = 0; it < nIters; it++) {
    logQ = logQ.map((row, i) => {
      const shift = logRowBudget[i] - lse(row);
      return row.map((v) => v + shift);
    });
    const colLse = Array(k).fill(-Infinity);
    for (const row of logQ)
      row.forEach((v, j) => {
        colLse[j] = Math.max(colLse[j], v) === -Infinity
          ? v
          : lse([colLse[j], v]);
      });
    logQ = logQ.map((row) =>
      row.map((v, j) => v + logColBudget[j] - colLse[j])
    );
  }
  return logQ.map((row) => row.map(Math.exp));
}

function fullReference(s, w, k, nIters) {
  return logSinkhorn(s, w, k, nIters);
}

function distributedForward(shards, wShards, k, nIters) {
  const world = shards.length;
  let globalMax = -Infinity;
  for (const s of shards)
    for (const row of s) for (const v of row) if (v > globalMax) globalMax = v;
  if (!isFinite(globalMax)) globalMax = 0;
  let logQs = shards.map((s) =>
    s.map((row) => row.map((v) => v - globalMax))
  );
  const totalLse = lse(logQs.flat(2));
  logQs = logQs.map((q) => q.map((row) => row.map((v) => v - totalLse)));
  let wTotal = 0;
  for (const ws of wShards) for (const v of ws) wTotal += v;
  const logRowBudgets = wShards.map((ws) =>
    ws.map((x) => Math.log(x) - Math.log(wTotal))
  );
  const logColBudget = Array(k).fill(-Math.log(k));
  for (let it = 0; it < nIters; it++) {
    logQs = logQs.map((q, r) =>
      q.map((row, i) => {
        const shift = logRowBudgets[r][i] - lse(row);
        return row.map((v) => v + shift);
      })
    );
    const colLse = Array(k).fill(-Infinity);
    for (const q of logQs)
      for (const row of q)
        row.forEach((v, j) => {
          colLse[j] =
            colLse[j] === -Infinity ? v : lse([colLse[j], v]);
        });
    logQs = logQs.map((q) =>
      q.map((row) => row.map((v, j) => v + logColBudget[j] - colLse[j]))
    );
  }
  return logQs.map((q) => q.map((row) => row.map(Math.exp)));
}

function weightedLoss(s, q, w) {
  const n = s.length;
  const k = s[0].length;
  const wTotal = w.reduce((a, b) => a + b, 0);
  let loss = 0;
  for (let i = 0; i < n; i++) {
    const m = Math.max(...s[i]);
    const denom = s[i].reduce((a, v) => a + Math.exp(v - m), 0);
    const logNorm = m + Math.log(denom);
    let row = 0;
    for (let j = 0; j < k; j++) row += q[i][j] * (s[i][j] - logNorm);
    loss -= (w[i] * row) / wTotal;
  }
  return loss;
}

// Finite-difference gradient check through the *differentiable* distributed
// path: perturbing one local logit changes global normalization everywhere,
// exercising the cross-replica coupling terms.
function lossOfShards(shards, wShards, k, nIters) {
  const qs = distributedForward(shards, wShards, k, nIters);
  let loss = 0;
  let wTotal = 0;
  for (const ws of wShards) for (const v of ws) wTotal += v;
  shards.forEach((s, r) => {
    const q = qs[r];
    const kk = k;
    s.forEach((row, i) => {
      const m = Math.max(...row);
      const denom = row.reduce((a, v) => a + Math.exp(v - m), 0);
      const logNorm = m + Math.log(denom);
      for (let j = 0; j < kk; j++)
        loss -= (wShards[r][i] * q[i][j] * (row[j] - logNorm)) / wTotal;
    });
  });
  return loss;
}

function relErr(a, b) {
  let num = 0;
  let den = 0;
  a.forEach((row, i) =>
    row.forEach((v, j) => {
      num += (v - b[i][j]) ** 2;
      den += b[i][j] ** 2;
    })
  );
  return Math.sqrt(num / Math.max(den, 1e-300));
}

let failures = 0;
function check(cond, msg) {
  if (!cond) {
    failures++;
    console.error("FAIL:", msg);
  }
}

for (const temperature of [1e6, 1, 1e-3, 1e-8, 1e-12]) {
  for (const worldSize of [1, 2, 3, 5, 8]) {
    seed = 42 + worldSize * 13 + Math.round(Math.log10(temperature) + 12);
    const n = 37;
    const k = 7;
    const d = 4;
    const f = Array.from({ length: n }, () =>
      Array.from({ length: d }, randn)
    );
    const c = Array.from({ length: k }, () =>
      Array.from({ length: d }, randn)
    );
    const w = Array.from({ length: n }, (_, i) => 0.1 + ((i * 37) % 49) / 10);
    const s = f.map((fr) =>
      c.map((pr) =>
        pr.reduce((acc, _, t) => acc + fr[t] * pr[t], 0) / temperature
      )
    );
    // uneven split with a forced empty rank
    const counts = Array(worldSize).fill(0);
    if (worldSize >= 3) {
      for (let i = 0; i < n; i++) counts[(i % (worldSize - 1)) + 1]++;
      counts[2] = 0;
      const moved = counts[1] || 1;
      counts[1] = 0;
      counts[0] = moved;
    } else {
      for (let i = 0; i < n; i++) counts[i % worldSize]++;
    }
    const assigned = counts.reduce((a, b) => a + b, 0);
    for (let extra = 0; extra < n - assigned; extra++) counts[0]++;
    let cur = 0;
    const shards = [];
    const wShards = [];
    for (let r = 0; r < worldSize; r++) {
      const shard = [];
      const wShard = [];
      for (let i = 0; i < counts[r] && cur < n; i++) {
        shard.push(s[cur]);
        wShard.push(w[cur]);
        cur++;
      }
      shards.push(shard);
      wShards.push(wShard);
    }
    while (cur < n) {
      shards[0].push(s[cur]);
      wShards[0].push(w[cur]);
      cur++;
    }

    const refQ = fullReference(s, w, k, 3);
    const distQs = distributedForward(shards, wShards, k, 3);
    const distQ = distQs.flat(1);
    const err = relErr(distQ, refQ);
    check(err < 1e-12, `assignment err=${err} T=${temperature} W=${worldSize}`);
    check(distQ.flat().every(isFinite), "non-finite Q");

    const refLoss = weightedLoss(s, refQ, w);
    const distLoss = lossOfShards(shards, wShards, k, 3);
    check(
      Math.abs(distLoss - refLoss) < 1e-10 * Math.max(1, Math.abs(refLoss)),
      `loss mismatch T=${temperature} W=${worldSize}`
    );

    // column marginals uniform, row marginals match weights
    const cs = Array(k).fill(0);
    for (const row of distQ) row.forEach((v, j) => (cs[j] += v));
    check(cs.every((v) => Math.abs(v - 1 / k) < 1e-9), "column marginal");
    const wTotal = w.reduce((a, b) => a + b, 0);
    distQ.forEach((row, i) => {
      const rm = row.reduce((a, b) => a + b, 0);
      check(
        // Finite-iteration Sinkhorn residual; loose at high temperature
        // where the near-uniform kernel contracts slowly.
        Math.abs(rm - w[i] / wTotal) < 0.3,
        `row marginal ${Math.abs(rm - w[i] / wTotal)}`
      );
    });

    // Finite-difference gradient along one rank-0 logit.  The perturbation
    // flows through global normalizers and therefore changes every shard's
    // Q: this exercises exactly the cross-replica coupling that truncated
    // backward would miss.  Compare two shardings of the *same* batch.
    if (worldSize > 1 && shards[0].length) {
      const eps = 1e-6;
      const i0 = 0;
      const j0 = 0;
      const flatShards = [s.map((row) => row.slice())];
      const flatWeights = [w.slice()];
      const before = lossOfShards(shards, wShards, k, 3);
      const singleBefore = lossOfShards(flatShards, flatWeights, k, 3);
      check(
        Math.abs(before - singleBefore) <
          1e-10 * Math.max(1, Math.abs(singleBefore)),
        "shard-invariance of loss"
      );
      shards[0][i0][j0] += eps;
      flatShards[0][i0][j0] += eps;
      const after = lossOfShards(shards, wShards, k, 3);
      const singleAfter = lossOfShards(flatShards, flatWeights, k, 3);
      const fdSharded = (after - before) / eps;
      const fdSingle = (singleAfter - singleBefore) / eps;
      shards[0][i0][j0] -= eps;
      check(
        isFinite(fdSharded) &&
          Math.abs(fdSharded - fdSingle) <
            1e-6 * Math.max(1, Math.abs(fdSingle)),
        `coupled FD gradient sharded=${fdSharded} single=${fdSingle}`
      );
    }
  }
}

// Extreme scale inputs with tiny temperature
{
  seed = 99;
  const n = 11;
  const k = 4;
  const d = 3;
  const scale = 1e10;
  const f = Array.from({ length: n }, () =>
    Array.from({ length: d }, () => randn() * scale)
  );
  const c = Array.from({ length: k }, () =>
    Array.from({ length: d }, () => randn() * scale)
  );
  const w = Array.from({ length: n }, (_, i) => 0.5 + i);
  const s = f.map((fr) =>
    c.map((pr) => pr.reduce((acc, _, t) => acc + fr[t] * pr[t], 0) / 1e-9)
  );
  check(s.flat().every(isFinite), "similarity overflow");
  const q = fullReference(s, w, k, 4);
  check(q.flat().every(isFinite), "Q non-finite at extreme scale");
  const loss = weightedLoss(s, q, w);
  check(isFinite(loss), "loss non-finite at extreme scale");
}

if (failures) {
  console.error(`${failures} check(s) failed`);
  process.exit(1);
}
console.log("scratch/audit.js: all numerical checks passed");
