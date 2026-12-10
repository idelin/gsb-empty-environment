'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const mod = require('../src/index');
const {
  mulberry32,
  makeDenseTrans,
  denseToCSR,
  makeBatch,
  pathsEqual,
} = require('./helpers');

const reference = mod.reference;
const native = mod.viterbiDecodeBatch;

test('native binding is available', () => {
  assert.equal(mod.nativeAvailable, true, mod.loadError && mod.loadError.message);
});

function assertResultsEqual(refResults, natResults, label) {
  assert.equal(refResults.length, natResults.length, `${label}: batch length`);
  for (let i = 0; i < refResults.length; i++) {
    const r = refResults[i];
    const n = natResults[i];
    if (Number.isNaN(r.score)) {
      assert.ok(Number.isNaN(n.score), `${label}[${i}]: score NaN mismatch`);
    } else {
      assert.ok(
        Math.abs(r.score - n.score) <= 1e-12,
        `${label}[${i}]: score ${r.score} vs ${n.score}`,
      );
    }
    assert.ok(
      pathsEqual(r.path, n.path),
      `${label}[${i}]: path ${Array.from(r.path)} vs ${Array.from(n.path)}`,
    );
    assert.ok(n.path instanceof Int32Array, `${label}[${i}]: path must be Int32Array`);
  }
}

test('dense random batches match reference across K and variable T', () => {
  const rng = mulberry32(42);
  for (const K of [1, 2, 7, 32, 128]) {
    const trans = makeDenseTrans(K, rng);
    const sizes = [1, 2, 5, 13].map((v) => v + (K % 3));
    const batch = makeBatch(K, sizes, rng);
    assertResultsEqual(reference(batch, trans), native(batch, trans), `dense K=${K}`);
  }
});

test('sparse CSR batches match dense and reference', () => {
  const rng = mulberry32(7);
  for (const K of [4, 16, 64]) {
    const dense = makeDenseTrans(K, rng, { infRatio: 0.5 });
    const csr = denseToCSR(dense, K);
    const batch = makeBatch(K, [1, 3, 8, 21], rng);
    const refDense = reference(batch, dense);
    const refSparse = reference(batch, csr);
    const natSparse = native(batch, csr);
    assertResultsEqual(refDense, refSparse, `ref dense-vs-csr K=${K}`);
    assertResultsEqual(refDense, natSparse, `native csr K=${K}`);
  }
});

test('deterministic tie-breaking picks the smallest state', () => {
  const K = 4;
  const trans = new Float64Array(K * K);
  const emission = new Float64Array(2 * K);
  for (let s = 0; s < K; s++) {
    emission[s] = 0;
    emission[K + s] = 0;
    for (let t = 0; t < K; t++) trans[s * K + t] = 0;
  }
  const ref = reference([emission], trans)[0];
  const nat = native([emission], trans)[0];
  assert.deepEqual(Array.from(ref.path), [0, 0]);
  assert.deepEqual(Array.from(nat.path), [0, 0]);
  assert.equal(nat.score, 0);
});

test('all -inf deadlock transitions stay finite and backtrack to state 0', () => {
  const K = 3;
  const trans = new Float64Array(K * K).fill(Number.NEGATIVE_INFINITY);
  const emission = new Float64Array([
    -1, -2, -3,
    -4, -5, -6,
    -7, -8, -9,
  ]);
  const ref = reference([emission], trans)[0];
  const nat = native([emission], trans)[0];
  assert.equal(ref.score, Number.NEGATIVE_INFINITY);
  assert.equal(nat.score, Number.NEGATIVE_INFINITY);
  assert.deepEqual(Array.from(nat.path), [0, 0, 0]);
  assert.deepEqual(Array.from(nat.path), Array.from(ref.path));

  const csr = denseToCSR(trans, K);
  const natSparse = native([emission], csr)[0];
  assert.deepEqual(Array.from(natSparse.path), [0, 0, 0]);
  assert.equal(natSparse.score, Number.NEGATIVE_INFINITY);
});

test('non-finite inputs: NaN propagation matches reference', () => {
  const rng = mulberry32(99);
  const K = 16;
  const trans = makeDenseTrans(K, rng);
  const batch = makeBatch(K, [4, 9], rng, { nanRate: 0.15, infRate: 0.1 });
  const ref = reference(batch, trans);
  const nat = native(batch, trans);
  assertResultsEqual(ref, nat, 'non-finite dense');
});

test('+inf and -inf emission handling matches reference', () => {
  const K = 2;
  const trans = new Float64Array([0, -1, -1, 0]);
  const emission = new Float64Array([
    Number.POSITIVE_INFINITY, 0,
    0, Number.NEGATIVE_INFINITY,
  ]);
  const ref = reference([emission], trans)[0];
  const nat = native([emission], trans)[0];
  assert.equal(nat.score, ref.score);
  assert.deepEqual(Array.from(nat.path), Array.from(ref.path));
});

