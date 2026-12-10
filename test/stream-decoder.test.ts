import test from "node:test";
import assert from "node:assert/strict";

import {
  DecoderClosedError,
  InvalidUTF8Error,
  MaxDepthError,
  MessagePackStreamDecoder,
  ReservedByteError,
  TruncatedError,
  decode,
  decodeMulti,
  decodeStream,
  decodeStreamAsync,
} from "../src/index.ts";

function bytes(...parts: Array<number | Uint8Array>): Uint8Array {
  let length = 0;
  for (const part of parts) {
    length += typeof part === "number" ? 1 : part.length;
  }
  const out = new Uint8Array(length);
  let offset = 0;
  for (const part of parts) {
    if (typeof part === "number") {
      out[offset] = part;
      offset++;
    } else {
      out.set(part, offset);
      offset += part.length;
    }
  }
  return out;
}

function str8(text: string): Uint8Array {
  const encoded = new TextEncoder().encode(text);
  return bytes(0xd9, encoded.length, encoded);
}

function str16(text: string): Uint8Array {
  const encoded = new TextEncoder().encode(text);
  return bytes(0xda, encoded.length >> 8, encoded.length & 0xff, encoded);
}

function str32(text: string): Uint8Array {
  const encoded = new TextEncoder().encode(text);
  return bytes(
    0xdb,
    (encoded.length >>> 24) & 0xff,
    (encoded.length >>> 16) & 0xff,
    (encoded.length >>> 8) & 0xff,
    encoded.length & 0xff,
    encoded,
  );
}

function bin8(data: Uint8Array): Uint8Array {
  return bytes(0xc4, data.length, data);
}

function bin16(data: Uint8Array): Uint8Array {
  return bytes(0xc5, data.length >> 8, data.length & 0xff, data);
}

function bin32(data: Uint8Array): Uint8Array {
  return bytes(
    0xc6,
    (data.length >>> 24) & 0xff,
    (data.length >>> 16) & 0xff,
    (data.length >>> 8) & 0xff,
    data.length & 0xff,
    data,
  );
}

function pack64(value: bigint): Uint8Array {
  const out = new Uint8Array(8);
  new DataView(out.buffer).setBigUint64(0, value);
  return out;
}

function feedInOneByteChunks(data: Uint8Array): unknown[] {
  const decoder = new MessagePackStreamDecoder();
  const values: unknown[] = [];
  for (let i = 0; i < data.length; i++) {
    values.push(...decoder.push(data.subarray(i, i + 1)));
  }
  decoder.end();
  return values;
}

function feedRandomly(data: Uint8Array, seed = 0x12345678): unknown[] {
  const decoder = new MessagePackStreamDecoder();
  const values: unknown[] = [];
  let state = seed >>> 0;
  let offset = 0;
  while (offset < data.length) {
    state = (Math.imul(state, 1664525) + 1013904223) >>> 0;
    const size = 1 + (state % 97);
    const end = Math.min(offset + size, data.length);
    values.push(...decoder.push(data.subarray(offset, end)));
    offset = end;
  }
  decoder.end();
  return values;
}

test("decodes every fixed-width integer marker", () => {
  const decoder = new MessagePackStreamDecoder();
  const values = decoder.push(
    bytes(
      0x00,
      0x7f,
      0xe0,
      0xff,
      0xcc,
      0xff,
      0xcd,
      0x12,
      0x34,
      0xce,
      0x89,
      0xab,
      0xcd,
      0xef,
      0xce,
      0xff,
      0xff,
      0xff,
      0xff,
      0xcf,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xd0,
      0x80,
      0xd1,
      0x80,
      0x00,
      0xd2,
      0x80,
      0x00,
      0x00,
      0x00,
      0xd3,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
      0xff,
    ),
  );
  decoder.end();
  assert.deepEqual(values, [
    0,
    127,
    -32,
    -1,
    255,
    0x1234,
    0x89abcdef,
    0xffffffff,
    18446744073709551615n,
    -128,
    -32768,
    -2147483648,
    -1,
  ]);
});

test("decodes booleans, nil and both float widths", () => {
  const values = decodeMulti(
    bytes(
      0xc0,
      0xc2,
      0xc3,
      0xca,
      0x3f,
      0xc0,
      0x00,
      0x00,
      0xcb,
      0x3f,
      0xf8,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
      0x00,
    ),
  );
  assert.equal(values[0], null);
  assert.equal(values[1], false);
  assert.equal(values[2], true);
  assert.equal(values[3], 1.5);
  assert.equal(values[4], 1.5);
});

