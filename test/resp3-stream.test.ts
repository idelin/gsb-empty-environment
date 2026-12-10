import { test } from 'node:test';
import assert from 'node:assert/strict';
import { Resp3StreamParser, Resp3ParseError, CR, LF } from '../src/resp3-stream.ts';
import type {
  Resp3ErrorCode,
  Resp3Event,
  Resp3MessageEvent,
  Resp3StreamChunkEvent,
  Resp3Value,
} from '../src/resp3-stream.ts';

const encoder = new TextEncoder();
const encode = (text: string): Uint8Array => encoder.encode(text);
const CRLF = encode('\r\n');
const MEGABYTE = 1024 * 1024;

function concat(parts: readonly Uint8Array[]): Uint8Array {
  const totalLength = parts.reduce((total, part) => total + part.length, 0);
  const output = new Uint8Array(totalLength);
  let offset = 0;
  for (const part of parts) {
    output.set(part, offset);
    offset += part.length;
  }
  return output;
}

function frame(text: string): Uint8Array {
  return encode(`${text}\r\n`);
}

function simpleFrame(text: string): Uint8Array {
  return frame(`+${text}`);
}

function errorFrame(message: string): Uint8Array {
  return frame(`-${message}`);
}

function integerFrame(value: bigint | number): Uint8Array {
  return frame(`:${value.toString()}`);
}

function booleanFrame(value: boolean): Uint8Array {
  return frame(`#${value ? 't' : 'f'}`);
}

function bulkFrame(value: string | Uint8Array): Uint8Array {
  const data = typeof value === 'string' ? encode(value) : value;
  return concat([encode(`$${data.length}\r\n`), data, CRLF]);
}

function verbatimFrame(encoding: string, text: string): Uint8Array {
  const payload = encode(`${encoding}:${text}`);
  return concat([encode(`=${payload.length}\r\n`), payload, CRLF]);
}

function aggregateFrame(
  marker: string,
  items: readonly Uint8Array[],
  count: number = items.length,
): Uint8Array {
  return concat([encode(`${marker}${count}\r\n`), ...items]);
}

function arrayFrame(items: readonly Uint8Array[]): Uint8Array {
  return aggregateFrame('*', items);
}

function setFrame(items: readonly Uint8Array[]): Uint8Array {
  return aggregateFrame('~', items);
}

function pushFrame(items: readonly Uint8Array[]): Uint8Array {
  return aggregateFrame('>', items);
}

function mapFrame(pairs: readonly (readonly [Uint8Array, Uint8Array])[]): Uint8Array {
  const items = pairs.flatMap(([key, value]) => [key, value]);
  return aggregateFrame(
    '%',
    items,
    pairs.length,
  );
}

function attributeFrame(pairs: readonly (readonly [Uint8Array, Uint8Array])[]): Uint8Array {
  const items = pairs.flatMap(([key, value]) => [key, value]);
  return aggregateFrame(
    '|',
    items,
    pairs.length,
  );
}

function streamFrame(chunks: readonly (string | Uint8Array)[]): Uint8Array {
  const parts: Uint8Array[] = [encode('$?\r\n')];
  for (const chunk of chunks) {
    const data = typeof chunk === 'string' ? encode(chunk) : chunk;
    parts.push(encode(`;${data.length}\r\n`), data, CRLF);
  }
  parts.push(encode(';0\r\n'));
  return concat(parts);
}

type ChunkStrategy = 'whole' | 'byte' | 'random';

interface CollectedEvents {
  readonly events: Resp3Event[];
  readonly parser: Resp3StreamParser;
}

function collect(
  wire: Uint8Array,
  strategy: ChunkStrategy,
  seed = 1,
  options?: ConstructorParameters<typeof Resp3StreamParser>[0],
): CollectedEvents {
  const parser = new Resp3StreamParser(options);
  const events: Resp3Event[] = [];

  if (strategy === 'whole') {
    events.push(...parser.push(wire));
  } else if (strategy === 'byte') {
    for (let index = 0; index < wire.length; index += 1) {
      events.push(...parser.push(wire.subarray(index, index + 1)));
    }
  } else {
    let randomState = seed >>> 0;
    const random = (): number => {
      randomState = (randomState * 1664525 + 1013904223) >>> 0;
      return randomState / 4294967296;
    };
    let position = 0;
    while (position < wire.length) {
      const size = 1 + Math.floor(random() * 29);
      const end = Math.min(wire.length, position + size);
      events.push(...parser.push(wire.subarray(position, end)));
      position = end;
    }
  }

  parser.end();
  return { events, parser };
}

