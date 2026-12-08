import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  IncrementalLexer,
  tokenize,
  tokenizeDetailed,
  lexChunks,
  decodeToken,
  RESIDENT_STATE_LIMIT,
  type Token,
} from '../src/index.ts';

const encoder = new TextEncoder();

function bytesOf(source: string | Uint8Array): Uint8Array {
  return typeof source === 'string' ? encoder.encode(source) : source;
}

function normalize(tokens: readonly Token[]): Array<[string, number, number]> {
  return tokens.map((token) => [token.kind, token.start, token.end] as [string, number, number]);
}

function chunkBytes(bytes: Uint8Array, size: number): Uint8Array[] {
  const chunks: Uint8Array[] = [];
  for (let start = 0; start < bytes.length; start += size) {
    chunks.push(bytes.subarray(start, Math.min(start + size, bytes.length)));
  }
  return chunks;
}

/** Deterministic PRNG so random fragmentation is reproducible. */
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

function randomChunks(bytes: Uint8Array, seed: number, maxSize = 24): Uint8Array[] {
  const random = mulberry32(seed);
  const chunks: Uint8Array[] = [];
  let start = 0;
  while (start < bytes.length) {
    const bias = random();
    const size = bias < 0.45 ? 1 : 1 + Math.floor(random() * maxSize);
    const end = Math.min(bytes.length, start + size);
    chunks.push(bytes.subarray(start, end));
    start = end;
  }
  return chunks;
}

function lexWithChunks(source: string | Uint8Array, chunks: Uint8Array[], options?: { emitWhitespace?: boolean }) {
  return lexChunks(chunks, options);
}

const TRICKY_FIXTURES: string[] = [
  // Slash disambiguation across contexts.
  'const a = 1 / 2; const b = /x[ab\\/]+/g;',
  'a / b; c = /re/; fn(/arg/); arr[, /z/]; return /r/;',
  'x++; y / 2; const obj = { a: 1 } / 2; const re = /a/g; re / 2;',
  'if (ready) { /regex/.test(x); }',
  // Comment opener/closer split points.
  'a//line comment\n b;',
  'a /* block comment with * stars */ b;',
  '/* closer split: *' + '/ done */',
  // Template interpolation with object braces, nested templates, unicode escapes.
  'const t = `outer ${ {x: 1, y: {z: 2}} + `inner ${v ?? `deep ${1}`}` } tail \\u{1F600} end`;',
  '`${ { a: [1, 2], b: {} } }`;',
  '`dollar $ not interpolation ${ 1 } and \\${escaped} \\u{00E9}`;',
  // Regex character classes with escaped brackets and split-sensitive bytes.
  'const r1 = /[a-z0-9_\\-\\/]+/gi;',
  'const r2 = /[\\]\\[{}]/u;',
  'const r3 = /a\\/b[\\]]c/;',
  // Strings with brace unicode escapes.
  'const s1 = "a\\u{1F600}b";',
  "const s2 = '\\u{0041}\\u{12345}';",
  // Numbers and operators.
  '0xFF + 0b1010 + 0o777 + 3.14e-2 + 1_000n + .5 + 1..toString();',
  'a === b !== c => d ?? e?.f && g || h ??= i &&= j ||= k **= 2;',
  // Unicode identifiers / whitespace.
  'let 变量 = "你好"; const emoji = `😀\\u{1F600}`; const　fullWidthSpace = 1;',
  // Mixed realistic expression.
  'const render = (model) => `result: ${model.items.map((it) => ({ id: it.id, name: `n-${it.name}` })).join(",")} / ${model.count}`;',
];

test('whole, fixed-size and random fragmentation produce identical token sequences', () => {
  const chunkSizes = [1, 2, 3, 5, 7, 13, 64, 256, 4096];
  for (const [fixtureIndex, source] of TRICKY_FIXTURES.entries()) {
    const bytes = bytesOf(source);
    const reference = tokenizeDetailed(bytes);
    const expected = normalize(reference.tokens);

    for (const size of chunkSizes) {
      const result = lexWithChunks(bytes, chunkBytes(bytes, size));
      assert.deepEqual(
        normalize(result.tokens),
        expected,
        `fixture ${fixtureIndex} chunk size ${size} token mismatch`,
      );
      assert.deepEqual(
        result.diagnostics,
        reference.diagnostics,
        `fixture ${fixtureIndex} chunk size ${size} diagnostics mismatch`,
      );
    }

    for (let seed = 1; seed <= 24; seed += 1) {
      const result = lexWithChunks(bytes, randomChunks(bytes, seed * 7919 + fixtureIndex));
      assert.deepEqual(
        normalize(result.tokens),
        expected,
        `fixture ${fixtureIndex} random seed ${seed} token mismatch`,
      );
      assert.deepEqual(
        result.diagnostics,
        reference.diagnostics,
        `fixture ${fixtureIndex} random seed ${seed} diagnostics mismatch`,
      );
    }
  }
});

