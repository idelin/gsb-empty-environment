import assert from 'node:assert/strict';
import { test } from 'node:test';
import {
  JqStreamParser,
  parseJq,
  parseJqChunks,
  type ParseJqResult,
  type StreamChunk,
} from '../src/jq-stream-parser.ts';

const encoder = new TextEncoder();

function mulberry32(seed: number): () => number {
  let state = seed >>> 0;
  return () => {
    state = (state + 0x6d2b79f5) >>> 0;
    let t = state;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

function fixedChunks(bytes: Uint8Array, size: number): StreamChunk[] {
  const chunks: StreamChunk[] = [];
  for (let offset = 0; offset < bytes.length; offset += size) {
    chunks.push(bytes.subarray(offset, Math.min(bytes.length, offset + size)));
  }
  return chunks;
}

function byteChunks(bytes: Uint8Array): StreamChunk[] {
  return Array.from(bytes, (byte) => Uint8Array.of(byte));
}

function randomChunks(bytes: Uint8Array, seed: number, maxSize = 23): StreamChunk[] {
  const rng = mulberry32(seed);
  const chunks: StreamChunk[] = [];
  let offset = 0;
  while (offset < bytes.length) {
    const size = 1 + Math.floor(rng() * maxSize);
    chunks.push(bytes.subarray(offset, Math.min(bytes.length, offset + size)));
    offset += size;
  }
  return chunks;
}

function parseWithChunking(source: string, mode: 'byte' | number | 'random', seed = 1): ParseJqResult {
  const bytes = encoder.encode(source);
  const chunks =
    mode === 'byte'
      ? byteChunks(bytes)
      : typeof mode === 'number'
        ? fixedChunks(bytes, mode)
        : randomChunks(bytes, seed);
  return parseJqChunks(chunks);
}

const CORPUS: string[] = [
  '.',
  '.foo.bar[0]?',
  '1 + 2 * (3 - 4)',
  'null // 1 // 2',
  '1, 2 | . + 1',
  '[1, 2, 3]',
  '[]',
  '{"a": .x, "b": [true, null, false]}',
  '{a: .x, ($k): .y, shorthand}',
  '"plain ASCII text"',
  '"Unicode: é 😀 \\u00e9 \\uD83D\\uDE00"',
  '"a \\(1 + 2) b \\("nested \\(3 * 2)") end"',
  '@base64 "abc"',
  '@uri "a b"',
  '@base64 "value \\(1 + 2)"',
  '"outer \\( {"a": [1, 2], ($k): @uri "inner \\(42)"} | .a )"',
  '# leading comment\n1 | 2 # trailing comment\n; 3',
  'def identity($x): $x; identity(7)',
  'def map_filter(f): [.[] | f]; map_filter(. + 1)',
  'if .x then 1 elif .y then 2 else 3 end',
  'try risky() catch error_message',
  'reduce [1, 2, 3][] as $item (0; . + $item)',
  'foreach [1, 2][] as $item (0; . + $item; . * 2)',
  '. as $x | $x + 1',
  'label $out | break $out',
  '{"deep": {"nested": [{"x": "a \\( {($k): [1 | .]} )"}]}}',
  'def f(a; $b): a + $b; f(1; 2)',
  '1; 2; 3',
  ';',
  '1;;2',
];

test('whole input builds programs and token stream', () => {
  const result = parseJq('{"a": .x, ($k): .y} | "v\\($k)"');
  assert.equal(result.diagnostics.length, 0, JSON.stringify(result.diagnostics, null, 2));
  assert.equal(result.programs.length, 1);
  const program = result.programs[0];
  assert.equal(program.type, 'program');
  assert.equal(program.start.offset, 0);
  assert.equal(program.end.offset, encoder.encode('{"a": .x, ($k): .y} | "v\\($k)"').length);
  assert.ok(result.tokens.some((token) => token.type === 'interpolation-start'));
  assert.ok(result.tokens.some((token) => token.type === 'interpolation-end'));
});

for (const source of CORPUS) {
  test(`chunking equivalence for ${source.slice(0, 80)}`, () => {
    const whole = parseJq(source);
    const bytewise = parseWithChunking(source, 'byte');
    assert.deepEqual(bytewise, whole);

    for (const size of [1, 2, 3, 4, 5, 7, 8, 13, 16, 31, 64, 128]) {
      const chunked = parseWithChunking(source, size);
      assert.deepEqual(chunked, whole, `fixed chunk size ${size}`);
    }

    for (const seed of [1, 2, 3, 42, 99]) {
      const random = parseWithChunking(source, 'random', seed);
      assert.deepEqual(random, whole, `random seed ${seed}`);
    }
  });
}

test('split between backslash and interpolation parenthesis is equivalent', () => {
  const source = '"a\\(1 + 2)b"';
  const bytes = encoder.encode(source);
  const cut = bytes.indexOf(0x5c);
  const chunks = [bytes.subarray(0, cut + 1), bytes.subarray(cut + 1)];
  const chunked = parseJqChunks(chunks);
  assert.deepEqual(chunked, parseJq(source));
  assert.equal(chunked.diagnostics.length, 0);
  const interpStart = chunked.tokens.find((token) => token.type === 'interpolation-start');
  assert.ok(interpStart);
  assert.equal(interpStart?.start.offset, cut);
});

test('split multibyte UTF-8 and surrogate escapes remain equivalent', () => {
  const source = '"é😀\\uD83D\\uDE00-end"';
  const whole = parseJq(source);
  assert.equal(whole.diagnostics.length, 0, JSON.stringify(whole.diagnostics));
  const bytes = encoder.encode(source);
  const emojiStart = bytes.indexOf(0xf0);
  assert.ok(emojiStart > 0);
  const splitEmoji = parseJqChunks([
    bytes.subarray(0, emojiStart + 1),
    bytes.subarray(emojiStart + 1, emojiStart + 3),
    bytes.subarray(emojiStart + 3),
  ]);
  assert.deepEqual(splitEmoji, whole);

  const surrogateBackslash = source.indexOf('\\uD83D');
  const byteOffset = encoder.encode(source.slice(0, surrogateBackslash)).length;
  const splitSurrogate = parseJqChunks([
    bytes.subarray(0, byteOffset + 2),
    bytes.subarray(byteOffset + 2, byteOffset + 6),
    bytes.subarray(byteOffset + 6),
  ]);
  assert.deepEqual(splitSurrogate, whole);
});

test('reports unclosed interpolation with line, column and byte offset', () => {
  const source = '"x \\(1 + 2"';
  const result = parseJq(source);
  const diagnostic = result.diagnostics.find((item) => item.code === 'unclosed-interpolation');
  assert.ok(diagnostic, JSON.stringify(result.diagnostics, null, 2));
  assert.equal(diagnostic?.start.offset, source.indexOf('\\('));
  assert.equal(diagnostic?.start.line, 1);
  assert.equal(diagnostic?.start.column, source.indexOf('\\(') + 1);
  assert.equal(diagnostic?.end.offset, encoder.encode(source).length);
});

test('reports illegal escape when slice ends after backslash', () => {
  const source = '"a\\q"';
  const bytes = encoder.encode(source);
  const backslash = source.indexOf('\\');
  const chunked = parseJqChunks([bytes.subarray(0, backslash + 1), bytes.subarray(backslash + 1)]);
  const diagnostic = chunked.diagnostics.find((item) => item.code === 'invalid-escape');
  assert.ok(diagnostic, JSON.stringify(chunked.diagnostics, null, 2));
  assert.equal(diagnostic.start.offset, backslash);
  assert.equal(diagnostic.start.column, backslash + 1);
  assert.equal(diagnostic.end.offset, backslash + 2);
  assert.deepEqual(chunked, parseJq(source));
});

test('reports invalid unicode escape location', () => {
  const result = parseJq('"\\uZZZZ"');
  const diagnostic = result.diagnostics.find((item) => item.code === 'invalid-unicode-escape');
  assert.ok(diagnostic);
  assert.equal(diagnostic?.start.offset, 1);
  assert.equal(diagnostic?.start.column, 2);
});

test('reports dangling pipe at operator span', () => {
  const result = parseJq('1 |');
  const diagnostic = result.diagnostics.find((item) => item.code === 'dangling-pipe');
  assert.ok(diagnostic, JSON.stringify(result.diagnostics, null, 2));
  assert.equal(diagnostic?.start.offset, 2);
  assert.equal(diagnostic?.start.line, 1);
  assert.equal(diagnostic?.start.column, 3);
  assert.equal(diagnostic?.end.offset, 3);
});

test('reports malformed reduce variable binding', () => {
  const source = 'reduce .[] as 2 (0; .)';
  const result = parseJq(source);
  const diagnostic = result.diagnostics.find((item) => item.code === 'invalid-binding');
  assert.ok(diagnostic, JSON.stringify(result.diagnostics, null, 2));
  assert.equal(diagnostic?.start.offset, source.indexOf('2'));
  assert.equal(diagnostic?.start.column, source.indexOf('2') + 1);
});

test('recovers at semicolon and continues later top-level programs', () => {
  const result = parseJq('1 |; 2; 3');
  assert.equal(result.programs.length, 3);
  assert.equal(result.programs[0].type, 'error-program');
  assert.equal(result.programs[1].type, 'program');
  assert.equal(result.programs[2].type, 'program');
  const secondExpression = result.programs[1].expression as { value?: number };
  const thirdExpression = result.programs[2].expression as { value?: number };
  assert.equal(secondExpression.value, 2);
  assert.equal(thirdExpression.value, 3);
  assert.ok(result.diagnostics.some((item) => item.code === 'dangling-pipe'));
});

test('stream callbacks receive incremental token and program events', () => {
  const tokens: string[] = [];
  const programs: number[] = [];
  const parser = new JqStreamParser({
    onToken: (token) => tokens.push(token.type),
    onProgram: () => programs.push(programs.length + 1),
  });
  parser.push(encoder.encode('1; '));
  parser.push(encoder.encode('"a \\(2)"; '));
  parser.finish();
  assert.deepEqual(programs, [1, 2]);
  assert.ok(tokens.includes('interpolation-start'));
  assert.ok(tokens.includes('interpolation-end'));
  assert.ok(tokens.indexOf('string-start') < tokens.indexOf('interpolation-start'));
});

test('deep nested interpolation chunking never diverges or throws', () => {
  const depth = 32;
  let source = '"leaf"';
  for (let level = 0; level < depth; level += 1) {
    source = `"level${level} \\( {index: ${level}, child: ${source}, ($k${level}): @uri "fmt ${level} \\(${level + 1})"} | .child )"`;
  }
  const whole = parseJq(source);
  assert.equal(whole.diagnostics.length, 0, JSON.stringify(whole.diagnostics.slice(0, 5), null, 2));
  const bytes = encoder.encode(source);
  const bytewise = parseJqChunks(byteChunks(bytes));
  assert.deepEqual(bytewise, whole);
  for (const seed of [7, 19, 123]) {
    assert.deepEqual(parseJqChunks(randomChunks(bytes, seed, 7)), whole);
  }
  assert.ok(source.length > 2000);
});

test('random arbitrary byte slices do not throw', () => {
  const rng = mulberry32(20261210);
  const syntaxBytes = encoder.encode(' . {}[]()$@"\\( |;,:?+-*/<>=!#\\uD83D\\uDE00é ');
  for (let iteration = 0; iteration < 300; iteration += 1) {
    const length = 1 + Math.floor(rng() * 120);
    const bytes = new Uint8Array(length);
    for (let index = 0; index < length; index += 1) {
      if (rng() < 0.68) {
        bytes[index] = syntaxBytes[Math.floor(rng() * syntaxBytes.length)] ?? 0x20;
      } else {
        bytes[index] = Math.floor(rng() * 256);
      }
    }
    const chunks = randomChunks(bytes, iteration + 1, 9);
    const result = parseJqChunks(chunks);
    assert.ok(Array.isArray(result.diagnostics));
    const bytewise = parseJqChunks(byteChunks(bytes));
    assert.deepEqual(bytewise, result);
  }
});

test('many semicolon programs recover and stream with bounded callback collection', () => {
  const source = Array.from({ length: 5000 }, (_, index) => `${index % 17} |?`).join('; ');
  const bytes = encoder.encode(source);
  let programCount = 0;
  let tokenCount = 0;
  const parser = new JqStreamParser({
    onProgram: () => {
      programCount += 1;
    },
    onToken: () => {
      tokenCount += 1;
    },
  });
  for (const chunk of fixedChunks(bytes, 4096)) parser.push(chunk);
  parser.finish();
  assert.equal(programCount, 5000);
  assert.ok(tokenCount > 10000);
});
