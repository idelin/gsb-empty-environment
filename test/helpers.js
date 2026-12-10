'use strict';

function mulberry32(seed) {
  let a = seed >>> 0;
  return function next() {
    a |= 0;
    a = (a + 0x6d2b79f5) | 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

function makeDenseTrans(K, rng, { infRatio = 0.15 } = {}) {
  const trans = new Float64Array(K * K);
  for (let from = 0; from < K; from++) {
    for (let to = 0; to < K; to++) {
      if (rng() < infRatio) {
        trans[from * K + to] = Number.NEGATIVE_INFINITY;
      } else {
        trans[from * K + to] = Math.log(rng() + 1e-6) - 2;
      }
    }
  }
  return trans;
}

function denseToCSR(trans, K) {
  const cols = [];
  const data = [];
  const indptr = new Int32Array(K + 1);
  for (let to = 0; to < K; to++) {
    indptr[to] = data.length;
    for (let from = 0; from < K; from++) {
      const value = trans[from * K + to];
      if (Number.isFinite(value)) {
        cols.push(from);
        data.push(value);
      }
    }
  }
  indptr[K] = data.length;
  return {
    data: new Float64Array(data),
    indices: new Int32Array(cols),
    indptr,
  };
}

function makeSequence(K, T, rng, { nanRate = 0, infRate = 0 } = {}) {
  const seq = new Float64Array(T * K);
  for (let i = 0; i < seq.length; i++) {
    const r = rng();
    if (r < nanRate) {
      seq[i] = NaN;
    } else if (r < nanRate + infRate) {
      seq[i] = Number.NEGATIVE_INFINITY;
    } else {
      seq[i] = Math.log(rng() + 1e-6) - 1;
    }
  }
  return seq;
}

function makeBatch(K, sizes, rng, opts = {}) {
  return sizes.map((T) => makeSequence(K, T, rng, opts));
}

function pathsEqual(a, b) {
  if (a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) {
    if (a[i] !== b[i]) return false;
  }
  return true;
}

module.exports = {
  mulberry32,
  makeDenseTrans,
  denseToCSR,
  makeSequence,
  makeBatch,
  pathsEqual,
};