test('byte-by-byte feeding via repeated push matches one-shot tokenize', () => {
  for (const source of TRICKY_FIXTURES) {
    const bytes = bytesOf(source);
    const lexer = new IncrementalLexer();
    const collected: Token[] = [];
    for (const byte of bytes) {
      for (const token of lexer.push(Uint8Array.of(byte))) collected.push(token);
    }
    const finished = lexer.finish();
    for (const token of finished.tokens) collected.push(token);
    assert.deepEqual(normalize(collected), normalize(tokenize(source)));
  }
});

test('default token stream is a contiguous byte partition', () => {
  for (const source of TRICKY_FIXTURES) {
    const bytes = bytesOf(source);
    const tokens = tokenize(source);
    assert.ok(tokens.length > 0, 'expected tokens');
    assert.equal(tokens[0].start, 0, `first token must start at 0 for ${JSON.stringify(source.slice(0, 40))}`);
    for (let index = 1; index < tokens.length; index += 1) {
      assert.equal(
        tokens[index].start,
        tokens[index - 1].end,
        `gap/overlap at token ${index} in ${JSON.stringify(source.slice(0, 60))}`,
      );
    }
    assert.equal(tokens[tokens.length - 1].end, bytes.length, 'last token must reach EOF');
  }
});

test('emitWhitespace:false removes ws tokens but stays chunk-invariant', () => {
  for (const source of TRICKY_FIXTURES) {
    const bytes = bytesOf(source);
    const whole = lexChunks([bytes], { emitWhitespace: false });
    assert.ok(whole.tokens.every((token) => token.kind !== 'ws'));
    const bytewise = lexChunks(chunkBytes(bytes, 1), { emitWhitespace: false });
    assert.deepEqual(normalize(bytewise.tokens), normalize(whole.tokens));
    const random = lexChunks(randomChunks(bytes, 12345), { emitWhitespace: false });
    assert.deepEqual(normalize(random.tokens), normalize(whole.tokens));
  }
});

test('slash disambiguation follows the previous significant token', () => {
  const pairs: Array<[string, Array<[string, string]>]> = [
    ['a / b', [['identifier', 'a'], ['punct', '/'], ['identifier', 'b']]],
    ['a/b', [['identifier', 'a'], ['punct', '/'], ['identifier', 'b']]],
    ['= /x/', [['punct', '='], ['regex', '/x/']]],
    ['(/y/)', [['punct', '('], ['regex', '/y/'], ['punct', ')']]],
    ['[, /z/]', [['punct', '['], ['punct', ','], ['regex', '/z/'], ['punct', ']']]],
    ['return /r/', [['keyword', 'return'], ['regex', '/r/']]],
    ['{ a: /q/ }', [['punct', '{'], ['identifier', 'a'], ['punct', ':'], ['regex', '/q/'], ['punct', '}']]],
    ['{a:1} / 2', [['punct', '{'], ['identifier', 'a'], ['punct', ':'], ['number', '1'], ['punct', '}'], ['punct', '/'], ['number', '2']]],
    ['x++ /b/', [['identifier', 'x'], ['punct', '++'], ['regex', '/b/']]],
    ['a // comment', [['identifier', 'a'], ['comment-line', '// comment']]],
    ['a /* c */ / d', [['identifier', 'a'], ['comment-block', '/* c */'], ['punct', '/'], ['identifier', 'd']]],
    ['= /* c */ /d/', [['punct', '='], ['comment-block', '/* c */'], ['regex', '/d/']]],
    ['/=/', [['regex', '/=/']]],
    ['a /= b', [['identifier', 'a'], ['punct', '/='], ['identifier', 'b']]],
  ];
  for (const [source, expected] of pairs) {
    const tokens = tokenize(source).filter((token) => token.kind !== 'ws');
    const actual = tokens.map((token) => [token.kind, decodeToken(source, token)] as [string, string]);
    assert.deepEqual(actual, expected, `slash case: ${source}`);
  }
});

