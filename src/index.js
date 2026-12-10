'use strict';

const path = require('path');
const { createRequire } = require('module');
const reference = require('./reference');

let nativeBinding = null;
let loadError = null;

function loadNative() {
  if (nativeBinding !== null) return nativeBinding;
  try {
    const { build, outFile } = require('../scripts/build');
    if (!require('fs').existsSync(outFile)) {
      build();
    }
    const localRequire = createRequire(__filename);
    nativeBinding = localRequire(outFile);
  } catch (err) {
    loadError = err;
    nativeBinding = false;
  }
  return nativeBinding;
}

function viterbiDecodeBatch(sequences, trans, options) {
  const binding = loadNative();
  if (binding) {
    return binding.viterbiDecodeBatch(sequences, trans, options || {});
  }
  return reference.viterbiDecodeBatch(sequences, trans, options || {});
}

module.exports = {
  viterbiDecodeBatch,
  reference: reference.viterbiDecodeBatch,
  get nativeAvailable() {
    return loadNative() !== false;
  },
  get loadError() {
    return loadError;
  },
};