test("decodes fixstr, str8, str16, str32 and UTF-8 code points", () => {
  const text8 = "\u4e2d\u6587 \ud83d\ude80";
  const text16 = "a".repeat(300) + "\u00e9";
  const text32 = "\u6d4b\u8bd5".repeat(20000);
  const data = bytes(
    0xa5,
    new TextEncoder().encode("hello"),
    str8(text8),
    str16(text16),
    str32(text32),
  );

  const expected = ["hello", text8, text16, text32];
  assert.deepEqual(decodeMulti(data), expected);
  assert.deepEqual(feedInOneByteChunks(data), expected);
  assert.deepEqual(feedRandomly(data), expected);
});

test("decodes fixbin, bin8, bin16 and bin32", () => {
  const data = bytes(
    bin8(Uint8Array.from([1, 2, 3])),
    bin16(Uint8Array.from({ length: 300 }, (_, i) => i & 0xff)),
    bin32(Uint8Array.from({ length: 70000 }, (_, i) => i & 0xff)),
  );
  const values = decodeMulti<Uint8Array>(data);
  assert.deepEqual(values[0], Uint8Array.from([1, 2, 3]));
  assert.equal(values[1].length, 300);
  assert.equal(values[2].length, 70000);
  assert.deepEqual(feedRandomly(data), values);
});

test("decodes the three timestamp extension layouts", () => {
  const timestamp32 = bytes(0xd6, 0xff, 0x00, 0x00, 0x00, 0x01);
  const timestamp64 = bytes(
    0xd7,
    0xff,
    pack64((1n << 30n) | 123_000_000n),
  );
  const timestamp64Wide = bytes(
    0xd7,
    0xff,
    pack64((((1n << 32n) + 1n) << 30n) | 123_000_000n),
  );
  const timestamp96 = bytes(
    0xc7,
    0x0c,
    0xff,
    0x00,
    0x00,
    0x00,
    0x01,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x02,
  );

  assert.deepEqual(
    decodeMulti(
      bytes(timestamp32, timestamp64, timestamp64Wide, timestamp96),
    ),
    [
      new Date(1000),
      new Date(1123),
      new Date(4294967297123),
      new Date(1000),
    ],
  );

  assert.deepEqual(
    decodeMulti(bytes(timestamp32, timestamp64, timestamp64Wide, timestamp96), {
      timestamp: "raw",
    }),
    [
      { seconds: 1, nanoseconds: 0 },
      { seconds: 1, nanoseconds: 123_000_000 },
      { seconds: 4294967297, nanoseconds: 123_000_000 },
      { seconds: 1, nanoseconds: 2 },
    ],
  );
});

test("decodes nested arrays and maps under random fragmentation", () => {
  const data = bytes(
    0x82,
    0xa4,
    new TextEncoder().encode("name"),
    str8("gateway"),
    0xa5,
    new TextEncoder().encode("items"),
    0x93,
    0x01,
    0x81,
    0xa1,
    new TextEncoder().encode("x"),
    0x92,
    0x02,
    0x03,
    0x90,
  );
  const expected = [
    new Map<unknown, unknown>([
      ["name", "gateway"],
      ["items", [1, new Map([["x", [2, 3]]]), []]],
    ]),
  ];
  assert.deepEqual(decodeMulti(data), expected);
  assert.deepEqual(feedInOneByteChunks(data), expected);
  for (let i = 0; i < 100; i++) {
    assert.deepEqual(feedRandomly(data, i), expected);
  }
});

test("decodes 16-bit and 32-bit array/map headers", () => {
  const values16 = decodeMulti(
    bytes(0xdc, 0x01, 0x2c, new Uint8Array(300)),
  );
  assert.equal((values16[0] as unknown[]).length, 300);

  const values32 = decodeMulti(
    bytes(0xdd, 0x00, 0x00, 0x01, 0x2c, new Uint8Array(300)),
  );
  assert.equal((values32[0] as unknown[]).length, 300);

  const map16 = decodeMulti(bytes(0xde, 0x00, 0x01, 0xa1, 0x61, 0x01));
  const map32 = decodeMulti(
    bytes(0xdf, 0x00, 0x00, 0x00, 0x01, 0xa1, 0x62, 0x02),
  );
  assert.deepEqual(map16, [new Map([["a", 1]])]);
  assert.deepEqual(map32, [new Map([["b", 2]])]);
});