function parseMessage(
  wire: Uint8Array,
  options?: ConstructorParameters<typeof Resp3StreamParser>[0],
) {
  const { events } = collect(wire, 'whole', 1, options);
  return requireEvent(events, 'message').message;
}

function asValue<TType extends Resp3Value['type']>(
  value: Resp3Value,
  type: TType,
): Extract<Resp3Value, { type: TType }> {
  assert.equal(value.type, type);
  return value as Extract<Resp3Value, { type: TType }>;
}

function requireEvent<TType extends Resp3Event['type']>(
  events: readonly Resp3Event[],
  type: TType,
): Extract<Resp3Event, { type: TType }> {
  const event = events.find((candidate) => candidate.type === type);
  if (event?.type !== type) {
    throw new Error(`Expected a ${type} event`);
  }
  return event as Extract<Resp3Event, { type: TType }>;
}

function failureFor(
  wire: Uint8Array,
  strategy: ChunkStrategy,
  options?: ConstructorParameters<typeof Resp3StreamParser>[0],
): Resp3ParseError {
  const parser = new Resp3StreamParser(options);
  try {
    if (strategy === 'whole') {
      parser.push(wire);
    } else {
      for (let index = 0; index < wire.length; index += 1) {
        parser.push(wire.subarray(index, index + 1));
      }
    }
    parser.end();
  } catch (error) {
    if (!(error instanceof Resp3ParseError)) {
      throw new Error(`expected Resp3ParseError, got ${String(error)}`);
    }
    return error;
  }
  assert.fail('expected parser to reject invalid wire bytes');
}

interface MalformedCase {
  readonly name: string;
  readonly wire: Uint8Array;
  readonly code: Resp3ErrorCode;
  readonly offset?: number;
  readonly maxDepth?: number;
}

test('decodes all RESP3 scalar types and binary-safe strings', () => {
  let message = parseMessage(simpleFrame('PONG'));
  let root = asValue(message.root, 'simple-string');
  assert.deepEqual(root.data, encode('PONG'));
  assert.equal(root.text, 'PONG');

  message = parseMessage(errorFrame('ERR unknown command'));
  root = asValue(message.root, 'error');
  assert.equal(root.text, 'ERR unknown command');

  message = parseMessage(integerFrame(42));
  assert.equal(asValue(message.root, 'integer').value, 42n);
  message = parseMessage(integerFrame(-7));
  assert.equal(asValue(message.root, 'integer').value, -7n);
  message = parseMessage(integerFrame(9223372036854775807n));
  assert.equal(asValue(message.root, 'integer').value, 9223372036854775807n);
  message = parseMessage(integerFrame(-9223372036854775808n));
  assert.equal(asValue(message.root, 'integer').value, -9223372036854775808n);

  message = parseMessage(frame('_'));
  const nullValue = asValue(message.root, 'null');
  assert.equal(nullValue.form, 'null-marker');

  message = parseMessage(frame(',3.14'));
  let doubleValue = asValue(message.root, 'double');
  assert.equal(doubleValue.value, 3.14);
  assert.equal(doubleValue.raw, '3.14');
  message = parseMessage(frame(',-1.5e3'));
  doubleValue = asValue(message.root, 'double');
  assert.equal(doubleValue.value, -1500);
  message = parseMessage(frame(',nan'));
  doubleValue = asValue(message.root, 'double');
  assert(Number.isNaN(doubleValue.value));
  assert.equal(doubleValue.raw, 'nan');

  message = parseMessage(booleanFrame(true));
  assert.equal(asValue(message.root, 'boolean').value, true);
  message = parseMessage(booleanFrame(false));
  assert.equal(asValue(message.root, 'boolean').value, false);

  const bigNumber = '123456789012345678901234567890';
  message = parseMessage(frame(`(${bigNumber}`));
  assert.equal(asValue(message.root, 'big-number').value, BigInt(bigNumber));

  const binaryData = new Uint8Array([0x00, 0x01, 0x02, CR, LF, 0xff]);
  message = parseMessage(bulkFrame(binaryData));
  const bulk = asValue(message.root, 'bulk-string');
  assert.deepEqual(bulk.data, binaryData);

  message = parseMessage(frame('$-1'));
  assert.equal(asValue(message.root, 'null').form, 'length-minus-one');

  message = parseMessage(verbatimFrame('txt', 'hello world'));
  const verbatim = asValue(message.root, 'verbatim-string');
  assert.equal(verbatim.encoding, 'txt');
  assert.deepEqual(verbatim.data, encode('hello world'));
  assert.equal(verbatim.text, 'hello world');
});