test('comment markers split across chunks keep exact ranges', () => {
  const source = 'x/*abc*/y';
  const bytes = bytesOf(source);
  const whole = tokenize(source).filter((t) => t.kind.startsWith('comment'));
  // Split exactly between '/' and '*' of the opener and between '*' and '/'
  // of the closer.
  const openerSplit = lexChunks([bytes.subarray(0, 2), bytes.subarray(2)]);
  const closerSplit = lexChunks([
    bytes.subarray(0, 7), // x / * a b c *  (index 6 is the closer star)
    bytes.subarray(7), // / y
  ]);
  for (const result of [openerSplit, closerSplit]) {
    const comments = result.tokens.filter((t) => t.kind === 'comment-block');
    assert.equal(comments.length, 1);
    assert.deepEqual([comments[0].start, comments[0].end], [1, 8]);
    assert.equal(decodeToken(source, comments[0]), '/*abc*/');
  }
  assert.deepEqual(
    whole.map((t) => [t.kind, t.start, t.end]),
    [['comment-block', 1, 8]],
  );
});

test('template segmentation and brace stack are exact', () => {
  const cases: Array<[string, Array<[string, string]>]> = [
    ['`a${b}`', [
      ['template-head', '`a${'],
      ['identifier', 'b'],
      ['template-tail', '}`'],
    ]],
    ['`plain`', [['template', '`plain`']]],
    ['`${ `nested` }`', [
      ['template-head', '`${'],
      ['template', '`nested`'],
      ['template-tail', '}`'],
    ]],
    ['`${ {a:1} }`', [
      ['template-head', '`${'],
      ['punct', '{'],
      ['identifier', 'a'],
      ['punct', ':'],
      ['number', '1'],
      ['punct', '}'],
      ['template-tail', '}`'],
    ]],
    ['`a${x}b${y}c`', [
      ['template-head', '`a${'],
      ['identifier', 'x'],
      ['template-middle', '}b${'],
      ['identifier', 'y'],
      ['template-tail', '}c`'],
    ]],
  ];
  for (const [source, expected] of cases) {
    const tokens = tokenize(source).filter((token) => token.kind !== 'ws');
    const actual = tokens.map((token) => [token.kind, decodeToken(source, token)] as [string, string]);
    assert.deepEqual(actual, expected, `template case: ${source}`);
    const detailed = tokenizeDetailed(source);
    assert.equal(detailed.diagnostics.length, 0, `no diagnostics for balanced ${source}`);
  }
});

test('braces inside unicode escapes / strings / regexes never join the stack', () => {
  const source = 'const s = "\\u{1F600}{"; const t = `\\u{00E9}}`; const r = /\\u{2122}{/;';
  const detailed = tokenizeDetailed(source);
  assert.equal(detailed.diagnostics.length, 0, JSON.stringify(detailed.diagnostics));
  const kinds = detailed.tokens.map((t) => t.kind);
  assert.ok(kinds.includes('string'));
  assert.ok(kinds.includes('regex'));
  assert.ok(kinds.some((k) => k === 'template' || k === 'template-tail'));
  // Byte-wise and random fragmentation agree.
  const bytes = bytesOf(source);
  assert.deepEqual(normalize(lexChunks(chunkBytes(bytes, 1)).tokens), normalize(detailed.tokens));
  assert.deepEqual(normalize(lexChunks(randomChunks(bytes, 999)).tokens), normalize(detailed.tokens));
});

test('regex character class state survives byte splits', () => {
  const source = '/[a\\]b]/; /[c]/';
  const bytes = bytesOf(source);
  const whole = tokenizeDetailed(source);
  assert.equal(whole.diagnostics.length, 0);
  const regexes = whole.tokens.filter((t) => t.kind === 'regex');
  assert.equal(regexes.length, 2);
  assert.equal(decodeToken(source, regexes[0]), '/[a\\]b]/');
  assert.equal(decodeToken(source, regexes[1]), '/[c]/');
  for (const size of [1, 2, 3, 4]) {
    const result = lexChunks(chunkBytes(bytes, size));
    assert.deepEqual(normalize(result.tokens), normalize(whole.tokens), `class split size ${size}`);
    assert.equal(result.diagnostics.length, 0);
  }
});