test("decodes fixext and 8/16/32-bit extension headers", () => {
  const values = decodeMulti<{ type: number; data: Uint8Array }>(
    bytes(
      0xd4,
      0x07,
      0xaa,
      0xc7,
      0x02,
      0x08,
      0xbb,
      0xcc,
      0xc8,
      0x00,
      0x02,
      0x09,
      0xdd,
      0xee,
      0xc9,
      0x00,
      0x00,
      0x00,
      0x01,
      0x0a,
      0xff,
    ),
  );
  assert.equal(values[0].type, 7);
  assert.deepEqual(values[0].data, Uint8Array.of(0xaa));
  assert.equal(values[1].type, 8);
  assert.deepEqual(values[1].data, Uint8Array.of(0xbb, 0xcc));
  assert.equal(values[2].type, 9);
  assert.deepEqual(values[2].data, Uint8Array.of(0xdd, 0xee));
  assert.equal(values[3].type, 10);
  assert.deepEqual(values[3].data, Uint8Array.of(0xff));
});

test("streams multiple top-level values and reports precise event offsets", () => {
  const data = bytes(0xa1, 0x61, 0x92, 0x01, 0x02, 0xcb, 0x3f, 0xf0, 0, 0, 0, 0, 0, 0);
  const decoder = new MessagePackStreamDecoder();
  const events = decoder.pushEvents(data);
  decoder.end();
  assert.deepEqual(
    events.map((event) => [event.value, event.offset, event.endOffset]),
    [
      ["a", 0, 2],
      [[1, 2], 2, 5],
      [1, 5, 14],
    ],
  );
  assert.equal(decoder.offset, data.length);
});

test("map object mode and bigint options", () => {
  assert.deepEqual(decode(bytes(0x81, 0xa1, 0x61, 0x01), { mapType: "object" }), {
    a: 1,
  });
  assert.equal(
    decode(bytes(0xcc, 0x01), { useBigInt64: true }),
    1,
  );
  assert.equal(
    decode(bytes(0xd3, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xfe), {
      useBigInt64: true,
    }),
    -2n,
  );
});

test("rejects the reserved 0xc1 marker at its absolute offset", () => {
  assert.throws(
    () => decodeMulti(bytes(0x92, 0x01, 0xc1)),
    (error: unknown) => {
      assert.ok(error instanceof ReservedByteError);
      assert.equal(error.offset, 2);
      assert.equal(error.code, "RESERVED_BYTE");
      return true;
    },
  );
});

test("rejects invalid UTF-8 with the offending byte offset", () => {
  const invalidCases: Array<[Uint8Array, number]> = [
    [bytes(0xa2, 0x61, 0x80), 2],
    [bytes(0xa2, 0xc0, 0x80), 1],
    [bytes(0xa3, 0xed, 0xa0, 0x80), 2],
    [bytes(0xa4, 0xf0, 0x80, 0x80, 0x80), 2],
    [bytes(0xa3, 0xe2, 0x28, 0xa1), 2],
  ];
  for (const [data, offset] of invalidCases) {
    assert.throws(
      () => decodeMulti(data),
      (error: unknown) => {
        assert.ok(error instanceof InvalidUTF8Error);
        assert.equal(error.offset, offset);
        assert.equal(error.code, "INVALID_UTF8");
        return true;
      },
    );
  }
});

test("rejects invalid UTF-8 as soon as the bad byte arrives", () => {
  const decoder = new MessagePackStreamDecoder();
  assert.deepEqual(decoder.push(bytes(0xd9, 0x10, 0x61)), []);
  assert.throws(
    () => decoder.push(bytes(0x80)),
    (error: unknown) => {
      assert.ok(error instanceof InvalidUTF8Error);
      assert.equal(error.offset, 3);
      return true;
    },
  );

  const splitSequence = new MessagePackStreamDecoder();
  assert.deepEqual(
    splitSequence.push(bytes(0xd9, 0x10, 0x61, 0xe2)),
    [],
  );
  assert.throws(
    () => splitSequence.push(bytes(0x28)),
    (error: unknown) => {
      assert.ok(error instanceof InvalidUTF8Error);
      assert.equal(error.offset, 4);
      assert.equal(error.sequenceOffset, 3);
      return true;
    },
  );
});

test("enforces nesting depth immediately at the offending marker", () => {
  assert.throws(
    () => decodeMulti(bytes(0x91, 0x91, 0x90), { maxDepth: 2 }),
    (error: unknown) => {
      assert.ok(error instanceof MaxDepthError);
      assert.equal(error.offset, 2);
      assert.equal(error.depth, 3);
      assert.equal(error.maxDepth, 2);
      return true;
    },
  );

  const decoder = new MessagePackStreamDecoder({ maxDepth: 1 });
  assert.throws(
    () => decoder.push(bytes(0x91, 0x91)),
    (error: unknown) => {
      assert.ok(error instanceof MaxDepthError);
      assert.equal(error.offset, 1);
      return true;
    },
  );
});