test('decodes arrays, maps, sets, pushes, and attached attributes', () => {
  const arrayWire = arrayFrame([integerFrame(1), simpleFrame('two')]);
  let message = parseMessage(arrayWire);
  let array = asValue(message.root, 'array');
  assert.equal(array.values.length, 2);
  assert.equal(asValue(array.values[0] as Resp3Value, 'integer').value, 1n);
  assert.equal(asValue(array.values[1] as Resp3Value, 'simple-string').text, 'two');

  message = parseMessage(frame('*-1'));
  assert.equal(asValue(message.root, 'null').form, 'count-minus-one');
  message = parseMessage(frame('%-1'));
  assert.equal(asValue(message.root, 'null').form, 'count-minus-one');
  message = parseMessage(frame('~-1'));
  assert.equal(asValue(message.root, 'null').form, 'count-minus-one');
  message = parseMessage(frame('>-1'));
  assert.equal(asValue(message.root, 'null').form, 'count-minus-one');

  assert.equal(asValue(parseMessage(arrayFrame([])).root, 'array').values.length, 0);
  assert.equal(asValue(parseMessage(mapFrame([])).root, 'map').entries.length, 0);
  assert.equal(asValue(parseMessage(setFrame([])).root, 'set').values.length, 0);
  assert.equal(asValue(parseMessage(pushFrame([])).root, 'push').values.length, 0);

  const nestedAttributeMessage = parseMessage(arrayFrame([attributeFrame([])]));
  const nestedArray = asValue(nestedAttributeMessage.root, 'array');
  assert.equal(asValue(nestedArray.values[0] as Resp3Value, 'attribute').entries.length, 0);

  const mapWire = mapFrame([
    [simpleFrame('name'), simpleFrame('Ada')],
    [simpleFrame('age'), integerFrame(36)],
  ]);
  message = parseMessage(mapWire);
  const map = asValue(message.root, 'map');
  assert.equal(map.entries.length, 2);
  assert.equal(asValue(map.entries[0]?.[0] as Resp3Value, 'simple-string').text, 'name');
  assert.equal(asValue(map.entries[0]?.[1] as Resp3Value, 'simple-string').text, 'Ada');
  assert.equal(asValue(map.entries[1]?.[1] as Resp3Value, 'integer').value, 36n);

  const setWire = setFrame([simpleFrame('a'), simpleFrame('b')]);
  message = parseMessage(setWire);
  const set = asValue(message.root, 'set');
  assert.equal(set.values.length, 2);

  const pushWire = pushFrame([simpleFrame('push'), integerFrame(9)]);
  message = parseMessage(pushWire);
  const push = asValue(message.root, 'push');
  assert.equal(push.values.length, 2);

  const attributedMapWire = concat([
    attributeFrame([
      [simpleFrame('trace'), integerFrame(7)],
      [simpleFrame('user'), bulkFrame('Ada!')],
    ]),
    mapFrame([[simpleFrame('id'), integerFrame(42)]]),
  ]);
  const event = requireEvent(collect(attributedMapWire, 'whole').events, 'message');
  assert.equal(event.attributeStartOffset, 0);
  assert.equal(event.attributeEndOffset, attributeFrame([
    [simpleFrame('trace'), integerFrame(7)],
    [simpleFrame('user'), bulkFrame('Ada!')],
  ]).length);
  assert.equal(event.startOffset, event.attributeEndOffset);
  assert.equal(event.message.attributes?.type, 'attribute');
  assert.equal(event.message.attributes?.entries.length, 2);
  assert.equal(event.message.root.type, 'map');
});

