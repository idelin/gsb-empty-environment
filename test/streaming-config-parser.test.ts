import test from 'node:test';
import assert from 'node:assert/strict';
import {
  ConfigParseError,
  MAX_BLOCK_DEPTH,
  StreamingConfigParser,
  parseConfig,
  parseEventStream,
  createStreamingParser,
  type ParserEvent,
  type StreamingConfigParserOptions,
  type StringValueEvent,
} from '../src/streaming-config-parser.ts';

const encoder = new TextEncoder();
const decoder = new TextDecoder('utf-8');

function toBytes(input: string | Uint8Array): Uint8Array {
  return typeof input === 'string' ? encoder.encode(input) : input;
}

interface RunResult {
  readonly events: ParserEvent[];
  readonly error: ConfigParseError | null;
}

function runChunks(
  input: string | Uint8Array,
  chunks: readonly Uint8Array[],
  options: StreamingConfigParserOptions = {},
): RunResult {
  const events: ParserEvent[] = [];
  const parser = new StreamingConfigParser({
    ...options,
    onEvent: (event) => events.push(event),
  });
  let error: ConfigParseError | null = null;
  try {
    for (const chunk of chunks) parser.push(chunk);
    parser.end();
  } catch (caught) {
    assert.ok(caught instanceof ConfigParseError);
    error = caught;
  }
  return { events, error };
}

function runWhole(input: string | Uint8Array, options?: StreamingConfigParserOptions): RunResult {
  const bytes = toBytes(input);
  return runChunks(bytes, [bytes], options);
}

function fixedChunks(bytes: Uint8Array, size: number): Uint8Array[] {
  const chunks: Uint8Array[] = [];
  for (let offset = 0; offset < bytes.length; offset += size) {
    chunks.push(bytes.slice(offset, Math.min(offset + size, bytes.length)));
  }
  return chunks;
}

function singleByteChunks(bytes: Uint8Array): Uint8Array[] {
  return fixedChunks(bytes, 1);
}

function mulberry32(seed: number): () => number {
  let state = seed >>> 0;
  return () => {
    state = (state + 0x6d2b79f5) | 0;
    let value = Math.imul(state ^ (state >>> 15), 1 | state);
    value = (value + Math.imul(value ^ (value >>> 7), 61 | value)) ^ value;
    return ((value ^ (value >>> 14)) >>> 0) / 4294967296;
  };
}

function randomChunks(bytes: Uint8Array, seed: number, maximumSize = 31): Uint8Array[] {
  const random = mulberry32(seed);
  const chunks: Uint8Array[] = [];
  let offset = 0;
  while (offset < bytes.length) {
    const remaining = bytes.length - offset;
    const size = 1 + Math.floor(random() * Math.min(maximumSize, remaining));
    chunks.push(bytes.slice(offset, offset + size));
    offset += size;
  }
  return chunks;
}

function assertSameRun(actual: RunResult, expected: RunResult): void {
  assert.deepEqual(actual.events, expected.events);
  if (expected.error === null) {
    assert.equal(actual.error, null);
    return;
  }
  assert.ok(actual.error instanceof ConfigParseError);
  assert.equal(actual.error.code, expected.error.code);
  assert.equal(actual.error.byteOffset, expected.error.byteOffset);
  assert.equal(actual.error.line, expected.error.line);
  assert.equal(actual.error.column, expected.error.column);
  assert.deepEqual(actual.error.range, expected.error.range);
  assert.equal(actual.error.message, expected.error.message);
}

function assertAllChunkingsEquivalent(
  input: string | Uint8Array,
  options?: StreamingConfigParserOptions,
  seeds = [1, 2, 3, 4, 5, 6, 7, 8],
): void {
  const bytes = toBytes(input);
  const whole = runWhole(bytes, options);
  const strategies: Array<readonly Uint8Array[]> = [
    singleByteChunks(bytes),
    fixedChunks(bytes, 2),
    fixedChunks(bytes, 3),
    fixedChunks(bytes, 7),
    fixedChunks(bytes, 17),
    ...seeds.map((seed) => randomChunks(bytes, seed)),
  ];

  for (const chunks of strategies) {
    assertSameRun(runChunks(bytes, chunks, options), whole);
  }

  for (let cut = 1; cut < bytes.length; cut += 1) {
    const split = [bytes.slice(0, cut), bytes.slice(cut)];
    assertSameRun(runChunks(bytes, split, options), whole);
  }
}