test("reports truncation after incomplete length headers and payloads", () => {
  const cases: Array<[Uint8Array, number]> = [
    [bytes(0xd9), 1],
    [bytes(0xda, 0x00), 2],
    [bytes(0xdb, 0x00, 0x00, 0x00), 4],
    [bytes(0xc6, 0x00, 0x00, 0x00, 0x05, 0xaa), 6],
    [bytes(0xc7, 0x0c, 0xff, 0x00), 4],
    [bytes(0x92, 0x01), 2],
  ];
  for (const [data, offset] of cases) {
    const decoder = new MessagePackStreamDecoder();
    decoder.push(data);
    assert.throws(
      () => decoder.end(),
      (error: unknown) => {
        assert.ok(error instanceof TruncatedError);
        assert.equal(error.offset, offset);
        assert.equal(error.code, "TRUNCATED");
        return true;
      },
    );
  }
});

test("returns values as soon as their final byte arrives", () => {
  const decoder = new MessagePackStreamDecoder();
  assert.deepEqual(decoder.push(bytes(0x92, 0x01)), []);
  assert.deepEqual(decoder.push(bytes(0x02)), [[1, 2]]);
  assert.deepEqual(decoder.push(bytes(0xa2, 0x68)), []);
  assert.deepEqual(decoder.push(bytes(0x69)), ["hi"]);
  decoder.end();
  assert.throws(() => decoder.push(bytes(0x00)), DecoderClosedError);
});

test("decodeStream consumes a sync iterable and validates the end", () => {
  const data = bytes(0x01, 0x02, 0xa1, 0x61);
  const chunks = Array.from(data, (byte) => Uint8Array.of(byte));
  assert.deepEqual([...decodeStream(chunks)], [1, 2, "a"]);
});

test("decodeStreamAsync consumes an async iterable", async () => {
  async function* chunks(): AsyncGenerator<Uint8Array> {
    yield Uint8Array.of(0x92, 0x01);
    yield Uint8Array.of(0x02);
    yield Uint8Array.of(0xa2, 0x68);
    yield Uint8Array.of(0x69);
  }
  const values: unknown[] = [];
  for await (const value of decodeStreamAsync(chunks())) {
    values.push(value);
  }
  assert.deepEqual(values, [[1, 2], "hi"]);
});

test("10 MB payload decodes in under 1.2 seconds", () => {
  const payloadLength = 10 * 1024 * 1024;
  const data = new Uint8Array(payloadLength + 5);
  data[0] = 0xc6;
  new DataView(data.buffer).setUint32(1, payloadLength);
  for (let i = 0; i < payloadLength; i++) {
    data[i + 5] = (i * 31 + 7) & 0xff;
  }

  const started = performance.now();
  const decoder = new MessagePackStreamDecoder();
  let outputLength = 0;
  for (let offset = 0; offset < data.length; offset += 65536) {
    const values = decoder.push(
      data.subarray(offset, Math.min(offset + 65536, data.length)),
    );
    if (values.length !== 0) {
      outputLength = (values[0] as Uint8Array).length;
    }
  }
  decoder.end();
  const elapsed = performance.now() - started;

  assert.equal(outputLength, payloadLength);
  assert.ok(elapsed < 1200, `decoding took ${elapsed.toFixed(1)}ms`);
});

test("10 MB UTF-8 string validates and decodes under 1.2 seconds", () => {
  const payloadLength = 10 * 1024 * 1024;
  const data = new Uint8Array(payloadLength + 5);
  data[0] = 0xdb;
  new DataView(data.buffer).setUint32(1, payloadLength);
  for (let i = 0; i < payloadLength; i++) {
    data[i + 5] = 0x61 + (i % 26);
  }

  const started = performance.now();
  const decoder = new MessagePackStreamDecoder();
  let outputLength = 0;
  for (let offset = 0; offset < data.length; offset += 4096) {
    const values = decoder.push(
      data.subarray(offset, Math.min(offset + 4096, data.length)),
    );
    if (values.length !== 0) {
      outputLength = (values[0] as string).length;
    }
  }
  decoder.end();
  const elapsed = performance.now() - started;

  assert.equal(outputLength, payloadLength);
  assert.ok(elapsed < 1200, `decoding took ${elapsed.toFixed(1)}ms`);
});