test('emits deterministic stream chunks and exact offsets', () => {
  const wire = streamFrame(['Hello', ' World', '!']);
  const { events, parser } = collect(wire, 'whole');

  const start = requireEvent(events, 'stream-start');
  assert.deepEqual({ startOffset: start.startOffset, endOffset: start.endOffset }, {
    startOffset: 0,
    endOffset: 4,
  });

  const chunks = events.filter(
    (event): event is Resp3StreamChunkEvent => event.type === 'stream-chunk',
  );
  assert.equal(chunks.length, 3);
  assert.deepEqual(Array.from(chunks[0]?.data ?? []), Array.from(encode('Hello')));
  assert.deepEqual(Array.from(chunks[1]?.data ?? []), Array.from(encode(' World')));
  assert.deepEqual(Array.from(chunks[2]?.data ?? []), Array.from(encode('!')));
  assert.deepEqual(
    chunks.map((chunk) => [chunk.index, chunk.startOffset, chunk.dataOffset, chunk.endOffset]),
    [
      [0, 4, 8, 15],
      [1, 15, 19, 27],
      [2, 27, 31, 34],
    ],
  );

  const end = requireEvent(events, 'stream-end');
  assert.deepEqual(
    { startOffset: end.startOffset, endOffset: end.endOffset, chunkCount: end.chunkCount, byteLength: end.byteLength },
    { startOffset: 34, endOffset: 38, chunkCount: 3, byteLength: 12 },
  );

  const messageEvent = requireEvent(events, 'message');
  const streamValue = asValue(messageEvent.message.root, 'streaming-string');
  assert.equal(streamValue.chunkCount, 3);
  assert.equal(streamValue.byteLength, 12);
  assert.equal(messageEvent.startOffset, 0);
  assert.equal(messageEvent.endOffset, 38);
  assert.equal(parser.consumedOffset, wire.length);
});

test('whole, byte-by-byte, and random chunking produce identical events and offsets', () => {
  const wire = concat([
    pushFrame([simpleFrame('push'), integerFrame(1)]),
    attributeFrame([
      [simpleFrame('trace'), integerFrame(7)],
      [simpleFrame('user'), bulkFrame('Ada!')],
    ]),
    mapFrame([[simpleFrame('id'), integerFrame(42)]]),
    attributeFrame([[simpleFrame('mode'), booleanFrame(true)]]),
    streamFrame(['Hell', 'o Wor', 'ld']),
    bulkFrame(encode('a\r\nb\r\n')),
    arrayFrame([mapFrame([[simpleFrame('nested'), integerFrame(2)]])]),
  ]);

  const whole = collect(wire, 'whole');
  const byteByByte = collect(wire, 'byte');
  assert.equal(byteByByte.parser.consumedOffset, wire.length);
  assert.deepStrictEqual(byteByByte.events, whole.events);

  for (const seed of [1, 2, 3, 42, 999]) {
    const random = collect(wire, 'random', seed);
    assert.equal(random.parser.consumedOffset, wire.length);
    assert.deepStrictEqual(random.events, whole.events, `random seed ${seed} differs`);
  }
});

test('reports the first invalid byte with stable offsets across chunking', () => {
  const cases: MalformedCase[] = [
    { name: 'invalid marker', wire: encode('?\r\n'), code: 'invalid-marker' as const, offset: 0 },
    { name: 'invalid length digit', wire: encode('$x\r\n'), code: 'invalid-length-prefix' as const, offset: 1 },
    {
      name: 'overflowing length',
      wire: encode('$999999999999999999999999\r\n'),
      code: 'invalid-length-prefix' as const,
    },
    {
      name: 'length beyond runtime allocation',
      wire: encode('$9007199254740991\r\n'),
      code: 'invalid-length-prefix' as const,
      offset: 1,
    },
    { name: 'CR without LF', wire: encode('+ok\rX'), code: 'missing-crlf' as const, offset: 4 },
    {
      name: 'bare LF inside header',
      wire: encode('+ok\nX\r\n'),
      code: 'missing-crlf' as const,
      offset: 3,
    },
    { name: 'truncated header', wire: encode('+ok'), code: 'missing-crlf' as const, offset: 3 },
    { name: 'bad payload CR', wire: encode('$3\r\nabcX'), code: 'invalid-crlf' as const, offset: 7 },
    { name: 'bad payload LF', wire: encode('$3\r\nabc\rX'), code: 'invalid-crlf' as const, offset: 8 },
    {
      name: 'invalid stream length',
      wire: encode('$?\r\n;x\r\n'),
      code: 'invalid-stream-chunk' as const,
      offset: 5,
    },
    {
      name: 'invalid stream CRLF',
      wire: encode('$?\r\n;2\r\nab\rX'),
      code: 'invalid-stream-chunk' as const,
      offset: 11,
    },
    {
      name: 'depth limit',
      wire: encode('*1\r\n*1\r\n*1\r\n+ok\r\n+ok\r\n+ok\r\n'),
      code: 'depth-exceeded' as const,
      offset: 8,
      maxDepth: 2,
    },
  ];

  for (const testCase of cases) {
    const options = testCase.maxDepth === undefined ? undefined : { maxDepth: testCase.maxDepth };
    const wholeError = failureFor(testCase.wire, 'whole', options);
    assert.equal(wholeError.code, testCase.code, testCase.name);
    if (testCase.offset !== undefined) {
      assert.equal(wholeError.offset, testCase.offset, `${testCase.name} whole offset`);
    }

    const byteError = failureFor(testCase.wire, 'byte', options);
    assert.equal(byteError.code, wholeError.code, `${testCase.name} byte code`);
    assert.equal(byteError.offset, wholeError.offset, `${testCase.name} byte offset`);
  }
});

