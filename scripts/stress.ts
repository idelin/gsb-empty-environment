import { createHash } from 'node:crypto';
import { NestedMultipartStreamParser } from '../src/nested-multipart-parser.ts';
import { MultipartStreamParser } from '../src/multipart-stream-parser.ts';
import type { NestedMultipartEvent } from '../src/multipart-types.ts';

const MEGABYTE = 1024 * 1024;
const sizeMegabytes = Number(process.env.STRESS_MB ?? 100);
const bodyLength = sizeMegabytes * MEGABYTE;
const boundary = 'stress-boundary-0123456789abcdef';
const encoder = new TextEncoder();

function text(value: string): Uint8Array {
  return encoder.encode(value);
}

function seededRandom(seed: number): () => number {
  let state = seed >>> 0;
  return () => {
    state = (state + 0x6d2b79f5) >>> 0;
    let value = state;
    value = Math.imul(value ^ (value >>> 15), value | 1);
    value ^= value + Math.imul(value ^ (value >>> 7), value | 61);
    return ((value ^ (value >>> 14)) >>> 0) / 4294967296;
  };
}

function* randomChunks(
  data: Uint8Array,
  seed: number,
  maximumChunkSize: number,
): Generator<Uint8Array> {
  const random = seededRandom(seed);
  const choices = [1, 2, 4, 8, 32, 256, 1024, 4096, 16384, 65536];
  let offset = 0;
  while (offset < data.length) {
    const choice = choices[Math.floor(random() * choices.length)] ?? maximumChunkSize;
    const size = Math.min(data.length - offset, Math.max(1, Math.min(maximumChunkSize, choice)));
    yield data.subarray(offset, offset + size);
    offset += size;
  }
}

function buildStressBody(length: number): Uint8Array {
  const body = new Uint8Array(length);
  let state = 0x12345678;
  for (let index = 0; index < length; index += 1) {
    state = (Math.imul(state, 1664525) + 1013904223) >>> 0;
    body[index] = state >>> 24;
  }

  const decoys = [
    text(`\n--${boundary}X`),
    text(`\r\n--${boundary}-extra\r\n`),
    text(`\r\n--${boundary} --not-real\r\n`),
    text(`\r\n--${boundary}\t--junk\r\n`),
    text(`\r\n--${boundary}--prefix\r\n`),
    text(`\r\n--${boundary}   trailing-space\r\n`),
  ];

  decoys.forEach((decoy, index) => {
    const offset = Math.floor(((index + 1) * length) / (decoys.length + 2));
    body.set(decoy, offset);
  });

  return body;
}

function assert(condition: boolean, message: string): asserts condition {
  if (!condition) throw new Error(message);
}

function digest(bytes: Uint8Array): string {
  return createHash('sha256').update(bytes).digest('hex');
}

function runSingleLayer(body: Uint8Array, expectedDigest: string): void {
  const parser = new MultipartStreamParser({ boundary });
  const hash = createHash('sha256');
  const prefix = text(
    `--${boundary}\r\nContent-Type: application/octet-stream\r\n\r\n`,
  );
  const suffix = text(`\r\n--${boundary}--\r\n`);

  let headersCount = 0;
  let dataEvents = 0;
  let hashedBytes = 0;
  let maxLookahead = 0;
  let expectedOffset = -1;
  const started = process.hrtime.bigint();

  const feed = (chunk: Uint8Array): void => {
    const events = parser.push(chunk);
    maxLookahead = Math.max(maxLookahead, parser.lookaheadBytes);
    assert(
      parser.lookaheadBytes <= boundary.length * 2,
      `lookahead ${parser.lookaheadBytes} exceeds ${boundary.length * 2}`,
    );

    for (const event of events) {
      if (event.kind === 'headers') {
        headersCount += 1;
        expectedOffset = event.bodyOffset;
      }
      if (event.kind === 'data') {
        assert(event.offset === expectedOffset, `non-contiguous offset ${event.offset} !== ${expectedOffset}`);
        expectedOffset += event.data.length;
        hash.update(event.data);
        hashedBytes += event.data.length;
        dataEvents += 1;
      }
    }
  };

  for (const chunk of randomChunks(prefix, 101, 128)) feed(chunk);
  for (const chunk of randomChunks(body, 202, 1 << 20)) feed(chunk);
  for (const chunk of randomChunks(suffix, 303, 128)) feed(chunk);
  for (const event of parser.end()) {
    if (event.kind === 'end') assert(event.offset === prefix.length + body.length + suffix.length, 'unexpected end offset');
  }

  const elapsedMs = Number(process.hrtime.bigint() - started) / 1_000_000;
  assert(headersCount === 1, `expected one header block, got ${headersCount}`);
  assert(hashedBytes === body.length, `hashed ${hashedBytes} bytes, expected ${body.length}`);
  assert(hash.digest('hex') === expectedDigest, 'single-layer byte reconstruction hash mismatch');
  console.log(
    `single-layer OK: ${sizeMegabytes} MB, ${dataEvents} data events, ${elapsedMs.toFixed(1)} ms, maxLookahead=${maxLookahead}/${boundary.length * 2}`,
  );
}

