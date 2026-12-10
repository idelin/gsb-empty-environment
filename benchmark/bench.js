'use strict';

/*
 * End-to-end benchmark: identical variable-length workload is decoded by the
 * pure-JS reference baseline and the native accelerator. Both wall time and
 * peak RSS are reported. Workload size can be scaled through env vars so the
 * reference run stays affordable in CI while still representing production
 * shape (thousands of sequences, tens of thousands of frames, K up to 512).
 */

const path = require('path');
const mod = require(path.resolve(__dirname, '..', 'src', 'index'));
const {
  mulberry32,
  makeDenseTrans,
  denseToCSR,
  makeBatch,
} = require(path.resolve(__dirname, '..', 'test', 'helpers'));

const K = Number(process.env.BENCH_K || 128);
const BATCH = Number(process.env.BENCH_BATCH || 256);
const MAX_T = Number(process.env.BENCH_MAX_T || 2048);
const SPARSE = process.env.BENCH_SPARSE === '1';

function rssMb() {
  return process.memoryUsage().rss / (1024 * 1024);
}

function memSnapshot() {
  const mu = process.memoryUsage();
  return { rss: mu.rss, external: mu.external, heap: mu.heapUsed };
}

function buildWorkload() {
  const rng = mulberry32(20261211);
  const dense = makeDenseTrans(K, rng, { infRatio: SPARSE ? 0.85 : 0.2 });
  const trans = SPARSE ? denseToCSR(dense, K) : dense;
  const sizes = [];
  for (let i = 0; i < BATCH; i++) {
    sizes.push(1 + Math.floor(rng() * MAX_T));
  }
  const batch = makeBatch(K, sizes, rng, { infRate: 0.02 });
  return { batch, trans, sizes };
}

function timeIt(label, fn) {
  if (global.gc) global.gc();
  const before = memSnapshot();
  const start = process.hrtime.bigint();
  const result = fn();
  const elapsed = Number(process.hrtime.bigint() - start) / 1e6;
  const after = memSnapshot();
  const peakRss = Math.max(before.rss, after.rss) / (1024 * 1024);
  const deltaRss = (after.rss - before.rss) / (1024 * 1024);
  const deltaExt = (after.external - before.external) / (1024 * 1024);
  console.log(
    `${label.padEnd(10)} ${elapsed.toFixed(2).padStart(10)} ms   ` +
      `peakRSS=${peakRss.toFixed(1)} MB  deltaRSS=${deltaRss.toFixed(1)} MB  ` +
      `deltaExternal=${deltaExt.toFixed(1)} MB`,
  );
  return { elapsed, result, peakRss, deltaRss, deltaExt };
}

function verifyEquivalence(refResults, natResults) {
  let maxAbs = 0;
  let pathMismatches = 0;
  for (let i = 0; i < refResults.length; i++) {
    const r = refResults[i];
    const n = natResults[i];
    if (!Number.isNaN(r.score)) {
      maxAbs = Math.max(maxAbs, Math.abs(r.score - n.score));
    } else if (!Number.isNaN(n.score)) {
      pathMismatches++;
    }
    const rp = r.path;
    const np = n.path;
    if (rp.length !== np.length) {
      pathMismatches++;
      continue;
    }
    for (let j = 0; j < rp.length; j++) {
      if (rp[j] !== np[j]) {
        pathMismatches++;
        break;
      }
    }
  }
  return { maxAbs, pathMismatches };
}

function main() {
  if (!mod.nativeAvailable) {
    throw new Error(`native addon unavailable: ${mod.loadError && mod.loadError.message}`);
  }
  const { batch, trans, sizes } = buildWorkload();
  const totalFrames = sizes.reduce((a, b) => a + b, 0);
  const inputMb = batch.reduce((sum, seq) => sum + seq.byteLength, 0) / (1024 * 1024);
  console.log(
    `workload: K=${K} batch=${BATCH} totalFrames=${totalFrames} ` +
      `avgT=${(totalFrames / BATCH).toFixed(1)} maxT=${Math.max(...sizes)} ` +
      `mode=${SPARSE ? 'sparse' : 'dense'} inputData=${inputMb.toFixed(1)} MB`,
  );

  const nativeRun = timeIt('native', () => mod.viterbiDecodeBatch(batch, trans));
  const refRun = timeIt('reference', () => mod.reference(batch, trans));

  const { maxAbs, pathMismatches } = verifyEquivalence(refRun.result, nativeRun.result);
  const speedup = refRun.elapsed / nativeRun.elapsed;
  console.log('---');
  console.log(`max |score delta|  : ${maxAbs.toExponential(3)} (limit 1e-12)`);
  console.log(`path mismatches   : ${pathMismatches} (required 0)`);
  console.log(`speedup           : ${speedup.toFixed(2)}x (required >= 25x)`);
  console.log(`native peak RSS   : ${nativeRun.peakRss.toFixed(1)} MB total (includes caller input)`);
  console.log(`native delta RSS  : ${nativeRun.deltaRss.toFixed(1)} MB allocated by the decoder (limit 320 MB)`);

  if (maxAbs > 1e-12 || pathMismatches !== 0 || speedup < 25 || nativeRun.deltaRss > 320) {
    process.exitCode = 1;
    console.log('ACCEPTANCE: FAIL');
  } else {
    console.log('ACCEPTANCE: PASS');
  }
}

main();