test('end-of-stream diagnostics carry starting offsets', () => {
  const cases: Array<[string, Array<[string, number]>]> = [
    ['`abc', [['unterminated-template', 0]]],
    ['`a${b', [['unterminated-template', 0], ['unclosed-interpolation', 2]]],
    ['const f = () => {', [['unclosed-brace', 'const f = () => {'.indexOf('{')]]],
    ['"bad', [['unterminated-string', 0]]],
    ["'bad", [['unterminated-string', 0]]],
    ['/abc', [['unterminated-regex', 0]]],
    ['/* abc', [['unterminated-block-comment', 0]]],
    ['}', [['unmatched-closing-brace', 0]]],
    ['`a${ {x: 1', [
      ['unterminated-template', 0],
      ['unclosed-interpolation', '`a${ {x: 1'.indexOf('$')],
      ['unclosed-brace', '`a${ {x: 1'.indexOf('{', 4)],
    ]],
  ];
  for (const [source, expectedDiagnostics] of cases) {
    const { diagnostics } = tokenizeDetailed(source);
    const actual = diagnostics.map((d) => [d.code, d.start] as [string, number]);
    assert.deepEqual(actual, expectedDiagnostics, `diagnostics for ${JSON.stringify(source)}`);
    // Chunked feeding yields the same diagnostics.
    const chunked = lexChunks(chunkBytes(bytesOf(source), 1));
    assert.deepEqual(
      chunked.diagnostics.map((d) => [d.code, d.start]),
      expectedDiagnostics,
      `bytewise diagnostics for ${JSON.stringify(source)}`,
    );
  }
});

test('diagnostics are sorted by start offset', () => {
  const { diagnostics } = tokenizeDetailed('`a${ {');
  const starts = diagnostics.map((d) => d.start);
  assert.deepEqual(starts, [...starts].sort((a, b) => a - b));
});

test('UTF-8 multibyte sequences split across chunks stay correct', () => {
  const source = 'let 你好 = "😀";';
  const bytes = bytesOf(source);
  const whole = tokenizeDetailed(source);
  assert.equal(whole.diagnostics.length, 0, JSON.stringify(whole.diagnostics));
  const identifier = whole.tokens.find((t) => t.kind === 'identifier' && decodeToken(source, t) === '你好');
  assert.ok(identifier, 'CJK identifier must be recognized as one identifier token');
  // Force splits inside every multibyte sequence via byte-by-byte feeding.
  const bytewise = lexChunks(chunkBytes(bytes, 1));
  assert.deepEqual(normalize(bytewise.tokens), normalize(whole.tokens));
  assert.deepEqual(bytewise.diagnostics, whole.diagnostics);
  // Random fragmentation including splits inside UTF-8 sequences.
  for (let seed = 1; seed <= 10; seed += 1) {
    const random = lexChunks(randomChunks(bytes, seed * 131));
    assert.deepEqual(normalize(random.tokens), normalize(whole.tokens));
  }
});

test('random byte fuzz never throws and stays chunk-invariant', () => {
  const random = mulberry32(20261209);
  const alphabet = new TextEncoder().encode(
    'abcXYZ0123 /{}[]()$`\'"*=+-<>:;,!?&|^~\\\n\r\t',
  );
  const utf8Fragments = [
    new Uint8Array([0xe4, 0xbd, 0xa0]), // 你
    new Uint8Array([0xf0, 0x9f, 0x98, 0x80]), // 😀
    new Uint8Array([0xe2, 0x80, 0xa8]), // U+2028
  ];
  for (let iteration = 0; iteration < 120; iteration += 1) {
    const length = 1 + Math.floor(random() * 400);
    const generated: number[] = [];
    while (generated.length < length) {
      if (random() < 0.08) {
        const fragment = utf8Fragments[Math.floor(random() * utf8Fragments.length)];
        for (const value of fragment) generated.push(value);
      } else {
        generated.push(alphabet[Math.floor(random() * alphabet.length)]);
      }
    }
    const bytes = Uint8Array.from(generated.slice(0, length));
    const whole = tokenizeDetailed(bytes);
    const bytewise = lexChunks(chunkBytes(bytes, 1));
    assert.deepEqual(normalize(bytewise.tokens), normalize(whole.tokens), `fuzz iter ${iteration} bytewise`);
    assert.deepEqual(bytewise.diagnostics, whole.diagnostics, `fuzz iter ${iteration} diag`);
    const fragmented = lexChunks(randomChunks(bytes, iteration + 1, 8));
    assert.deepEqual(normalize(fragmented.tokens), normalize(whole.tokens), `fuzz iter ${iteration} random`);
    assert.deepEqual(fragmented.diagnostics, whole.diagnostics);
    // Partition invariant holds even for malformed byte streams.
    if (whole.tokens.length > 0) {
      assert.equal(whole.tokens[0].start, 0);
      for (let index = 1; index < whole.tokens.length; index += 1) {
        assert.equal(whole.tokens[index].start, whole.tokens[index - 1].end, `fuzz iter ${iteration} partition`);
      }
      assert.equal(whole.tokens[whole.tokens.length - 1].end, bytes.length);
    }
  }
});

