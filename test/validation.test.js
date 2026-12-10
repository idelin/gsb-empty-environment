'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const mod = require('../src/index');

const reference = mod.reference;
const native = mod.viterbiDecodeBatch;

const K = 4;
const goodSeq = new Float64Array(K * 3);
const goodTrans = new Float64Array(K * K);

function bothThrow(fn, matcher, label) {
  assert.throws(() => reference(fn.args[0], fn.args[1], fn.args[2]), matcher, `${label} (ref)`);
  assert.throws(() => native(fn.args[0], fn.args[1], fn.args[2]), matcher, `${label} (native)`);
}

test('sequences must be an array', () => {
  bothThrow(
    { args: [goodSeq, goodTrans] },
    /sequences must be an Array/,
    'not array',
  );
});

test('empty batch rejected', () => {
  bothThrow({ args: [[], goodTrans] }, /must not be empty/, 'empty batch');
});

test('sequence element type validation', () => {
  bothThrow(
    { args: [[new Array(K)], goodTrans] },
    /Float64Array/,
    'wrong element type',
  );
});

test('zero-frame sequence rejected', () => {
  bothThrow(
    { args: [[new Float64Array(0)], goodTrans] },
    /at least one frame/,
    'zero length',
  );
});

test('sequence length must be a multiple of K', () => {
  bothThrow(
    { args: [[new Float64Array(K + 1)], goodTrans] },
    /multiple of/,
    'non-multiple length',
  );
});

test('dense trans must be square', () => {
  bothThrow(
    { args: [[goodSeq], new Float64Array(K * K + 1)] },
    /perfect square|K\*K/,
    'non-square trans',
  );
});

test('trans type validation', () => {
  bothThrow({ args: [[goodSeq], 42] }, /Float64Array or/, 'bad trans type');
});

test('sparse structure validation', () => {
  const badIndptr = new Int32Array([1, 0, 0, 0, 0]);
  const csr = {
    data: new Float64Array(1),
    indices: new Int32Array([0]),
    indptr: badIndptr,
  };
  assert.throws(() => reference([goodSeq], csr), /indptr\[0\]/);
  assert.throws(() => native([goodSeq], csr), /indptr\[0\]/);

  const badIndices = {
    data: new Float64Array(1),
    indices: new Int32Array([99]),
    indptr: new Int32Array([0, 1, 1, 1, 1]),
  };
  assert.throws(() => reference([goodSeq], badIndices), /\[0, numStates\)/);
  assert.throws(() => native([goodSeq], badIndices), /\[0, numStates\)/);
});

test('initial vector length validation', () => {
  bothThrow(
    { args: [[goodSeq], goodTrans, { initial: new Float64Array(K - 1) }] },
    /initial/,
    'bad initial length',
  );
});

test('missing arguments rejected', () => {
  assert.throws(() => native([goodSeq]), /2 or 3 arguments|Float64Array or/);
  assert.throws(() => reference([goodSeq]), /Float64Array or/);
});

test('offset and subarray views are accepted', () => {
  const big = new Float64Array(K * 6);
  for (let i = 0; i < big.length; i++) big[i] = (i % 7) * 0.1 - 0.3;
  const view = big.subarray(K, K * 4);
  const ref = reference([view], goodTrans)[0];
  const nat = native([view], goodTrans)[0];
  assert.deepEqual(Array.from(nat.path), Array.from(ref.path));
  assert.equal(nat.score, ref.score);
});
