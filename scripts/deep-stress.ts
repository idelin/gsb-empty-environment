import assert from 'node:assert/strict';
import { parseJqFast, parseJqFastChunks } from '../src/jq-fast-stream.ts';
import type { StreamChunk } from '../src/jq-stream-parser.ts';

const encoder = new TextEncoder();

function makeDeep(depth: number): string {
  let source = '"leaf"';
  for (let level = 0; level < depth; level += 1) {
    source = `"l${level} \\( {i:${level}, child:${source}, ($k${level}): @uri "f${level} \\(${level + 1})"} | .c )"`;
  }
  return source;
}

function byteChunks(bytes: Uint8Array): StreamChunk[] {
  return Array.from(bytes, (byte) => Uint8Array.of(byte));
}

function randomChunks(bytes: Uint8Array, seed: number): StreamChunk[] {
  let state = seed >>> 0;
  const random = () => {
    state = (Math.imul(state, 1664525) + 1013904223) >>> 0;
    return state / 4294967296;
  };
  const chunks: StreamChunk[] = [];
  let offset = 0;
  while (offset < bytes.length) {
    const size = 1 + Math.floor(random() * 17);
    chunks.push(bytes.subarray(offset, Math.min(bytes.length, offset + size)));
    offset += size;
  }
  return chunks;
}

for (const depth of [64, 128, 256]) {
  const source = makeDeep(depth);
  const bytes = encoder.encode(source);
  const whole = parseJqFast(source);
  assert.equal(whole.diagnostics.length, 0, JSON.stringify(whole.diagnostics.slice(0, 3)));
  const bytewise = parseJqFastChunks(byteChunks(bytes));
  assert.deepEqual(bytewise, whole);
  for (const seed of [1, 2, 3]) {
    const random = parseJqFastChunks(randomChunks(bytes, seed * 999 + depth));
    assert.deepEqual(random, whole);
  }
  console.log(`depth=${depth} bytes=${bytes.length} tokens=${whole.tokens.length} nodes=${whole.nodes.length} ok`);
}

for (const depth of [512]) {
  const source = makeDeep(depth);
  const bytes = encoder.encode(source);
  const whole = parseJqFast(source);
  assert.equal(whole.diagnostics.length, 0, JSON.stringify(whole.diagnostics.slice(0, 3)));
  const bytewise = parseJqFastChunks(byteChunks(bytes));
  assert.equal(bytewise.diagnostics.length, 0);
  assert.equal(bytewise.programs.length, whole.programs.length);
  assert.equal(bytewise.tokens.length, whole.tokens.length);
  console.log(`deep-parse depth=${depth} bytes=${bytes.length} tokens=${whole.tokens.length} nodes=${whole.nodes.length} ok`);
}