const SAMPLE = String.raw`service inference <
  name: "model"
  description: "merge-"
    "A\101\x42\uD83D\uDE00"
  [team.platform]: true
  limits {
    port: 8080
    ratio: 1.5
  }
>
`;

const EDGE_CASES = [
  String.raw`adjacent: "first"

  "second"   "third"`,
  String.raw`surrogate: "pair=\uD83D\uDE00-end"`,
  String.raw`nested: <
  outer: <
    inner {
      value: "x"
    }
  >
>`,
  'compact: <inner: 1>',
  'comparison: a>b+c<=2',
  'spaced-root-comparison: cpu > 80',
  'spaced-brace-comparison: {\n  ratio: cpu > 80\n}',
  'spaced-angle-comparison: <\n  ratio: cpu > 80\n>',
  'nested-angle-comparison: <\n  outer: <\n    ratio: a >= b && c >> d\n  >\n>',
  String.raw`comments: # leading comment
  key: "value" # trailing comment
  # [extension.key]: false
  ext [x.y]: "not-an-extension"`,
  'crlf: "ok"\r\nnext: 42\r\n',
  'unicode-raw: "héllo😀"',
  String.raw`octal: "\101\102\103" hex: "\x41\x42"`,
];

const INVALID_CASES = [
  { name: 'bad escape', input: 'bad: "\\q"' },
  { name: 'truncated unicode', input: 'bad: "\\u12"' },
  { name: 'unclosed string', input: 'bad: "abc' },
  { name: 'unclosed brace', input: 'outer: {' },
  { name: 'mismatched closer', input: '{ >' },
  { name: 'unexpected closer', input: '}' },
  { name: 'invalid utf8', input: new Uint8Array([0x61, 0x3a, 0x20, 0x22, 0xff, 0x22]) },
  { name: 'depth', input: '{'.repeat(MAX_BLOCK_DEPTH + 1) + '}'.repeat(MAX_BLOCK_DEPTH + 1) },
  {
    name: 'string limit',
    input: 'limit: "' + 'a'.repeat(65537) + '"',
  },
];

test('emits the complete ordered event protocol for the representative descriptor', () => {
  const result = runWhole(SAMPLE);
  assert.equal(result.error, null);
  assert.deepEqual(
    result.events.map((event) => event.type),
    [
      'field-start',
      'scalar',
      'block-open',
      'field-start',
      'string',
      'field-start',
      'string',
      'field-start',
      'scalar',
      'field-start',
      'block-open',
      'field-start',
      'scalar',
      'field-start',
      'scalar',
      'block-close',
      'block-close',
    ],
  );

  const description = result.events.filter((event): event is StringValueEvent => event.type === 'string')[1];
  assert.equal(description.value, 'merge-AAB😀');
  assert.equal(description.segmentCount, 2);
  assert.equal(description.utf8ByteLength, 13);
  assert.deepEqual(description.byteRange, [
    SAMPLE.indexOf('"merge-"'),
    SAMPLE.indexOf(String.raw`\uDE00"`) + String.raw`\uDE00"`.length,
  ]);

  const extension = result.events.find((event) => event.type === 'field-start' && event.key === 'team.platform');
  assert.ok(extension?.type === 'field-start');
  assert.equal(extension.extension, true);
  assert.equal(extension.rawKey, '[team.platform]');
  assert.equal(extension.separator, ':');
  assert.deepEqual(extension.path, ['service', 'team.platform']);

  const closes = result.events.filter((event) => event.type === 'block-close');
  assert.equal(closes.length, 2);
  assert.equal(closes[0]?.block, 'brace');
  assert.equal(closes[0]?.ownerKey, 'limits');
  assert.equal(closes[1]?.block, 'angle');
  assert.equal(closes[1]?.ownerKey, 'service');
});

