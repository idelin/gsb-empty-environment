// Numerical simulation of the sharded DPO reduction identity, stdlib math only.
// Mirrors shard_dpo/loss.py + shard_dpo/shard.py semantics in scalar form.
'use strict';

function softplus(x) {
  return x >= 0 ? x + Math.log1p(Math.exp(-x)) : Math.log1p(Math.exp(x));
}
function dpoLoss(margin) {
  return softplus(-margin);
}

// Deterministic pseudo-random margins spanning normal and extreme ranges.
function makeMargins(n, seed, extremeEvery) {
  let s = seed;
  const rand = () => {
    s = (s * 1103515245 + 12345) % 2147483648;
    return s / 2147483648;
  };
  const out = [];
  for (let i = 0; i < n; i++) {
    let m = (rand() - 0.5) * 6;
    if (extremeEvery && i % extremeEvery === 0) m = (rand() > 0.5 ? 1 : -1) * 1e12;
    out.push(m);
  }
  return out;
}

function unsharded(margins, valid) {
  const nValid = valid.filter(Boolean).length;
  let sum = 0;
  for (let i = 0; i < margins.length; i++) if (valid[i]) sum += dpoLoss(margins[i]);
  return { loss: sum / nValid, nValid };
}

function sharded(margins, valid, plan, microChunks) {
  const globalValid = valid.filter(Boolean).length;
  let reducedGrad = 0;
  let scalarLoss = 0;
  let scalarCount = 0;
  let idx = 0;
  for (let shard = 0; shard < plan.length; shard++) {
    let shardLoss = 0;
    let shardValid = 0;
    const shardRows = [];
    for (let k = 0; k < plan[shard]; k++) shardRows.push(idx++);
    // micro-batch split: gradient accumulation of (localSum / globalValid)
    let cursor = 0;
    while (cursor < shardRows.length) {
      const part = shardRows.slice(cursor, cursor + microChunks[shard]);
      let partSum = 0;
      for (const r of part) if (valid[r]) partSum += dpoLoss(margins[r]);
      reducedGrad += partSum / globalValid;
      cursor += microChunks[shard];
    }
    for (const r of shardRows) if (valid[r]) { shardLoss += dpoLoss(margins[r]); shardValid++; }
    scalarLoss += shardLoss;
    scalarCount += shardValid;
  }
  return { loss: scalarLoss / scalarCount, reducedGrad };
}

let failures = 0;
function assert(cond, msg) {
  if (!cond) { failures++; console.error('FAIL:', msg); }
}
function relClose(a, b, tol) {
  const denom = Math.max(Math.abs(b), 1e-300);
  return Math.abs(a - b) / denom <= tol;
}

for (const [n, seed] of [[13, 7], [24, 19], [8, 33]]) {
  for (const extreme of [0, 3]) {
    const margins = makeMargins(n, seed, extreme);
    const valid = margins.map((_, i) => !(i === 2 || i === n - 1));
    const ref = unsharded(margins, valid);
    for (const numShards of [1, 2, 4, 8]) {
      const base = Math.floor(n / numShards);
      const extra = n - base * numShards;
      const plan = Array.from({ length: numShards }, (_, i) => base + (i < extra ? 1 : 0));
      // Force an empty shard when the topology allows >= 2 shards; its rows
      // are moved to the last shard so the plan still sums to n.
      if (numShards >= 2) {
        const moved = plan[0];
        plan[0] = 0;
        plan[numShards - 1] += moved;
      }
      if (plan.reduce((a, b) => a + b, 0) !== n) throw new Error('bad plan');
      const chunks = plan.map((p, i) => Math.max(1, (p + i) % 3 || 1));
      const got = sharded(margins, valid, plan, chunks);
      assert(relClose(got.loss, ref.loss, 1e-12), `loss mismatch n=${n} shards=${numShards}`);
      assert(
        relClose(got.reducedGrad, ref.loss, 1e-12),
        `grad-identity mismatch n=${n} shards=${numShards}`
      );
      assert(Number.isFinite(got.loss) && Number.isFinite(got.reducedGrad), 'non-finite result');
      // A single shard with one micro-batch must reproduce the reference
      // bit-for-bit (identical summation order).
      if (numShards === 1) {
        const whole = sharded(margins, valid, plan, [n]);
        assert(whole.loss === ref.loss, 'exact loss drift on single shard');
        assert(whole.reducedGrad === ref.loss, 'exact grad drift on single shard');
      }
    }
  }
}

// Saturation: extreme margins stay finite and follow the linear asymptote.
for (const mag of [1e3, 1e6, 1e12, 1e100]) {
  assert(Math.abs(dpoLoss(-mag) - mag) / mag < 1e-12, 'negative-margin asymptote');
  assert(dpoLoss(mag) === 0, 'positive-margin exact zero');
}

if (failures === 0) {
  console.log('numeric_sim: all sharding identity and saturation checks passed');
} else {
  process.exit(1);
}
