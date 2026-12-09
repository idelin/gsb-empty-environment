import { createReadStream, createWriteStream, statSync } from 'node:fs';
import { join } from 'node:path';
import { tmpdir } from 'node:os';
import { JsonnetStreamParser, type JsonnetEvent } from '../src/jsonnet-stream.ts';

interface BenchArgs {
  mb: number;
  chunkSize: number;
  tokens: boolean;
  keepFile: boolean;
}

function readArg(name: string, fallback: string): string {
  const withEquals = process.argv.find((argument) => argument.startsWith(`${name}=`));
  if (withEquals) return withEquals.slice(name.length + 1);
  const index = process.argv.indexOf(name);
  if (index >= 0 && process.argv[index + 1]) return process.argv[index + 1];
  return fallback;
}

function parseArgs(): BenchArgs {
  return {
    mb: Number(readArg('--mb', '100')),
    chunkSize: Number(readArg('--chunk', String(64 * 1024))),
    tokens: !process.argv.includes('--no-tokens'),
    keepFile: process.argv.includes('--keep-file'),
  };
}

async function writeFile(path: string, targetBytes: number): Promise<void> {
  const output = createWriteStream(path);
  const write = (text: string): Promise<void> =>
    new Promise((resolve, reject) => {
      output.write(text, (error) => (error ? reject(error) : resolve()));
    });
  const close = (): Promise<void> =>
    new Promise((resolve, reject) => {
      output.end((error?: Error | null) => (error ? reject(error) : resolve()));
    });

  await write('{\n');
  let written = 2;
  let index = 0;
  while (written < targetBytes) {
    const id = String(index).padStart(8, '0');
    const padding = 'x'.repeat(120 + (index % 240));
    const blockPadding = 'y'.repeat(100 + (index % 180));
    await write(`  // benchmark comment ${id} ${padding}\n`);
    await write(`  "string-${id}": "value ${padding} \\u0041 \\uD83D\\uDE00",\n`);
    await write(`  hidden-${id}:: 'hidden ${padding}',\n`);
    await write(`  forced-${id}::: "forced ${padding}",\n`);
    await write(`  merge-${id}+: { deep: [${index}, ${index + 1}, { key: "value ${padding}" }], count: ${index} },\n`);
    await write(`  block-${id}: |||\n    block line ${id} ${blockPadding}\n    second line ${blockPadding}\n  |||,\n`);
    await write(`  arrayComp-${id}: [value * ${index} for value in [1, 2, 3] if value > 0],\n`);
    await write(`  conditional-${id}: if ${index} > 0 then "yes ${padding}" else "no",\n`);
    await write(`  function-${id}: function(value) value + ${index},\n`);
    index += 1;
    written += Buffer.byteLength(`  // benchmark comment ${id} ${padding}\n`)
      + Buffer.byteLength(`  "string-${id}": "value ${padding} \\u0041 \\uD83D\\uDE00",\n`)
      + Buffer.byteLength(`  hidden-${id}:: 'hidden ${padding}',\n`)
      + Buffer.byteLength(`  forced-${id}::: "forced ${padding}",\n`)
      + Buffer.byteLength(`  merge-${id}+: { deep: [${index}, ${index + 1}, { key: "value ${padding}" }], count: ${index} },\n`)
      + Buffer.byteLength(`  block-${id}: |||\n    block line ${id} ${blockPadding}\n    second line ${blockPadding}\n  |||,\n`)
      + Buffer.byteLength(`  arrayComp-${id}: [value * ${index} for value in [1, 2, 3] if value > 0],\n`)
      + Buffer.byteLength(`  conditional-${id}: if ${index} > 0 then "yes ${padding}" else "no",\n`)
      + Buffer.byteLength(`  function-${id}: function(value) value + ${index},\n`);
  }
  await write('}\n');
  await close();
}

function formatBytes(value: number): string {
  return `${(value / 1024 / 1024).toFixed(2)} MiB`;
}

async function main(): Promise<void> {
  const args = parseArgs();
  const directory = process.env.TMPDIR || tmpdir();
  const path = join(directory, `jsonnet-stream-bench-${args.mb}mb.jsonnet`);
  const targetBytes = args.mb * 1024 * 1024;

  console.log(`Generating ${args.mb} MiB fixture at ${path}`);
  await writeFile(path, targetBytes);
  const size = statSync(path).size;
  if (globalThis.gc) globalThis.gc();
  const memoryBefore = process.memoryUsage();

  const counts: Record<string, number> = {};
  let eventCount = 0;
  const parser = new JsonnetStreamParser({
    emitTokens: args.tokens,
    onEvent: (event: JsonnetEvent) => {
      eventCount += 1;
      counts[event.type] = (counts[event.type] ?? 0) + 1;
    },
  });

  let bytesParsed = 0;
  let parserMilliseconds = 0;
  let parserCpuMicroseconds = 0;
  const wallStart = performance.now();
  const stream = createReadStream(path, { highWaterMark: args.chunkSize });
  for await (const chunk of stream) {
    const bytes = chunk as Uint8Array;
    bytesParsed += bytes.length;
    const started = performance.now();
    const cpuStarted = process.cpuUsage();
    parser.push(bytes);
    parserMilliseconds += performance.now() - started;
    const cpuDelta = process.cpuUsage(cpuStarted);
    parserCpuMicroseconds += cpuDelta.user + cpuDelta.system;
  }
  parser.finish();
  const wallMilliseconds = performance.now() - wallStart;
  const memoryAfterParse = process.memoryUsage();
  if (globalThis.gc) globalThis.gc();
  const memoryAfter = process.memoryUsage();

  const parserSeconds = parserMilliseconds / 1000;
  const wallSeconds = wallMilliseconds / 1000;
  const parserCpuSeconds = parserCpuMicroseconds / 1_000_000;
  console.log(JSON.stringify({
    sizeBytes: size,
    parsedBytes: bytesParsed,
    chunkSize: args.chunkSize,
    emitTokens: args.tokens,
    eventCount,
    parserThroughputMiBPerSecond: bytesParsed / 1024 / 1024 / parserSeconds,
    parserCpuThroughputMiBPerSecond: bytesParsed / 1024 / 1024 / parserCpuSeconds,
    parserCpuMilliseconds: Number((parserCpuMicroseconds / 1000).toFixed(1)),
    wallThroughputMiBPerSecond: bytesParsed / 1024 / 1024 / wallSeconds,
    parserMilliseconds: Number(parserMilliseconds.toFixed(1)),
    wallMilliseconds: Number(wallMilliseconds.toFixed(1)),
    heapUsedBefore: formatBytes(memoryBefore.heapUsed),
    heapUsedAfterParseBeforeGc: formatBytes(memoryAfterParse.heapUsed),
    heapUsedAfterGc: formatBytes(memoryAfter.heapUsed),
    heapTotalAfterParse: formatBytes(memoryAfterParse.heapTotal),
    heapTotalAfter: formatBytes(memoryAfter.heapTotal),
    rssAfter: formatBytes(memoryAfter.rss),
    externalAfter: formatBytes(memoryAfter.external),
    arrayBuffersAfter: formatBytes(memoryAfter.arrayBuffers),
    topEvents: Object.entries(counts).sort((a, b) => b[1] - a[1]).slice(0, 12),
  }, null, 2));

  if (!args.keepFile) {
    const { rmSync } = await import('node:fs');
    rmSync(path, { force: true });
  }
}

main().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