test('stops after a parse error and does not recover on later chunks', () => {
  const parser = new Resp3StreamParser();
  assert.throws(() => parser.push(encode('?\r\n')), Resp3ParseError);
  assert.throws(() => parser.push(simpleFrame('later')), Resp3ParseError);
});

test('validates length prefixes at the first violating byte and keeps split minus-one valid', () => {
  const badBulkLength = new Resp3StreamParser();
  assert.throws(
    () => badBulkLength.push(encode('$x')),
    (error: unknown) =>
      error instanceof Resp3ParseError &&
      error.code === 'invalid-length-prefix' &&
      error.offset === 1,
  );

  const badCount = new Resp3StreamParser();
  assert.throws(
    () => badCount.push(encode('*x')),
    (error: unknown) =>
      error instanceof Resp3ParseError &&
      error.code === 'invalid-length-prefix' &&
      error.offset === 1,
  );

  const badStreamLength = new Resp3StreamParser();
  assert.throws(
    () => badStreamLength.push(concat([encode('$?\r\n'), encode(';x')])),
    (error: unknown) =>
      error instanceof Resp3ParseError &&
      error.code === 'invalid-stream-chunk' &&
      error.offset === 5,
  );

  const minusOneWire = encode('$-1\r\n');
  const parser = new Resp3StreamParser();
  const events: Resp3Event[] = [];
  for (let index = 0; index < minusOneWire.length; index += 1) {
    events.push(...parser.push(minusOneWire.subarray(index, index + 1)));
  }
  parser.end();
  const message = requireEvent(events, 'message');
  assert.equal(asValue(message.message.root, 'null').form, 'length-minus-one');
});

test('streams 100 MiB in bounded per-chunk buffers', () => {
  const parser = new Resp3StreamParser();
  const startEvents = parser.push(encode('$?\r\n'));
  const startEvent = requireEvent(startEvents, 'stream-start');
  assert.equal(startEvent.streamId, 1);

  let totalBytes = 0;
  let chunkCount = 0;
  for (let chunkIndex = 0; chunkIndex < 100; chunkIndex += 1) {
    const payload = new Uint8Array(MEGABYTE).fill(0x7a);
    const wireChunk = concat([encode(`;${MEGABYTE}\r\n`), payload, CRLF]);
    const events = parser.push(wireChunk);
    const chunkEvent = events.find(
      (event): event is Resp3StreamChunkEvent => event.type === 'stream-chunk',
    );
    if (chunkEvent === undefined) {
      throw new Error(`Missing stream chunk event at chunk ${chunkIndex}`);
    }
    assert.equal(chunkEvent.index, chunkIndex);
    assert.equal(chunkEvent.data.length, MEGABYTE);
    assert.equal(chunkEvent.data[0], 0x7a);
    assert.equal(chunkEvent.data[MEGABYTE - 1], 0x7a);
    totalBytes += chunkEvent.data.length;
    chunkCount += 1;
  }

  const finalEvents = parser.push(encode(';0\r\n'));
  const endEvent = requireEvent(finalEvents, 'stream-end');
  assert.equal(endEvent.chunkCount, chunkCount);
  assert.equal(endEvent.byteLength, totalBytes);
  assert.equal(totalBytes, 100 * MEGABYTE);
  assert.equal(finalEvents.filter((event) => event.type === 'message').length, 1);
  parser.end();
  const initialHeaderLength = encode('$?\r\n').length;
  const chunkHeaderLength = encode(`;${MEGABYTE}\r\n`).length;
  const terminatorLength = encode(';0\r\n').length;
  const expectedOffset =
    initialHeaderLength +
    100 * (chunkHeaderLength + MEGABYTE + CRLF.length) +
    terminatorLength;
  assert.equal(parser.consumedOffset, expectedOffset);
});
