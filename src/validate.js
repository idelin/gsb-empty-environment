'use strict';

const NEG_INF = Number.NEGATIVE_INFINITY;

function isFiniteNumber(value) {
  return typeof value === 'number' && Number.isFinite(value);
}

function toPositiveInt(value, name) {
  if (typeof value !== 'number' || !Number.isInteger(value) || value <= 0) {
    throw new TypeError(`${name} must be a positive integer`);
  }
  return value;
}

function readFloat64(view) {
  if (view instanceof Float64Array) {
    if (view.byteOffset % 8 !== 0) {
      throw new TypeError('Float64Array byteOffset must be 8-byte aligned');
    }
    return { data: view, length: view.length, byteOffset: view.byteOffset };
  }
  if (ArrayBuffer.isView(view)) {
    throw new TypeError('expected a Float64Array');
  }
  throw new TypeError('expected a Float64Array');
}

function validateSparseStructure(indices, indptr, numStates, name) {
  if (!(indices instanceof Int32Array) || !(indptr instanceof Int32Array)) {
    throw new TypeError(`${name} sparse transition requires Int32Array indices and indptr`);
  }
  if (indptr.length !== numStates + 1) {
    throw new RangeError(`${name}.indptr length must be numStates + 1`);
  }
  if (indptr[0] !== 0) {
    throw new RangeError(`${name}.indptr[0] must be 0`);
  }
  for (let i = 1; i <= numStates; i++) {
    if (indptr[i] < indptr[i - 1]) {
      throw new RangeError(`${name}.indptr must be non-decreasing`);
    }
  }
  if (indptr[numStates] !== indices.length) {
    throw new RangeError(`${name}.indptr[numStates] must equal indices.length`);
  }
  for (let i = 0; i < indices.length; i++) {
    const j = indices[i];
    if (!Number.isInteger(j) || j < 0 || j >= numStates) {
      throw new RangeError(`${name}.indices entries must be in [0, numStates)`);
    }
  }
}

module.exports = {
  NEG_INF,
  isFiniteNumber,
  toPositiveInt,
  readFloat64,
  validateSparseStructure,
};
