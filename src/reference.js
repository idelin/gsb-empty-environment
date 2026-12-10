'use strict';

/*
 * Pure-JavaScript reference Viterbi decoder.
 *
 * Contract (kept identical by the native accelerator):
 *   viterbiDecodeBatch(sequences, trans, options)
 *     sequences: Array<Float64Array> of variable length T_i, each length K
 *     trans:     Float64Array of length K*K (dense, row-major, trans[from*K+to])
 *                or { data: Float64Array, indices: Int32Array,
 *                     indptr: Int32Array } in CSR layout
 *     options.initial: Float64Array of length K, defaults to all zeros
 *
 * Semantics:
 *   - first frame: score[s] = initial[s] + emission[0][s]
 *   - later frames: score_next[to] = emission_t[to] +
 *       max_from(score[from] + trans[from][to])
 *   - ties are broken deterministically by the SMALLEST state index
 *   - unreachable rows (all -inf / empty) backtrack to state 0
 *   - final backpointer picks the smallest index among maximal final scores
 *   - IEEE-754 double arithmetic, evaluation order: from = 0..K-1
 *   - NaN propagates through addition; comparison uses strict > only,
 *     so NaN never wins a comparison, mirroring the C kernel.
 */

const { NEG_INF, toPositiveInt, validateSparseStructure } = require('./validate');

function viterbiSingle(emission, T, K, initial, transView, sparse) {
  const score = new Float64Array(K);
  const nextScore = new Float64Array(K);
  const backpointers = new Int32Array(T * K);

  for (let s = 0; s < K; s++) {
    score[s] = initial[s] + emission[s];
  }

  for (let t = 1; t < T; t++) {
    const emitBase = t * K;
    const bpBase = (t - 1) * K;

    if (!sparse) {
      for (let to = 0; to < K; to++) {
        let bestScore = NEG_INF;
        let bestFrom = 0;
        for (let from = 0; from < K; from++) {
          const candidate = score[from] + transView[from * K + to];
          if (candidate > bestScore) {
            bestScore = candidate;
            bestFrom = from;
          }
        }
        nextScore[to] = emission[emitBase + to] + bestScore;
        backpointers[bpBase + to] = bestFrom;
      }
    } else {
      const { data, indices, indptr } = transView;
      for (let to = 0; to < K; to++) {
        let bestScore = NEG_INF;
        let bestFrom = 0;
        const start = indptr[to];
        const end = indptr[to + 1];
        for (let p = start; p < end; p++) {
          const from = indices[p];
          const candidate = score[from] + data[p];
          if (candidate > bestScore) {
            bestScore = candidate;
            bestFrom = from;
          }
        }
        nextScore[to] = emission[emitBase + to] + bestScore;
        backpointers[bpBase + to] = bestFrom;
      }
    }

    for (let s = 0; s < K; s++) score[s] = nextScore[s];
  }

  let bestFinal = score[0];
  let bestState = 0;
  for (let s = 1; s < K; s++) {
    if (score[s] > bestFinal) {
      bestFinal = score[s];
      bestState = s;
    }
  }

  const path = new Int32Array(T);
  path[T - 1] = bestState;
  for (let t = T - 1; t >= 1; t--) {
    path[t - 1] = backpointers[(t - 1) * K + path[t]];
  }

  return { score: bestFinal, path };
}

function prepareInputs(sequences, trans, options) {
  if (!Array.isArray(sequences)) {
    throw new TypeError('sequences must be an Array of Float64Array');
  }
  if (sequences.length === 0) {
    throw new RangeError('sequences batch must not be empty');
  }

  for (let i = 0; i < sequences.length; i++) {
    const seq = sequences[i];
    if (!(seq instanceof Float64Array)) {
      throw new TypeError(`sequences[${i}] must be a Float64Array`);
    }
    if (seq.byteOffset % 8 !== 0) {
      throw new TypeError(`sequences[${i}] byteOffset must be 8-byte aligned`);
    }
    if (seq.length === 0) {
      throw new RangeError(`sequences[${i}] must contain at least one frame`);
    }
  }

  let sparse = false;
  let transView;
  let K;
  if (trans instanceof Float64Array) {
    if (trans.byteOffset % 8 !== 0) {
      throw new TypeError('trans byteOffset must be 8-byte aligned');
    }
    K = Math.round(Math.sqrt(trans.length));
    if (K * K !== trans.length) {
      throw new RangeError('dense trans length must be a perfect square K*K');
    }
    if (trans.length !== K * K) {
      throw new RangeError(`dense trans must have length K*K = ${K * K}`);
    }
    transView = trans;
  } else if (trans && typeof trans === 'object') {
    sparse = true;
    if (!(trans.data instanceof Float64Array)) {
      throw new TypeError('trans.data must be a Float64Array');
    }
    const data = trans.data;
    if (!(trans.indices instanceof Int32Array) || !(trans.indptr instanceof Int32Array)) {
      throw new TypeError('sparse trans requires Int32Array indices and indptr');
    }
    K = trans.indptr.length - 1;
    if (K <= 0) {
      throw new RangeError('sparse trans.indptr must define at least one state');
    }
    validateSparseStructure(trans.indices, trans.indptr, K, 'trans');
    if (data.length !== trans.indices.length) {
      throw new RangeError('trans.data length must equal trans.indices.length');
    }
    transView = { data, indices: trans.indices, indptr: trans.indptr };
  } else {
    throw new TypeError('trans must be a Float64Array or a CSR object');
  }
  toPositiveInt(K, 'numStates');

  for (let i = 0; i < sequences.length; i++) {
    if (sequences[i].length % K !== 0) {
      throw new RangeError(`sequences[${i}] length must be a multiple of K = ${K}`);
    }
  }

  let initial;
  if (options && options.initial !== undefined && options.initial !== null) {
    if (!(options.initial instanceof Float64Array)) {
      throw new TypeError('options.initial must be a Float64Array');
    }
    if (options.initial.length !== K) {
      throw new RangeError(`options.initial must have length K = ${K}`);
    }
    initial = options.initial;
  } else {
    initial = new Float64Array(K);
  }

  return { K, sparse, transView, initial };
}

function viterbiDecodeBatch(sequences, trans, options = {}) {
  const prepared = prepareInputs(sequences, trans, options);
  const { K, sparse, transView, initial } = prepared;

  const results = new Array(sequences.length);
  for (let i = 0; i < sequences.length; i++) {
    const emission = sequences[i];
    const T = emission.length / K;
    if (!Number.isInteger(T)) {
      throw new RangeError(`sequences[${i}] length must be a multiple of K = ${K}`);
    }
    results[i] = viterbiSingle(emission, T, K, initial, transView, sparse);
  }
  return results;
}

module.exports = { viterbiDecodeBatch, viterbiSingle, prepareInputs, NEG_INF };
