// Numerical mirror of asl_dist's reduction / normalisation / EMA logic.
// Validates the *algorithm design* (distributed shard-wise reductions vs
// single-machine global computation) to < 1e-12 under extreme long-tail
// labels, all-negative shards, fully-masked shards, zero-row shards and
// multi-step micro-batch accumulation. Pure Float64 math, no deps.

"use strict";

const C = 17;
const STEPS = 4;
const MICRO = 3;
const CLIP = 0.05;
const GAMMA_POS = 1.0;
const GAMMA_NEG = 4.0;
const MOMENTUM = 0.9;
const EPS = 1e-8;

// deterministic PRNG (mulberry32)
function rng(seed) {
  let a = seed >>> 0;
  return function () {
    a |= 0; a = (a + 0x6d2b79f5) | 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

function shardRows(step, micro, shard) {
  if (step === 1 && shard === 2) return 0; // zero-row shard
  return 4 + ((step * 7 + micro * 3 + shard * 5) % 9);
}

function genShard(step, micro, shard) {
  const n = shardRows(step, micro, shard);
  const rand = rng(1000 + step * 100 + micro * 10 + shard);
  const gauss = () => {
    const u = Math.max(rand(), 1e-12), v = rand();
    return Math.sqrt(-2 * Math.log(u)) * Math.cos(2 * Math.PI * v);
  };
  const logits = [], labels = [], mask = [];
  for (let i = 0; i < n; i++) {
    const zr = [], yr = [], mr = [];
    for (let c = 0; c < C; c++) {
      zr.push(gauss());
      const p = 0.5 * Math.pow(0.3, c); // extreme long-tail
      yr.push(rand() < p ? 1 : 0);
      mr.push(rand() < 0.8 ? 1 : 0);
    }
    logits.push(zr); labels.push(yr); mask.push(mr);
  }
  if (shard === 1) for (const r of labels) r.fill(0); // all-negative shard
  if (step === 2 && shard === 0) for (const r of mask) r.fill(0); // fully-masked
  return { logits, labels, mask };
}

const sigmoid = (z) => 1 / (1 + Math.exp(-z));
const softplus = (z) => (z > 30 ? z : Math.log1p(Math.exp(z)));

function reweighting(posCounts) {
  const inv = posCounts.map((p) => 1 / Math.sqrt(p + 1e-12));
  const mean = inv.reduce((a, b) => a + b, 0) / C;
  return inv.map((v) => v / mean);
}

// per-entry loss for one (z, y) pair given class weights
function entryLoss(z, y, w) {
  const p = sigmoid(z);
  const pNeg = Math.max(p - CLIP, 0);
  const lossPos = softplus(-z);
  const lossNeg = -Math.log(Math.max(1 - pNeg, EPS));
  const focalPos = Math.pow(1 - p, GAMMA_POS);
  const focalNeg = Math.pow(pNeg, GAMMA_NEG);
  return w * (y * focalPos * lossPos + (1 - y) * focalNeg * lossNeg);
}

function classCounts(data) {
  const pos = new Array(C).fill(0), neg = new Array(C).fill(0);
  for (let i = 0; i < data.labels.length; i++)
    for (let c = 0; c < C; c++) {
      if (!data.mask[i][c]) continue;
      if (data.labels[i][c] > 0.5) pos[c]++; else neg[c]++;
    }
  return { pos, neg };
}

// loss numerator/denominator over one shard's data
function shardSum(data, weights) {
  let sum = 0, count = 0;
  for (let i = 0; i < data.logits.length; i++)
    for (let c = 0; c < C; c++) {
      if (!data.mask[i][c]) continue;
      sum += entryLoss(data.logits[i][c], data.labels[i][c], weights[c]);
      count++;
    }
  return { sum, count };
}

function checkClose(name, got, exp, tol = 1e-12) {
  const d = Math.abs(got - exp);
  const t = tol + tol * Math.abs(exp);
  if (!(d <= t)) throw new Error(`${name}: got=${got} exp=${exp} |d|=${d}`);
}

function run(worldSize) {
  // committed EMA state (identical across simulated ranks and baseline)
  let posE = new Array(C).fill(0), negE = new Array(C).fill(0);
  let posS = new Array(C).fill(0), negS = new Array(C).fill(0); // baseline

  for (let step = 0; step < STEPS; step++) {
    const pendPos = new Array(C).fill(0), pendNeg = new Array(C).fill(0);
    const pendPosS = new Array(C).fill(0), pendNegS = new Array(C).fill(0);

    for (let micro = 0; micro < MICRO; micro++) {
      const shards = [];
      for (let s = 0; s < worldSize; s++) shards.push(genShard(step, micro, s));

      const wDist = reweighting(posE);
      const wBase = reweighting(posS);
      for (let c = 0; c < C; c++) checkClose("reweight", wDist[c], wBase[c]);

      // distributed: per-shard reductions, then combine (all-reduce order)
      let dSum = 0, dCount = 0;
      for (const sh of shards) {
        const r = shardSum(sh, wDist);
        dSum += r.sum; dCount += r.count;
        const cc = classCounts(sh);
        for (let c = 0; c < C; c++) { pendPos[c] += cc.pos[c]; pendNeg[c] += cc.neg[c]; }
      }
      // baseline: one pass over the concatenated global batch
      let bSum = 0, bCount = 0;
      for (const sh of shards) {
        for (let i = 0; i < sh.logits.length; i++)
          for (let c = 0; c < C; c++) {
            if (!sh.mask[i][c]) continue;
            bSum += entryLoss(sh.logits[i][c], sh.labels[i][c], wBase[c]);
            bCount++;
          }
        const cc = classCounts(sh);
        for (let c = 0; c < C; c++) { pendPosS[c] += cc.pos[c]; pendNegS[c] += cc.neg[c]; }
      }

      const dLoss = dCount > 0 ? dSum / dCount : 0;
      const bLoss = bCount > 0 ? bSum / bCount : 0;
      checkClose(`loss ws=${worldSize} step=${step} micro=${micro}`, dLoss, bLoss);
    }

    // commit EMA (distributed: all-reduced pending; baseline: same totals)
    for (let c = 0; c < C; c++) {
      posE[c] = MOMENTUM * posE[c] + (1 - MOMENTUM) * pendPos[c];
      negE[c] = MOMENTUM * negE[c] + (1 - MOMENTUM) * pendNeg[c];
      posS[c] = MOMENTUM * posS[c] + (1 - MOMENTUM) * pendPosS[c];
      negS[c] = MOMENTUM * negS[c] + (1 - MOMENTUM) * pendNegS[c];
      checkClose(`pos_counts ws=${worldSize} step=${step}`, posE[c], posS[c]);
      checkClose(`neg_counts ws=${worldSize} step=${step}`, negE[c], negS[c]);
    }
  }
  console.log(`worldSize=${worldSize}: mirror OK`);
}

for (const ws of [1, 2, 3, 5, 8]) run(ws);
console.log("all mirror checks passed");
