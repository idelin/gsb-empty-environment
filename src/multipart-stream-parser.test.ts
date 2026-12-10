import assert from 'node:assert/strict';
import { describe, it } from 'node:test';
import {
  MultipartParseError,
  MultipartStreamParser,
  NestedMultipartStreamParser,
  parseNestedMultipartBytes,
  parseMultipartBytes,
  parseMultipartStream,
} from './index.ts';
import type { HeaderField, MultipartEvent } from './index.ts';
import { buildNestedFixture } from './fixtures.ts';

const encoder = new TextEncoder();

function bytesOf(value: string | Uint8Array): Uint8Array {
  return typeof value === 'string' ? encoder.encode(value) : value;
}

function concatBytes(parts: readonly Uint8Array[]): Uint8Array {
  const length = parts.reduce((total, part) => total + part.length, 0);
  const output = new Uint8Array(length);
  let offset = 0;
  for (const part of parts) {
    output.set(part, offset);
    offset += part.length;
  }
  return output;
}

function indexOfBytes(haystack: Uint8Array, needle: Uint8Array): number {
  for (let index = 0; index <= haystack.length - needle.length; index += 1) {
    let matches = true;
    for (let offset = 0; offset < needle.length; offset += 1) {
      if (haystack[index + offset] !== needle[offset]) {
        matches = false;
        break;
      }
    }
    if (matches) return index;
  }
  return -1;
}