test('resident state stays within the 64 KiB budget', () => {
  const flat = new TextEncoder().encode(TRICKY_FIXTURES.join('\n').repeat(200));
  const lexer = new IncrementalLexer();
  for (let offset = 0; offset < flat.length; offset += 4096) {
    lexer.push(flat.subarray(offset, offset + 4096));
  }
  lexer.finish();
  assert.ok(lexer.stateBytes() <= RESIDENT_STATE_LIMIT, `flat state ${lexer.stateBytes()}`);

  const depth = 4096;
  const nested = new TextEncoder().encode('{'.repeat(depth) + '}'.repeat(depth));
  const deep = new IncrementalLexer();
  deep.push(nested);
  const result = deep.finish();
  assert.equal(result.diagnostics.length, 0);
  assert.ok(deep.stateBytes() <= RESIDENT_STATE_LIMIT, `deep state ${deep.stateBytes()}`);
});

test('push returns per-slice tokens and finish flushes the tail', () => {
  const lexer = new IncrementalLexer();
  const first = lexer.push(new TextEncoder().encode('con'));
  assert.deepEqual(first, []);
  const second = lexer.push(new TextEncoder().encode('st x'));
  // `const` closes at the space inside the second slice; `x` stays open.
  assert.ok(second.some((token) => token.kind === 'keyword' && token.start === 0 && token.end === 5));
  const finished = lexer.finish();
  assert.ok(finished.tokens.some((token) => token.kind === 'identifier' && token.start === 6));
  assert.throws(() => lexer.push(new Uint8Array([0x61])), /finish/);
});

test('decodeToken reads UTF-8 source text for a range', () => {
  const source = 'x = "你好";';
  const tokens = tokenize(source);
  const stringToken = tokens.find((token) => token.kind === 'string');
  assert.ok(stringToken);
  assert.equal(decodeToken(source, stringToken), '"你好"');
});

test('empty input yields no tokens and no diagnostics', () => {
  assert.deepEqual(tokenize(''), []);
  const detailed = tokenizeDetailed(new Uint8Array(0));
  assert.deepEqual(detailed.tokens, []);
  assert.deepEqual(detailed.diagnostics, []);
  const lexer = new IncrementalLexer();
  assert.deepEqual(lexer.push(new Uint8Array(0)), []);
  assert.deepEqual(lexer.finish().tokens, []);
});

test('feed sink triples are identical to push Token objects', () => {
  const source = TRICKY_FIXTURES.join('\n');
  const bytes = bytesOf(source);
  const viaPush = lexChunks(chunkBytes(bytes, 7)).tokens;
  const lexer = new IncrementalLexer();
  const sinkTriples: Array<[string, number, number]> = [];
  for (const chunk of chunkBytes(bytes, 7)) {
    lexer.feed(chunk, (kind, start, end) => sinkTriples.push([kind, start, end]));
  }
  for (const token of lexer.finish().tokens) sinkTriples.push([token.kind, token.start, token.end]);
  assert.deepEqual(sinkTriples, normalize(viaPush));
});

test('deep unclosed brace stack stays inside the state budget and reports all starts', () => {
  const depth = 4096;
  const lexer = new IncrementalLexer();
  lexer.push(new TextEncoder().encode('{'.repeat(depth)));
  const result = lexer.finish();
  assert.equal(result.diagnostics.length, depth);
  assert.ok(lexer.stateBytes() <= RESIDENT_STATE_LIMIT, `state ${lexer.stateBytes()}`);
  assert.equal(result.diagnostics[0].start, 0);
  assert.equal(result.diagnostics[depth - 1].start, depth - 1);
});
