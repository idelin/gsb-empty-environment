'use strict';

/*
 * Repeated-call stability test.
 *  - invokes the native decoder STRESS_ITERS times (default 10000)
 *  - forces GC between sampled iterations when run with --expose-gc
 *  - tracks RSS, external (ArrayBuffer) bytes and native heap usage
 *  - verifies every result still matches the reference on a sampled subset
 * A leak shows up as monotonic growth of RSS / external bytes.
 */

const path = require('path');
const mod = require(path.resolve(__dirname, '..', 'src', 'index'));
const {
  mulberry32,
  makeDenseTrans,
  makeBatch,
  pathsEqual,
} = require(path.resolve(__dirname, '..', 'test', 'helpers'));

const ITERS = Number(process.env.STRESS_ITERS || 10000);
const K = Number(process.env.STRESS_K || 64);

function snapshot() {
  const mu = process.memoryUsage();
  return {
    rss: mu.rss,
    external: mu.external,
    heapUsed: mu.heapUsed,
  };
}

function main() {
  if (!mod.nativeAvailable) {
    throw new Error(`native addon unavailable: ${mod.loadError && mod.loadError.message}`);
  }
  const rng = mulberry32(31337);
  const trans = makeDenseTrans(K, rng);

  const samples = [];
  const start = process.hrtime.bigint();
  let checksum = 0;

  for (let i = 0; i < ITERS; i++) {
    const T = 1 + Math.floor(rng() * 40);
    const batch = makeBatch(K, [T, T + 3], rng);
    const results = mod.viterbiDecodeBatch(batch, trans);
    checksum += results[0].path[0] + results[1].path[0];

    if (i % 500 === 0) {
      if (global.gc) global.gc();
      const s = snapshot();
      samples.push({ i, ...s });
    }

    if (i % 1000 === 0 && i > 0) {
      const refResults = mod.reference(batch, trans);
      for (let b = 0; b < results.length; b++) {
        if (!pathsEqual(refResults[b].path, results[b].path)) {
          console.error(`divergence at iteration ${i} item ${b}`);
          process.exit(1);
        }
      }
    }
  }

  if (global.gc) global.gc();
  samples.push({ i: ITERS, ...snapshot() });
  const elapsedMs = Number(process.hrtime.bigint() - start) / 1e6;

  const first = samples[1] || samples[0];
  const last = samples[samples.length - 1];
  const rssGrowthMb = (last.rss - first.rss) / (1024 * 1024);
  const extGrowthMb = (last.external - first.external) / (1024 * 1024);

  console.log(`iterations        : ${ITERS}`);
  console.log(`elapsed           : ${elapsedMs.toFixed(0)} ms (${(elapsedMs / ITERS).toFixed(3)} ms/call)`);
  console.log(`RSS first/last    : ${(first.rss / 1048576).toFixed(1)} / ${(last.rss / 1048576).toFixed(1)} MB`);
  console.log(`RSS growth        : ${rssGrowthMb.toFixed(2)} MB`);
  console.log(`external growth   : ${extGrowthMb.toFixed(2)} MB`);
  console.log(`peak RSS          : ${Math.max(...samples.map((s) => s.rss)) / 1048576} MB`);
  console.log(`checksum          : ${checksum}`);
  console.log('sampled trajectory (MB):');
  for (const s of samples) {
    console.log(
      `  i=${String(s.i).padStart(5)} rss=${(s.rss / 1048576).toFixed(1)} ` +
        `external=${(s.external / 1048576).toFixed(1)} heap=${(s.heapUsed / 1048576).toFixed(1)}`,
    );
  }

  /*
   * External (ArrayBuffer) bytes are the authoritative leak signal: they must
   * return to baseline once results are garbage collected. RSS can grow
   * modestly because the system allocator retains and reuses freed pages, so
   * it is allowed a generous slack rather than treated as a hard failure.
   */
  const externalLeak = extGrowthMb > 5;
  const rssRunaway = rssGrowthMb > 64;
  const leak = externalLeak || rssRunaway;
  if (leak) {
    console.log(`LEAK CHECK: FAIL (externalLeak=${externalLeak}, rssRunaway=${rssRunaway})`);
    process.exitCode = 1;
  } else {
    console.log('LEAK CHECK: PASS');
  }
}

main();
