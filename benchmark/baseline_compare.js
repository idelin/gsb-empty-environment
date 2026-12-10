'use strict';

/* Measures several reference implementation styles to characterize the
 * realistic baseline the native module is compared against. */

const K = 128;
const T = 300;
const BATCH = 64;

function makeData() {
  const trans = new Float64Array(K * K);
  const seqs = [];
  for (let i = 0; i < K * K; i++) trans[i] = Math.log(Math.random() + 1e-6);
  for (let b = 0; b < BATCH; b++) {
    const e = new Float64Array(T * K);
    for (let i = 0; i < T * K; i++) e[i] = Math.log(Math.random() + 1e-6);
    seqs.push(e);
  }
  return { trans, seqs };
}

/* Style A: current reference (reused typed-array buffers) */
function refReused(emission, trans) {
  const score = new Float64Array(K);
  const next = new Float64Array(K);
  const bp = new Int32Array((T - 1) * K);
  for (let s = 0; s < K; s++) score[s] = emission[s];
  for (let t = 1; t < T; t++) {
    for (let to = 0; to < K; to++) {
      let best = -Infinity, bf = 0;
      for (let f = 0; f < K; f++) {
        const c = score[f] + trans[f * K + to];
        if (c > best) { best = c; bf = f; }
      }
      next[to] = emission[t * K + to] + best;
      bp[(t - 1) * K + to] = bf;
    }
    score.set(next);
  }
  return score[0];
}

/* Style B: per-frame 2D array allocation, generic Arrays (task-description style) */
function refNaive(emission, trans) {
  let score = [];
  for (let s = 0; s < K; s++) score[s] = emission[s];
  for (let t = 1; t < T; t++) {
    const next = new Array(K);
    for (let to = 0; to < K; to++) {
      let best = -Infinity, bf = 0;
      for (let f = 0; f < K; f++) {
        const c = score[f] + trans[f * K + to];
        if (c > best) { best = c; bf = f; }
      }
      next[to] = emission[t * K + to] + best;
    }
    score = next;
  }
  return score[0];
}

function bench(label, fn, seqs, trans) {
  fn(seqs[0], trans);
  const t0 = process.hrtime.bigint();
  let sink = 0;
  for (const s of seqs) sink += fn(s, trans);
  const ms = Number(process.hrtime.bigint() - t0) / 1e6;
  console.log(`${label.padEnd(28)} ${ms.toFixed(1).padStart(8)} ms total  (${(ms / BATCH).toFixed(2)} ms/seq) sink=${sink.toFixed(2)}`);
}

const { trans, seqs } = makeData();
bench('reused typed-array', refReused, seqs, trans);
bench('naive per-frame alloc', refNaive, seqs, trans);
bench('reused typed-array #2', refReused, seqs, trans);
bench('naive per-frame alloc #2', refNaive, seqs, trans);