test('keeps line, column, and half-open byte ranges exact', () => {
  const input = 'a: "x"\n';
  const result = runWhole(input);
  assert.equal(result.error, null);
  const field = result.events[0];
  const value = result.events[1];
  assert.ok(field?.type === 'field-start' && value?.type === 'string');

  assert.deepEqual(field.byteRange, [0, 1]);
  assert.equal(field.line, 1);
  assert.equal(field.column, 1);
  assert.equal(field.endLine, 1);
  assert.equal(field.endColumn, 2);

  assert.deepEqual(value.byteRange, [3, 6]);
  assert.equal(value.range.start.line, 1);
  assert.equal(value.range.start.column, 4);
  assert.equal(value.range.end.line, 1);
  assert.equal(value.range.end.column, 7);
  assert.equal(decoder.decode(toBytes(input).subarray(...value.byteRange)), '"x"');

  const crlf = runWhole('a: 1\r\nb: 2');
  const secondField = crlf.events.find((event) => event.type === 'field-start' && event.key === 'b');
  assert.ok(secondField);
  assert.equal(secondField.line, 2);
  assert.equal(secondField.column, 1);
  assert.equal(secondField.startByte, 6);
});

test('whole, byte-at-a-time, fixed, random, and two-way slices are identical', () => {
  assertAllChunkingsEquivalent(SAMPLE);
  for (const input of EDGE_CASES) assertAllChunkingsEquivalent(input);
});

test('keeps spaced comparison operators distinct from angle block closes', () => {
  const input = 'spaced-angle-comparison: <\n  ratio: cpu > 80\n>';
  const result = runWhole(input);
  assert.equal(result.error, null);
  const scalar = result.events.find((event) => event.type === 'scalar' && event.raw.includes('cpu'));
  assert.ok(scalar);
  assert.equal(scalar.type, 'scalar');
  if (scalar.type === 'scalar') assert.equal(scalar.raw, 'cpu > 80');
  assert.equal(result.events.filter((event) => event.type === 'block-close').length, 1);
  assert.deepEqual(
    result.events.filter((event) => event.type === 'block-close').map((event) => event.block),
    ['angle'],
  );
});

test('chunk boundaries inside concat whitespace, escapes, and angle blocks do not change events', () => {
  const adjacentWhitespace = 'a: "one" \n "two"';
  const surrogateBetweenEscapes = String.raw`a: "\uD83D\uDE00"`;
  const splitPoints: Array<{ input: string; cut: number }> = [
    { input: adjacentWhitespace, cut: 'a: "one" '.length },
    { input: surrogateBetweenEscapes, cut: String.raw`a: "\uD83D`.length },
    { input: 'a: <\n  b: 1\n>', cut: 6 },
    { input: 'a: <\n  b: 1\n>', cut: 'a: <\n  b: 1\n'.length - 1 },
  ];

  for (const { input, cut } of splitPoints) {
    const whole = runWhole(input);
    const split = runChunks(input, [encoder.encode(input).slice(0, cut), encoder.encode(input).slice(cut)]);
    assertSameRun(split, whole);
    assertSameRun(runChunks(input, singleByteChunks(encoder.encode(input))), whole);
  }
});

test('reports identical errors and locations under every chunking strategy', () => {
  for (const testCase of INVALID_CASES) {
    const bytes = toBytes(testCase.input);
    const whole = runWhole(bytes);
    assert.ok(whole.error, `${testCase.name} should fail`);

    const byteByByte = runChunks(bytes, singleByteChunks(bytes));
    assertSameRun(byteByByte, whole);

    for (const seed of [11, 29, 47]) {
      const chunked = runChunks(bytes, randomChunks(bytes, seed, 9));
      assertSameRun(chunked, whole);
    }
  }
});