function splitFixed(data: Uint8Array, size: number): Uint8Array[] {
  const chunks: Uint8Array[] = [];
  for (let offset = 0; offset < data.length; offset += size) {
    chunks.push(data.subarray(offset, Math.min(data.length, offset + size)));
  }
  return chunks;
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

function splitRandom(
  data: Uint8Array,
  seed: number,
  maximumSize = 64,
): Uint8Array[] {
  const random = seededRandom(seed);
  const chunks: Uint8Array[] = [];
  let offset = 0;
  while (offset < data.length) {
    const size = 1 + Math.floor(random() * maximumSize);
    const end = Math.min(data.length, offset + size);
    chunks.push(data.subarray(offset, end));
    offset = end;
  }
  return chunks;
}

interface CollectedPart {
  readonly partIndex: number;
  readonly headers: readonly HeaderField[];
  readonly body: Uint8Array;
  readonly bodyOffset: number;
}

interface CollectedStream {
  readonly preamble: Uint8Array;
  readonly epilogue: Uint8Array;
  readonly parts: CollectedPart[];
  readonly events: readonly MultipartEvent[];
}

function collectEvents(events: readonly MultipartEvent[]): CollectedStream {
  const preambleParts: Uint8Array[] = [];
  const epilogueParts: Uint8Array[] = [];
  const bodyParts = new Map<number, Uint8Array[]>();
  const headersByPart = new Map<number, readonly HeaderField[]>();
  const bodyOffsets = new Map<number, number>();
  const order: number[] = [];

  for (const event of events) {
    if (event.kind === 'preamble') preambleParts.push(event.data);
    if (event.kind === 'epilogue') epilogueParts.push(event.data);
    if (event.kind === 'headers') {
      headersByPart.set(event.partIndex, event.headers);
      bodyOffsets.set(event.partIndex, event.bodyOffset);
      order.push(event.partIndex);
      bodyParts.set(event.partIndex, []);
    }
    if (event.kind === 'data') {
      bodyParts.get(event.partIndex)?.push(event.data);
    }
  }

  return {
    preamble: concatBytes(preambleParts),
    epilogue: concatBytes(epilogueParts),
    events,
    parts: order.map((partIndex) => ({
      partIndex,
      headers: headersByPart.get(partIndex) ?? [],
      body: concatBytes(bodyParts.get(partIndex) ?? []),
      bodyOffset: bodyOffsets.get(partIndex) ?? 0,
    })),
  };
}

function feedSingle(
  boundary: string,
  data: Uint8Array,
  chunks: readonly Uint8Array[],
  options: { maxHeaderBytes?: number } = {},
): { events: MultipartEvent[]; parser: MultipartStreamParser } {
  const parser = new MultipartStreamParser({ boundary, ...options });
  const events: MultipartEvent[] = [];
  for (const chunk of chunks) events.push(...parser.push(chunk));
  events.push(...parser.end());
  return { events, parser };
}

function assertDataOffsets(events: readonly MultipartEvent[]): void {
  const headerEvents = events.filter((event) => event.kind === 'headers');
  for (const header of headerEvents) {
    let cursor = header.bodyOffset;
    for (const event of events) {
      if (event.kind !== 'data' || event.partIndex !== header.partIndex) continue;
      assert.equal(event.offset, cursor);
      cursor += event.data.length;
    }
  }
}

function buildBasicFixture(): {
  readonly raw: Uint8Array;
  readonly firstBody: Uint8Array;
  readonly secondBody: Uint8Array;
  readonly epilogue: Uint8Array;
} {
  const boundary = 'test-boundary-123';
  const raw = concatBytes([
    bytesOf(`--${boundary}\r\n`),
    bytesOf('Content-Type: text/plain; charset="utf-8"\r\n'),
    bytesOf('X-Folded: hello\r\n'),
    bytesOf(' world\r\n'),
    bytesOf('\r\n'),
    bytesOf('body-one-'),
    bytesOf(`\r\n--${boundary}\r\n`),
    bytesOf('Content-Type: application/json\r\n'),
    bytesOf('\r\n'),
    bytesOf('{"value":42}'),
    bytesOf(`\r\n--${boundary}--\r\n`),
    bytesOf('epilogue-bytes'),
  ]);

  return {
    raw,
    firstBody: bytesOf('body-one-'),
    secondBody: bytesOf('{"value":42}'),
    epilogue: bytesOf('epilogue-bytes'),
  };
}

describe('single-layer streaming parser', () => {
  it('parses CRLF multipart with folded headers and exact offsets', () => {
    const fixture = buildBasicFixture();
    const events = parseMultipartBytes(fixture.raw, {
      boundary: 'test-boundary-123',
    });
    const collected = collectEvents(events);

    assert.equal(collected.preamble.length, 0);
    assert.deepEqual(collected.epilogue, fixture.epilogue);
    assert.equal(collected.parts.length, 2);
    assert.deepEqual(collected.parts[0].body, fixture.firstBody);
    assert.deepEqual(collected.parts[1].body, fixture.secondBody);
    assertDataOffsets(events);

    const folded = collected.parts[0].headers.find(
      (header) => header.name === 'X-Folded',
    );
    assert.ok(folded);
    assert.equal(folded?.value, 'hello world');
    assert.equal(folded?.folded, true);
    assert.equal(
      collected.parts[0].headers[0].name,
      'Content-Type',
    );
    assert.equal(
      collected.parts[0].headers[0].value,
      'text/plain; charset="utf-8"',
    );
    assert.equal(
      collected.parts[1].headers[0].value,
      'application/json',
    );

    const contentOffset = indexOfBytes(
      fixture.raw,
      bytesOf('Content-Type'),
    );
    assert.equal(collected.parts[0].headers[0].startOffset, contentOffset);
  });

  it('matches byte-exact reference for every fixed and random chunking strategy', () => {
    const fixture = buildBasicFixture();
    const strategies: Array<[string, Uint8Array[]]> = [
      ['whole', [fixture.raw]],
      ['one-byte', splitFixed(fixture.raw, 1)],
      ['two-byte', splitFixed(fixture.raw, 2)],
      ['three-byte', splitFixed(fixture.raw, 3)],
      ['seven-byte', splitFixed(fixture.raw, 7)],
      ['64-byte', splitFixed(fixture.raw, 64)],
      ['random-1', splitRandom(fixture.raw, 1, 1)],
      ['random-7', splitRandom(fixture.raw, 7, 7)],
      ['random-13', splitRandom(fixture.raw, 13, 13)],
      ['random-256', splitRandom(fixture.raw, 256, 256)],
    ];

    for (const [name, chunks] of strategies) {
      const { events } = feedSingle('test-boundary-123', fixture.raw, chunks);
      const collected = collectEvents(events);
      assert.equal(collected.parts.length, 2, name);
      assert.deepEqual(collected.parts[0].body, fixture.firstBody, name);
      assert.deepEqual(collected.parts[1].body, fixture.secondBody, name);
      assert.deepEqual(collected.epilogue, fixture.epilogue, name);
      assertDataOffsets(events);
    }
  });

  it('accepts LF line endings, transport whitespace, tabs, and CR variants', () => {
    const boundary = 'line-variants';
    const raw = concatBytes([
      bytesOf(`--${boundary} \t\r\n`),
      bytesOf('Content-Type: text/plain\r\n'),
      bytesOf('X-Tab-Fold: a\r\n'),
      bytesOf('\tb\r\n'),
      bytesOf('\r\n'),
      bytesOf('lf-body\n'),
      bytesOf(`\n--${boundary}\t\n`),
      bytesOf('X-Only: y\n'),
      bytesOf('\n'),
      bytesOf('cr-body'),
      bytesOf(`\r--${boundary}--  \r`),
      bytesOf('after-close'),
    ]);

    const events = parseMultipartBytes(raw, { boundary });
    const collected = collectEvents(events);

    assert.equal(collected.parts.length, 2);
    assert.deepEqual(collected.parts[0].body, bytesOf('lf-body\n'));
    assert.deepEqual(collected.parts[1].body, bytesOf('cr-body'));
    assert.deepEqual(collected.epilogue, bytesOf('after-close'));
    const tabFold = collected.parts[0].headers.find(
      (header) => header.name === 'X-Tab-Fold',
    );
    assert.equal(tabFold?.value, 'a\tb');
    assertDataOffsets(events);
  });

  it('does not mistake boundary prefix decoys for delimiters', () => {
    const boundary = 'abc';
    const decoyBody = concatBytes([
      bytesOf('body-start --abc without line break\n'),
      bytesOf('\n--abcX longer-boundary\n'),
      bytesOf('\r\n--abc-extra\r\n'),
      bytesOf('\r\n--abc --not-eol\r\n'),
      bytesOf('\r\n--abc\t--junk\r\n'),
      bytesOf('\r\n--abc--prefix\r\n'),
      bytesOf('binary-\x00\x01\x02--abc-\xff\xfe'),
      splitRandom(new Uint8Array(2048), 99, 37),
    ]);

    const raw = concatBytes([
      bytesOf(`--${boundary}\r\n`),
      bytesOf('Content-Type: application/octet-stream\r\n'),
      bytesOf('\r\n'),
      decoyBody,
      bytesOf(`\r\n--${boundary}--\r\n`),
    ]);

    for (let chunkSize = 1; chunkSize <= 48; chunkSize += 1) {
      const chunks = splitFixed(raw, chunkSize);
      const { events } = feedSingle(boundary, raw, chunks);
      const collected = collectEvents(events);
      assert.equal(collected.parts.length, 1, `chunk size ${chunkSize}`);
      assert.deepEqual(
        collected.parts[0].body,
        decoyBody,
        `chunk size ${chunkSize}`,
      );
      assertDataOffsets(events);
    }

    for (const seed of [1, 2, 3, 4, 5, 42, 100]) {
      const chunks = splitRandom(raw, seed, 128);
      const { events } = feedSingle(boundary, raw, chunks);
      const collected = collectEvents(events);
      assert.equal(collected.parts.length, 1, `seed ${seed}`);
      assert.deepEqual(collected.parts[0].body, decoyBody, `seed ${seed}`);
    }
  });

  it('keeps retained boundary lookahead bounded for long binary payloads', () => {
    const boundary = 'bounded-boundary-24-byte';
    assert.equal(boundary.length, 24);
    const payload = splitRandom(new Uint8Array(2 * 1024 * 1024), 777, 4096);
    const body = concatBytes(payload);
    const raw = concatBytes([
      bytesOf(`--${boundary}\r\n`),
      bytesOf('Content-Type: application/octet-stream\r\n\r\n'),
      body,
      bytesOf(`\r\n--${boundary}--\r\n`),
    ]);

    const parser = new MultipartStreamParser({ boundary });
    const events: MultipartEvent[] = [];
    const chunks = splitRandom(raw, 1234, 4096);
    for (const chunk of chunks) {
      events.push(...parser.push(chunk));
      assert.ok(
        parser.lookaheadBytes <= boundary.length * 2,
        `lookahead ${parser.lookaheadBytes} > ${boundary.length * 2}`,
      );
    }
    events.push(...parser.end());

    const collected = collectEvents(events);
    assert.deepEqual(collected.parts[0].body, body);
  });

  it('supports async iterable sources and synchronous event callbacks', async () => {
    const fixture = buildBasicFixture();
    const chunks = splitRandom(fixture.raw, 88, 37);
    const asyncSource = (async function* () {
      for (const chunk of chunks) yield chunk;
    })();

    const asyncEvents: MultipartEvent[] = [];
    for await (const event of parseMultipartStream(asyncSource, {
      boundary: 'test-boundary-123',
    })) {
      asyncEvents.push(event);
    }

    const collected = collectEvents(asyncEvents);
    assert.equal(collected.parts.length, 2);
    assert.deepEqual(collected.parts[0].body, fixture.firstBody);
    assert.deepEqual(collected.parts[1].body, fixture.secondBody);

    const callbackKinds: string[] = [];
    const callbackParser = new MultipartStreamParser({
      boundary: 'test-boundary-123',
      onEvent: (event) => callbackKinds.push(event.kind),
    });
    for (const chunk of chunks) callbackParser.push(chunk);
    callbackParser.end();
    assert.deepEqual(
      callbackKinds,
      asyncEvents.map((event) => event.kind),
    );
  });
});

describe('error offsets', () => {
  it('reports missing boundary at exact end offset', () => {
    const raw = bytesOf('preamble without any boundary');
    assert.throws(
      () => parseMultipartBytes(raw, { boundary: 'missing' }),
      (error: unknown) => {
        assert.ok(error instanceof MultipartParseError);
        assert.equal(error.code, 'BOUNDARY_NOT_FOUND');
        assert.equal(error.offset, raw.length);
        return true;
      },
    );
  });

  it('reports truncated body boundary at exact end offset', () => {
    const raw = bytesOf('--b\r\nContent-Type: text/plain\r\n\r\nbody');
    assert.throws(
      () => parseMultipartBytes(raw, { boundary: 'b' }),
      (error: unknown) => {
        assert.ok(error instanceof MultipartParseError);
        assert.equal(error.code, 'BOUNDARY_NOT_FOUND');
        assert.equal(error.offset, raw.length);
        return true;
      },
    );
  });

  it('reports illegal folding at the leading whitespace offset', () => {
    const raw = bytesOf('--b\r\n folded-line\r\n\r\nbody\r\n--b--\r\n');
    assert.throws(
      () => parseMultipartBytes(raw, { boundary: 'b' }),
      (error: unknown) => {
        assert.ok(error instanceof MultipartParseError);
        assert.equal(error.code, 'INVALID_HEADER_FOLD');
        assert.equal(error.offset, 5);
        return true;
      },
    );
  });

  it('reports missing header colon at the header line offset', () => {
    const raw = bytesOf('--b\r\nNot-A-Header\r\n\r\nbody\r\n--b--\r\n');
    assert.throws(
      () => parseMultipartBytes(raw, { boundary: 'b' }),
      (error: unknown) => {
        assert.ok(error instanceof MultipartParseError);
        assert.equal(error.code, 'INVALID_HEADER');
        assert.equal(error.offset, 5);
        return true;
      },
    );
  });

  it('preserves exact error offsets when fed one byte at a time', () => {
    const raw = bytesOf('--b\r\n folded\r\n\r\n');
    const parser = new MultipartStreamParser({ boundary: 'b' });
    let caught: MultipartParseError | null = null;
    try {
      for (const chunk of splitFixed(raw, 1)) parser.push(chunk);
      parser.end();
    } catch (error) {
      caught = error as MultipartParseError;
    }
    assert.ok(caught);
    assert.equal(caught?.code, 'INVALID_HEADER_FOLD');
    assert.equal(caught?.offset, 5);
  });
});

describe('nested recursive parsing', () => {
  it('unpacks three layers and reconstructs every path byte-for-byte', () => {
    const fixture = buildNestedFixture();
    const strategies: Uint8Array[][] = [
      [fixture.raw],
      splitFixed(fixture.raw, 1),
      splitFixed(fixture.raw, 17),
      splitRandom(fixture.raw, 2024, 257),
    ];

    for (const chunks of strategies) {
      const events = parseNestedMultipartChunksSafely(chunks);
      const dataByPath = new Map<string, Uint8Array[]>();
      const headerPaths: string[] = [];

      for (const event of events) {
        const path = event.path.join('/');
        if (event.kind === 'headers') headerPaths.push(path);
        if (event.kind === 'data') {
          const parts = dataByPath.get(path) ?? [];
          parts.push(event.data);
          dataByPath.set(path, parts);
        }
      }

      assert.deepEqual(
        concatBytes(dataByPath.get('0') ?? []),
        fixture.innerRaw,
      );
      assert.deepEqual(
        concatBytes(dataByPath.get('0/0') ?? []),
        fixture.deepRaw,
      );
      assert.deepEqual(
        concatBytes(dataByPath.get('0/0/0') ?? []),
        fixture.deepLeaf,
      );
      assert.deepEqual(
        concatBytes(dataByPath.get('0/0/1') ?? []),
        fixture.deepBinary,
      );
      assert.deepEqual(
        concatBytes(dataByPath.get('0/1') ?? []),
        fixture.innerLeaf,
      );
      assert.deepEqual(
        concatBytes(dataByPath.get('1') ?? []),
        fixture.outerLeaf,
      );
      assert.ok(headerPaths.includes('0/0/0'));
      assert.ok(headerPaths.includes('0/0/1'));
      assert.ok(headerPaths.includes('0/1'));
      assert.ok(headerPaths.includes('1'));
    }
  });

  it('throws a precise nesting limit offset', () => {
    const fixture = buildNestedFixture();
    assert.throws(
      () =>
        parseNestedMultipartBytes(fixture.raw, {
          boundary: 'outer',
          maxDepth: 1,
        }),
      (error: unknown) => {
        assert.ok(error instanceof MultipartParseError);
        assert.equal(error.code, 'NESTING_LIMIT_EXCEEDED');
        assert.equal(error.depth, 2);
        assert.equal(error.maxDepth, 1);
        const contentTypeOffset = indexOfBytes(
          fixture.raw,
          bytesOf('Content-Type: multipart/mixed; boundary=deep'),
        );
        assert.equal(error.offset, contentTypeOffset);
        return true;
      },
    );
  });
});

function parseNestedMultipartChunksSafely(chunks: readonly Uint8Array[]) {
  const parser = new NestedMultipartStreamParser({
    boundary: 'outer',
    maxDepth: 4,
  });
  const events = [];
  for (const chunk of chunks) events.push(...parser.push(chunk));
  events.push(...parser.end());
  return events;
}
