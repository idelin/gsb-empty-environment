import { JsonnetStreamParser, type JsonnetEvent } from '../src/jsonnet-stream.ts';

function argNumber(name: string, fallback: number): number {
  const withEquals = process.argv.find((argument) => argument.startsWith(`${name}=`));
  if (withEquals) return Number(withEquals.slice(name.length + 1));
  const index = process.argv.indexOf(name);
  return index >= 0 && process.argv[index + 1] ? Number(process.argv[index + 1]) : fallback;
}

const targetMiB = argNumber('--mb', 100);
const chunkSize = argNumber('--chunk', 262_144);
const emitTokens = !process.argv.includes('--no-tokens');

const unit = [
  '  // comment unit padding padding padding padding padding padding padding',
  '  "string-field": "value alpha \\u0041 \\uD83D\\uDE00 padding padding padding",',
  "  hidden-field:: 'hidden beta padding padding padding padding padding',",
  '  forced-field::: "forced gamma padding padding padding padding padding",',
  '  merge-field+: { deep: [1, 2, { nested: "value" }], count: 7 },',
  '  text-field: |||',
  '    first dedented line with padding padding padding padding',
  '    second dedented line with padding padding padding',
  '  |||,',
  '  comp-field: [item * 2 for item in [1, 2, 3] if item > 0],',
  '  conditional-field: if true then "yes padding" else "no",',
  '  function-field: function(value) value + 1,',
  '',
].join('\n');

function buildDocument(megabytes: number): Buffer {
  const target = megabytes * 1024 * 1024;
  const repetitions = Math.ceil((target - 4) / Buffer.byteLength(unit));
  return Buffer.from(`{\n${unit.repeat(repetitions)}\n}\n`, 'utf8');
}

function parse(source: Buffer, label: string): void {
  if (globalThis.gc) globalThis.gc();
  const before = process.memoryUsage();
  let events = 0;
  const parser = new JsonnetStreamParser({
    emitTokens,
    onEvent: (_event: JsonnetEvent) => {
      events += 1;
    },
  });
  let milliseconds = 0;
  const started = performance.now();
  for (let offset = 0; offset < source.length; offset += chunkSize) {
    const chunk = source.subarray(offset, Math.min(source.length, offset + chunkSize));
    const chunkStarted = performance.now();
    parser.push(chunk);
    milliseconds += performance.now() - chunkStarted;
  }
  parser.finish();
  const wall = performance.now() - started;
  if (globalThis.gc) globalThis.gc();
  const after = process.memoryUsage();
  const seconds = milliseconds / 1000;
  console.log(JSON.stringify({
    label,
    bytes: source.length,
    emitTokens,
    events,
    parserMBPerSecondDecimal: source.length / 1_000_000 / seconds,
    parserMiBPerSecond: source.length / 1024 / 1024 / seconds,
    wallMBPerSecondDecimal: source.length / 1_000_000 / (wall / 1000),
    parserMilliseconds: Number(milliseconds.toFixed(1)),
    wallMilliseconds: Number(wall.toFixed(1)),
    heapUsedBefore: before.heapUsed,
    heapUsedAfterGc: after.heapUsed,
    heapTotalAfter: after.heapTotal,
    rssAfter: after.rss,
    externalAfter: after.external,
  }, null, 2));
}

const warmup = buildDocument(5);
parse(warmup, 'warmup-5mb');
warmup.fill(0);

const document = buildDocument(targetMiB);
parse(document, `parse-${targetMiB}mb`);