test('explicit initial log-probabilities are honored', () => {
  const rng = mulberry32(123);
  const K = 8;
  const trans = makeDenseTrans(K, rng);
  const batch = makeBatch(K, [6], rng);
  const initial = new Float64Array(K).fill(Number.NEGATIVE_INFINITY);
  initial[3] = 0;
  const ref = reference(batch, trans, { initial })[0];
  const nat = native(batch, trans, { initial })[0];
  assert.equal(ref.path[0], 3);
  assert.equal(nat.path[0], 3);
  assert.ok(Math.abs(ref.score - nat.score) <= 1e-12);
});

test('variable-length batch processed in one call', () => {
  const rng = mulberry32(2024);
  const K = 24;
  const trans = makeDenseTrans(K, rng);
  const sizes = [1, 1, 2, 7, 30, 100];
  const batch = makeBatch(K, sizes, rng);
  const ref = reference(batch, trans);
  const nat = native(batch, trans);
  assertResultsEqual(ref, nat, 'variable batch');
  for (let i = 0; i < batch.length; i++) {
    assert.equal(nat[i].path.length, sizes[i]);
  }
});

test('large K=512 stress correctness', () => {
  const rng = mulberry32(512);
  const K = 512;
  const trans = makeDenseTrans(K, rng, { infRatio: 0.3 });
  const batch = makeBatch(K, [40], rng);
  const ref = reference(batch, trans);
  const nat = native(batch, trans);
  assertResultsEqual(ref, nat, 'K=512');
});

test('sparse NaN and deadlock handling matches reference', () => {
  const rng = mulberry32(777);
  const K = 32;
  const dense = makeDenseTrans(K, rng, { infRatio: 0.6 });
  const csr = denseToCSR(dense, K);
  const batch = makeBatch(K, [10, 25], rng, { nanRate: 0.1, infRate: 0.1 });
  assertResultsEqual(reference(batch, csr), native(batch, csr), 'sparse non-finite');

  const allInf = new Float64Array(K * K).fill(Number.NEGATIVE_INFINITY);
  const deadCsr = denseToCSR(allInf, K);
  const seq = makeBatch(K, [5], rng)[0];
  const r = native([seq], deadCsr)[0];
  assert.equal(r.score, Number.NEGATIVE_INFINITY);
  assert.deepEqual(Array.from(r.path), [0, 0, 0, 0, 0]);
});

test('sparse K=512 correctness against dense reference', () => {
  const rng = mulberry32(909);
  const K = 512;
  const dense = makeDenseTrans(K, rng, { infRatio: 0.7 });
  const csr = denseToCSR(dense, K);
  const batch = makeBatch(K, [20], rng);
  assertResultsEqual(reference(batch, dense), native(batch, csr), 'sparse K=512');
});

test('single-frame sequences decode without transition reads', () => {
  const rng = mulberry32(11);
  const K = 16;
  const trans = makeDenseTrans(K, rng);
  const seq = makeBatch(K, [1], rng)[0];
  const r = reference([seq], trans)[0];
  const n = native([seq], trans)[0];
  assert.equal(r.path.length, 1);
  assert.equal(n.path[0], r.path[0]);
  assert.ok(Math.abs(r.score - n.score) <= 1e-12);
});

test('mixed finite and -inf emission keeps deterministic paths', () => {
  const rng = mulberry32(31);
  const K = 48;
  const trans = makeDenseTrans(K, rng, { infRatio: 0.4 });
  const batch = makeBatch(K, [12, 12, 30], rng, { infRate: 0.25 });
  assertResultsEqual(reference(batch, trans), native(batch, trans), 'mixed inf emission');
});

test('sparse ties resolve to the smallest source state', () => {
  const K = 5;
  const dense = new Float64Array(K * K).fill(Number.NEGATIVE_INFINITY);
  dense[3 * K + 0] = -0.5;
  dense[1 * K + 0] = -0.5;
  dense[0 * K + 1] = -0.2;
  dense[2 * K + 2] = -0.2;
  dense[4 * K + 3] = -0.2;
  dense[1 * K + 4] = -0.2;
  const csr = denseToCSR(dense, K);
  const emission = new Float64Array(2 * K);
  const ref = reference([emission], csr)[0];
  const nat = native([emission], csr)[0];
  assert.equal(nat.path[1], ref.path[1]);
  assert.equal(nat.path[1], 1);
  assert.ok(Math.abs(nat.score - ref.score) <= 1e-12);
});

test('dense and sparse agree across many randomized K values', () => {
  const rng = mulberry32(2025);
  for (const K of [3, 5, 17, 63, 100, 200]) {
    const dense = makeDenseTrans(K, rng, { infRatio: 0.55 });
    const csr = denseToCSR(dense, K);
    const batch = makeBatch(K, [1 + Math.floor(rng() * 15), 1 + Math.floor(rng() * 15)], rng);
    assertResultsEqual(reference(batch, dense), native(batch, csr), `randomized sparse K=${K}`);
  }
});