function runNested(body: Uint8Array, expectedBodyDigest: string): void {
  const outerBoundary = 'outer-stress-boundary';
  const innerBoundary = 'inner-stress-boundary';
  const deepBoundary = 'deep-stress-boundary';
  const parser = new NestedMultipartStreamParser({
    boundary: outerBoundary,
    maxDepth: 4,
  });
  const hashes = new Map<string, ReturnType<typeof createHash>>();
  let dataEvents = 0;
  let maxBuffered = 0;
  const started = process.hrtime.bigint();

  const segments: Array<[string, Uint8Array, number, number]> = [
    [
      'outer-prefix',
      text(`--${outerBoundary}\r\nContent-Type: multipart/mixed; boundary=${innerBoundary}\r\n\r\n`),
      401,
      256,
    ],
    [
      'inner-prefix',
      text(`--${innerBoundary}\r\nContent-Type: multipart/mixed; boundary=${deepBoundary}\r\n\r\n`),
      402,
      256,
    ],
    [
      'deep-prefix',
      text(`--${deepBoundary}\r\nContent-Type: application/octet-stream\r\n\r\n`),
      403,
      256,
    ],
    ['body', body, 404, 1 << 20],
    ['deep-close', text(`\r\n--${deepBoundary}--\r\n`), 405, 128],
    [
      'inner-next',
      text(`\r\n--${innerBoundary}\r\nContent-Type: text/plain\r\n\r\ninner-leaf\r\n--${innerBoundary}--\r\n`),
      406,
      256,
    ],
    [
      'outer-next',
      text(`\r\n--${outerBoundary}\r\nContent-Type: text/plain\r\n\r\nouter-leaf\r\n--${outerBoundary}--\r\n`),
      407,
      256,
    ],
  ];

  const consume = (events: readonly NestedMultipartEvent[]): void => {
    maxBuffered = Math.max(maxBuffered, parser.bufferedBytes);
    for (const event of events) {
      if (event.kind !== 'data') continue;
      const path = event.path.join('/');
      let hash = hashes.get(path);
      if (!hash) {
        hash = createHash('sha256');
        hashes.set(path, hash);
      }
      hash.update(event.data);
      dataEvents += 1;
    }
  };

  for (const [name, segment, seed, maxSize] of segments) {
    for (const chunk of randomChunks(segment, seed, maxSize)) {
      consume(parser.push(chunk));
    }
    console.log(`nested segment ${name} fed`);
  }
  consume(parser.end());

  const elapsedMs = Number(process.hrtime.bigint() - started) / 1_000_000;
  assert(
    hashes.get('0/0/0')?.digest('hex') === expectedBodyDigest,
    'nested deep body hash mismatch',
  );
  assert(
    hashes.get('0/1')?.digest('hex') === digest(text('inner-leaf')),
    'nested inner leaf mismatch',
  );
  assert(
    hashes.get('1')?.digest('hex') === digest(text('outer-leaf')),
    'nested outer leaf mismatch',
  );
  console.log(
    `nested OK: ${sizeMegabytes} MB deep leaf, ${dataEvents} data events, ${elapsedMs.toFixed(1)} ms, maxBuffered=${maxBuffered}`,
  );
}

function main(): void {
  console.log(`Building ${sizeMegabytes} MB deterministic body...`);
  const body = buildStressBody(bodyLength);
  const expectedDigest = digest(body);
  runSingleLayer(body, expectedDigest);
  runNested(body, expectedDigest);
  console.log('STRESS PASS');
}

main();