test('enforces 64 nested blocks and 64 KiB string staging boundaries', () => {
  const depth64 = `${'{'.repeat(MAX_BLOCK_DEPTH)}k: 1${'}'.repeat(MAX_BLOCK_DEPTH)}`;
  const depthResult = runWhole(depth64);
  assert.equal(depthResult.error, null);
  assert.equal(depthResult.events.filter((event) => event.type === 'block-open').length, MAX_BLOCK_DEPTH);
  assert.equal(depthResult.events.filter((event) => event.type === 'block-close').length, MAX_BLOCK_DEPTH);

  const depth65 = `${'{'.repeat(MAX_BLOCK_DEPTH + 1)}`;
  const tooDeep = runWhole(depth65);
  assert.equal(tooDeep.error?.code, 'MAX_DEPTH_EXCEEDED');
  assert.equal(tooDeep.error?.byteOffset, MAX_BLOCK_DEPTH);
  assert.equal(tooDeep.events.filter((event) => event.type === 'block-open').length, MAX_BLOCK_DEPTH);

  const exactString = 'a: "' + 'x'.repeat(65536) + '"';
  const exactResult = runWhole(exactString);
  assert.equal(exactResult.error, null);
  const exactValue = exactResult.events.find((event) => event.type === 'string');
  assert.ok(exactValue?.type === 'string');
  assert.equal(exactValue.value.length, 65536);

  const tooLongString = 'a: "' + 'x'.repeat(65537) + '"';
  const longResult = runWhole(tooLongString);
  assert.equal(longResult.error?.code, 'STRING_TOO_LARGE');
  assert.equal(longResult.error?.byteOffset, 4 + 65536);
});

test('supports callback, typed event aliases, parseConfig, and async streams', async () => {
  const input = 'a: "x"\n';
  const collected: ParserEvent[] = [];
  const typedFields: ParserEvent[] = [];
  const parser = new StreamingConfigParser((event) => collected.push(event));
  const unsubscribe = parser.on('field_start', (event) => typedFields.push(event));
  parser.push(encoder.encode(input));
  parser.end();
  unsubscribe();
  assert.equal(collected.length, 2);
  assert.equal(typedFields.length, 1);
  assert.equal(typedFields[0]?.type, 'field-start');

  const parsed = parseConfig(input);
  assert.equal(parsed.events.length, 2);
  assert.equal(parsed.parser.eventCount, 2);

  const asyncEvents: ParserEvent[] = [];
  const stream = parseEventStream([encoder.encode(input)]);
  for await (const event of stream) asyncEvents.push(event);
  assert.deepEqual(asyncEvents, parsed.events);
});

test('concatenated push return batches equal the listener event stream', () => {
  const bytes = encoder.encode(SAMPLE);
  const parser = new StreamingConfigParser();
  const returned: ParserEvent[] = [];
  for (const chunk of singleByteChunks(bytes)) returned.push(...parser.push(chunk));
  returned.push(...parser.end());
  assert.deepEqual(returned, runWhole(SAMPLE).events);
});

test('emits comments only when explicitly enabled and keeps chunk equivalence', () => {
  const input = '# header\nkey: value # tail\n';
  const withoutComments = runWhole(input);
  assert.equal(withoutComments.events.some((event) => event.type === 'comment'), false);

  const withComments = runWhole(input, { emitComments: true });
  assert.equal(withComments.error, null);
  assert.equal(withComments.events.filter((event) => event.type === 'comment').length, 2);
  assertAllChunkingsEquivalent(input, { emitComments: true }, [3, 9]);
});

test('accepts offset-backed Uint8Array views and common feed aliases', () => {
  const source = encoder.encode('a: "x"\n');
  const backing = new Uint8Array(source.length + 8);
  backing.set(source, 4);
  const view = backing.subarray(4, 4 + source.length);
  const parser = createStreamingParser();
  const events = [
    ...parser.write(view.subarray(0, 4)),
    ...parser.feed(view.subarray(4)),
    ...parser.end(),
  ];
  assert.equal(events.length, 2);
  assert.equal(events[1]?.type, 'string');
  assert.deepEqual(events[1]?.byteRange, [3, 6]);
});
