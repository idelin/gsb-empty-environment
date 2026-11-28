// @ts-nocheck
import assert from "node:assert/strict";
import test from "node:test";

import {
  DynamicTable,
  EncoderInstructionStreamDecoder,
  QpackBlockedStreamsError,
  QpackDecoder,
  QpackDecompressionError,
  QpackEncoder,
  STATIC_TABLE,
  applyEncoderInstruction,
  concatBytes,
  decodeDecoderInstructions,
  decodeEncoderInstructions,
  decodeFieldLines,
  decodeFieldSectionPrefix,
  decodePrefixedInteger,
  decodeRequiredInsertCount,
  decodeStaticHeaders,
  dynamicEntrySize,
  encodeDecoderInstructions,
  encodeDuplicate,
  encodeFieldSectionPrefix,
  encodeIndexedFieldLine,
  encodeInsertCountIncrement,
  encodeInsertWithLiteralName,
  encodeInsertWithNameReference,
  encodePrefixedInteger,
  encodeRequiredInsertCount,
  encodeSectionAcknowledgment,
  encodeSetDynamicTableCapacity,
  encodeStaticHeaders,
  encodeStreamCancellation,
  getStaticEntry,
  huffmanDecode,
  huffmanEncode,
  toUint8Array,
} from "../src/index.ts";

test("static table is complete and uses the RFC indices", () => {
  assert.equal(STATIC_TABLE.length, 99);
  assert.deepEqual(getStaticEntry(0), { name: ":authority", value: "" });
  assert.deepEqual(getStaticEntry(17), { name: ":method", value: "GET" });
  assert.deepEqual(getStaticEntry(25), { name: ":status", value: "200" });
  assert.deepEqual(getStaticEntry(98), {
    name: "x-frame-options",
    value: "sameorigin",
  });
});

test("canonical Huffman codec matches RFC 7541 vectors and round-trips all bytes", () => {
  const encoded = huffmanEncode(toUint8Array("www.example.com"));
  assert.equal(Buffer.from(encoded).toString("hex"), "f1e3c2e5f23a6ba0ab90f4ff");
  assert.equal(
    Buffer.from(huffmanDecode(encoded)).toString(),
    "www.example.com",
  );

  const allBytes = Uint8Array.from({ length: 256 }, (_, index) => index);
  assert.deepEqual(huffmanDecode(huffmanEncode(allBytes)), allBytes);

  assert.throws(() => huffmanDecode(Uint8Array.of(0xff)), /padding|Huffman/);
});

test("prefixed integer codec handles boundaries, truncation, and 62-bit values", () => {
  for (const prefixBits of [1, 3, 5, 7, 8]) {
    const mask = (1 << prefixBits) - 1;
    for (const value of [
      0,
      1,
      mask - 1,
      mask,
      mask + 1,
      127,
      128,
      1337,
      2 ** 32 - 1,
      Number.MAX_SAFE_INTEGER,
    ].filter((candidate) => Number.isSafeInteger(candidate) && candidate >= 0)) {
      const bytes = encodePrefixedInteger(value, prefixBits);
      const decoded = decodePrefixedInteger(bytes, prefixBits);
      assert.equal(decoded.value, value);
      assert.equal(decoded.nextOffset, bytes.length);
    }
  }

  const max62 = (1n << 62n) - 1n;
  const max62Bytes = encodePrefixedInteger(max62, 8);
  assert.equal(decodePrefixedInteger(max62Bytes, 8).valueBigInt, max62);
  assert.throws(
    () => decodePrefixedInteger(Uint8Array.of(0xff), 8),
    /truncated|unexpected end/i,
  );
});

test("Required Insert Count uses modular encoding and rejects illegal values", () => {
  assert.equal(encodeRequiredInsertCount(0, 96), 0);
  assert.equal(encodeRequiredInsertCount(1, 96), 2);
  assert.equal(encodeRequiredInsertCount(5, 96), 6);
  assert.equal(encodeRequiredInsertCount(6, 96), 1);
  assert.equal(decodeRequiredInsertCount(4, 96, 10), 9);
  assert.equal(decodeRequiredInsertCount(4, 96, 16), 15);

  assert.throws(
    () => decodeRequiredInsertCount(7, 96, 10),
    (error) =>
      error instanceof QpackDecompressionError &&
      error.code === "QPACK_DECOMPRESSION_FAILED",
  );
  assert.throws(() => decodeRequiredInsertCount(1, 0, 0), QpackDecompressionError);
  assert.throws(() => encodeRequiredInsertCount(1, 0), /MaxTableCapacity/);
});

test("Sign plus Delta Base reconstructs Base, including the negative branch", () => {
  const negative = encodeFieldSectionPrefix(2, 1, 96);
  assert.deepEqual([...negative], [3, 0x80]);
  const decodedNegative = decodeFieldSectionPrefix(negative, 96, 0);
  assert.equal(decodedNegative.requiredInsertCount, 2);
  assert.equal(decodedNegative.base, 1);
  assert.equal(decodedNegative.sign, true);

  const positive = encodeFieldSectionPrefix(2, 5, 96);
  assert.deepEqual([...positive], [3, 3]);
  const decodedPositive = decodeFieldSectionPrefix(positive, 96, 2);
  assert.equal(decodedPositive.requiredInsertCount, 2);
  assert.equal(decodedPositive.base, 5);
  assert.equal(decodedPositive.sign, false);

  assert.throws(
    () => decodeFieldSectionPrefix(Uint8Array.of(1, 0x80), 96, 0),
    QpackDecompressionError,
  );
});

test("field section codec handles static and literal representations", () => {
  const block = encodeStaticHeaders([
    { name: ":method", value: "GET" },
    { name: ":path", value: "/" },
    { name: "x-test", value: "literal value" },
  ]);
  assert.deepEqual(decodeStaticHeaders(block), [
    { name: ":method", value: "GET" },
    { name: ":path", value: "/" },
    { name: "x-test", value: "literal value" },
  ]);
});

test("dynamic table sizes, index conversions, KRC protection, and reference locks", () => {
  assert.equal(dynamicEntrySize("a", ""), 33);
  assert.equal(dynamicEntrySize("header", "value"), 43);

  const table = new DynamicTable({ maxCapacity: 200 });
  const first = table.insert("a", "1");
  const second = table.insert("b", "2");
  const third = table.insert("c", "3");
  assert.deepEqual(
    [first.absoluteIndex, second.absoluteIndex, third.absoluteIndex],
    [0, 1, 2],
  );
  assert.equal(table.relativeToAbsolute(0, 3), 2);
  assert.equal(table.postBaseToAbsolute(0, 2), 2);
  assert.equal(table.absoluteToRelative(1, 3), 1);
  assert.equal(table.absoluteToPostBase(2, 2), 0);
  assert.equal(table.getByRelativeIndex(0, 3).value, "3");
  assert.equal(table.getByPostBaseIndex(1, 1).value, "3");

  const locked = new DynamicTable({
    maxCapacity: 68,
    knownReceivedCount: 2,
  });
  const oldest = locked.insert("a", "");
  locked.insert("b", "");
  assert.equal(locked.pinAbsolute(oldest.absoluteIndex), true);
  assert.throws(
    () => locked.insert("c", ""),
    /cannot evict|not enough evictable/i,
  );
  assert.equal(locked.getByAbsoluteIndex(0).referenceCount, 1);
  assert.equal(locked.unpinAbsolute(0), true);
  locked.insert("c", "");
  assert.equal(locked.firstAbsoluteIndex, 1);

  const krcProtected = new DynamicTable({
    maxCapacity: 33,
    knownReceivedCount: 0,
  });
  krcProtected.insert("a", "");
  assert.throws(() => krcProtected.insert("b", ""), /not enough evictable/i);
  krcProtected.setKnownReceivedCount(1);
  krcProtected.insert("b", "");
  assert.equal(krcProtected.firstAbsoluteIndex, 1);

  const atomic = new DynamicTable({
    maxCapacity: 100,
    knownReceivedCount: 3,
  });
  atomic.insert("a", "");
  atomic.insert("b", "");
  atomic.insert("c", "");
  atomic.pinAbsolute(1);
  assert.throws(
    () => atomic.insert("long", "x".repeat(34)),
    /not enough evictable/i,
  );
  assert.equal(atomic.size, 3);
  assert.equal(atomic.firstAbsoluteIndex, 0);
  assert.throws(() => atomic.setCapacity(50), /not enough evictable/i);
  assert.equal(atomic.capacity, 100);
  assert.equal(atomic.size, 3);
});

test("encoder stream instructions round-trip, apply, and parse incrementally", () => {
  const stream = concatBytes(
    encodeSetDynamicTableCapacity(256),
    encodeInsertWithNameReference("static", 0, "example.com"),
    encodeInsertWithLiteralName("x-test", "value"),
    encodeDuplicate(0),
  );

  const table = new DynamicTable({
    maxCapacity: 256,
    initialCapacity: 0,
    knownReceivedCount: 0,
  });
  const instructions = decodeEncoderInstructions(stream, table);
  assert.deepEqual(
    instructions.map((instruction) => instruction.type),
    [
      "set-dynamic-table-capacity",
      "insert-with-name-reference",
      "insert-with-literal-name",
      "duplicate",
    ],
  );
  assert.equal(table.size, 3);
  assert.equal(table.getByAbsoluteIndex(0).name, ":authority");
  assert.equal(table.getByAbsoluteIndex(0).value, "example.com");
  assert.equal(table.getByAbsoluteIndex(1).name, "x-test");
  assert.equal(table.getByAbsoluteIndex(2).value, "value");

  const incrementalTable = new DynamicTable({
    maxCapacity: 256,
    initialCapacity: 0,
    knownReceivedCount: 0,
  });
  const incremental = new EncoderInstructionStreamDecoder(incrementalTable);
  const parsed = [];
  for (const byte of stream) {
    parsed.push(...incremental.push(Uint8Array.of(byte)));
  }
  incremental.finish();
  assert.equal(parsed.length, 4);
  assert.equal(incrementalTable.size, 3);
  assert.deepEqual(
    applyEncoderInstruction(
      new DynamicTable({ maxCapacity: 64, knownReceivedCount: 0 }),
      { type: "set-dynamic-table-capacity", capacity: 64 },
    ),
    undefined,
  );

  const dynamicNameTable = new DynamicTable({
    maxCapacity: 256,
    initialCapacity: 0,
    knownReceivedCount: 0,
  });
  decodeEncoderInstructions(
    concatBytes(
      encodeSetDynamicTableCapacity(256),
      encodeInsertWithLiteralName("a", "b"),
      encodeInsertWithNameReference("dynamic", 0, "c"),
      encodeDuplicate(0),
    ),
    dynamicNameTable,
  );
  assert.equal(dynamicNameTable.size, 3);
  assert.equal(dynamicNameTable.getByAbsoluteIndex(1).name, "a");
  assert.equal(dynamicNameTable.getByAbsoluteIndex(1).value, "c");
  assert.equal(dynamicNameTable.getByAbsoluteIndex(2).value, "c");
});

test("decoder stream instructions round-trip and validate increments", () => {
  const stream = concatBytes(
    encodeSectionAcknowledgment(7),
    encodeStreamCancellation(9),
    encodeInsertCountIncrement(2),
  );
  assert.deepEqual(decodeDecoderInstructions(stream), [
    { type: "section-acknowledgment", streamId: 7 },
    { type: "stream-cancellation", streamId: 9 },
    { type: "insert-count-increment", increment: 2 },
  ]);

  const encoder = new QpackEncoder({
    maxTableCapacity: 0,
    maxBlockedStreams: 0,
    useDynamicTableByDefault: false,
  });
  assert.throws(
    () => encoder.processDecoderStream(encodeSectionAcknowledgment(1)),
    /unknown stream/,
  );
  assert.throws(
    () => encoder.processDecoderStream(encodeInsertCountIncrement(0)),
    /greater than zero/,
  );
  assert.throws(
    () => encoder.processDecoderStream(encodeInsertCountIncrement(1)),
    /beyond Insert Count/,
  );
});

test("out-of-order field section blocks, then wakes and emits Section Acknowledgment", () => {
  const encoder = new QpackEncoder({
    maxTableCapacity: 4096,
    maxBlockedStreams: 10,
  });
  const decoder = new QpackDecoder({
    maxTableCapacity: 4096,
    maxBlockedStreams: 10,
  });

  const fieldSection = encoder.encodeDynamicFieldSection(4, [
    { name: "x-custom", value: "hello" },
  ]);
  const first = decoder.decodeFieldSection(4, fieldSection);
  assert.equal(first.status, "blocked");
  assert.equal(first.requiredInsertCount, 1);
  assert.deepEqual(decoder.blockedStreamIds, [4]);

  const processed = decoder.processEncoderStream(fieldSection.encoderStream);
  assert.equal(processed.instructions.length, 2);
  assert.equal(processed.decodedSections.length, 1);
  assert.deepEqual(processed.decodedSections[0].fields, [
    { name: "x-custom", value: "hello" },
  ]);
  assert.deepEqual(decoder.blockedStreamIds, []);
  assert.deepEqual([...processed.decoderStream], [
    ...encodeSectionAcknowledgment(4),
  ]);

  const acknowledgments = decoder.takeDecoderStreamData();
  assert.deepEqual(
    encoder.processDecoderStream(acknowledgments),
    [{ type: "section-acknowledgment", streamId: 4 }],
  );
  assert.equal(encoder.knownReceivedCount, 1);
  assert.equal(encoder.table.entries[0].referenceCount, 0);
});

test("blocked stream limit is enforced with QPACK_DECOMPRESSION_FAILED", () => {
  const encoder = new QpackEncoder({
    maxTableCapacity: 4096,
    maxBlockedStreams: 10,
  });
  const decoder = new QpackDecoder({
    maxTableCapacity: 4096,
    maxBlockedStreams: 1,
  });

  const first = encoder.encodeDynamicFieldSection(1, [
    { name: "x-first", value: "one" },
  ]);
  const second = encoder.encodeDynamicFieldSection(3, [
    { name: "x-second", value: "two" },
  ]);

  assert.equal(decoder.decodeFieldSection(1, first).status, "blocked");
  assert.throws(
    () => decoder.decodeFieldSection(3, second),
    (error) =>
      error instanceof QpackBlockedStreamsError &&
      error.code === "QPACK_DECOMPRESSION_FAILED" &&
      error.maxBlockedStreams === 1,
  );
  assert.deepEqual(decoder.blockedStreamIds, [1]);
});

test("multiple blocked streams wake in arrival order after encoder-stream progress", () => {
  const encoder = new QpackEncoder({
    maxTableCapacity: 4096,
    maxBlockedStreams: 10,
  });
  const decoder = new QpackDecoder({
    maxTableCapacity: 4096,
    maxBlockedStreams: 2,
  });

  const first = encoder.encodeDynamicFieldSection(11, [
    { name: "x-first", value: "one" },
  ]);
  const second = encoder.encodeDynamicFieldSection(13, [
    { name: "x-second", value: "two" },
  ]);
  const encoderStream = encoder.takeEncoderStreamData();

  assert.equal(decoder.decodeFieldSection(11, first).status, "blocked");
  assert.equal(decoder.decodeFieldSection(13, second).status, "blocked");
  assert.deepEqual(decoder.blockedStreamIds, [11, 13]);

  const processed = decoder.processEncoderStream(encoderStream);
  assert.deepEqual(
    processed.decodedSections.map((section) => section.streamId),
    [11, 13],
  );
  assert.deepEqual(
    processed.decodedSections.map((section) => section.fields),
    [
      [{ name: "x-first", value: "one" }],
      [{ name: "x-second", value: "two" }],
    ],
  );
  assert.deepEqual([...processed.decoderStream], [
    ...encodeSectionAcknowledgment(11),
    ...encodeSectionAcknowledgment(13),
  ]);
});

test("stream cancellation releases encoder-side reference locks and allows eviction", () => {
  const encoder = new QpackEncoder({
    maxTableCapacity: 64,
    maxBlockedStreams: 10,
  });
  encoder.encodeDynamicFieldSection(21, [
    { name: "a", value: "b" },
  ]);
  assert.equal(encoder.table.entries[0].referenceCount, 1);
  encoder.table.setKnownReceivedCount(1);

  assert.equal(encoder.cancelStream(21), true);
  assert.equal(encoder.table.entries[0].referenceCount, 0);
  encoder.table.insert("c", "d");
  assert.equal(encoder.table.firstAbsoluteIndex, 1);

  const decoder = new QpackDecoder({
    maxTableCapacity: 4096,
    maxBlockedStreams: 10,
  });
  const blocked = new QpackEncoder({
    maxTableCapacity: 4096,
    maxBlockedStreams: 10,
  }).encodeDynamicFieldSection(22, [{ name: "x", value: "y" }]);
  assert.equal(decoder.decodeFieldSection(22, blocked).status, "blocked");
  assert.equal(decoder.blockedStreamCount, 1);
  assert.deepEqual([...decoder.cancelStream(22)], [
    ...encodeStreamCancellation(22),
  ]);
  assert.equal(decoder.blockedStreamCount, 0);
});

test("decoder cancellation unpins blocked-section references before eviction", () => {
  const decoder = new QpackDecoder({
    maxTableCapacity: 33,
    maxBlockedStreams: 1,
  });
  decoder.processEncoderStream(
    concatBytes(
      encodeSetDynamicTableCapacity(33),
      encodeInsertWithLiteralName("a", ""),
    ),
  );
  assert.equal(decoder.table.size, 1);

  const fieldSection = concatBytes(
    encodeFieldSectionPrefix(2, 2, 33),
    encodeIndexedFieldLine("dynamic", 1),
    encodeIndexedFieldLine("dynamic", 0),
  );
  const result = decoder.decodeFieldSection(42, fieldSection);
  assert.equal(result.status, "blocked");
  assert.equal(decoder.table.getByAbsoluteIndex(0).referenceCount, 1);
  assert.throws(
    () => decoder.table.insert("b", ""),
    /cannot evict|not enough evictable/i,
  );

  assert.deepEqual([...decoder.cancelStream(42)], [
    ...encodeStreamCancellation(42),
  ]);
  assert.equal(decoder.table.getByAbsoluteIndex(0).referenceCount, 0);
  decoder.table.insert("b", "");
  assert.equal(decoder.table.firstAbsoluteIndex, 1);

  const incrementalEncoder = new QpackEncoder({
    maxTableCapacity: 33,
    maxBlockedStreams: 10,
  });
  incrementalEncoder.encodeDynamicFieldSection(43, [
    { name: "a", value: "" },
  ]);
  incrementalEncoder.processDecoderStream(encodeInsertCountIncrement(1));
  assert.equal(incrementalEncoder.knownReceivedCount, 1);
  assert.equal(incrementalEncoder.table.entries[0].referenceCount, 1);
  assert.throws(
    () => incrementalEncoder.table.insert("b", ""),
    /not enough evictable/i,
  );
  incrementalEncoder.processDecoderStream(encodeStreamCancellation(43));
  assert.equal(incrementalEncoder.table.entries[0].referenceCount, 0);
  incrementalEncoder.table.insert("b", "");
  assert.equal(incrementalEncoder.table.firstAbsoluteIndex, 1);
});

test("Post-Base indices encode, decode, and justify the negative Delta Base branch", () => {
  const encoder = new QpackEncoder({
    maxTableCapacity: 4096,
    maxBlockedStreams: 10,
  });
  const decoder = new QpackDecoder({
    maxTableCapacity: 4096,
    maxBlockedStreams: 10,
  });

  const fieldSection = encoder.encodeDynamicFieldSection(
    31,
    [
      { name: "a", value: "1" },
      { name: "b", value: "2" },
    ],
    { base: 1 },
  );
  assert.equal(fieldSection.requiredInsertCount, 2);
  assert.equal(fieldSection.base, 1);
  decoder.processEncoderStream(fieldSection.encoderStream);
  const decoded = decoder.decodeFieldSection(31, fieldSection);
  assert.equal(decoded.status, "decoded");
  assert.deepEqual(decoded.fields, [
    { name: "a", value: "1" },
    { name: "b", value: "2" },
  ]);
  assert.equal(
    decoded.details.some(
      (detail) => detail.representation === "post-base-indexed",
    ),
    true,
  );

  const table = new DynamicTable({ maxCapacity: 128 });
  table.insert("a", "1");
  const invalid = concatBytes(
    encodeFieldSectionPrefix(1, 1, 128),
    encodeIndexedFieldLine("post-base", 0),
  );
  assert.throws(
    () => decodeFieldLines(invalid, 2, table, 1, 1),
    QpackDecompressionError,
  );
});

test("decoder rejects an illegal Encoded Insert Count from the prefix", () => {
  const decoder = new QpackDecoder({
    maxTableCapacity: 64,
    maxBlockedStreams: 1,
  });
  assert.throws(
    () => decoder.decodeFieldSection(1, Uint8Array.of(5, 0)),
    QpackDecompressionError,
  );
});

test("encoder and decoder interoperate over a sequence of dynamic sections", () => {
  const encoder = new QpackEncoder({
    maxTableCapacity: 4096,
    maxBlockedStreams: 20,
  });
  const decoder = new QpackDecoder({
    maxTableCapacity: 4096,
    maxBlockedStreams: 20,
  });

  const sections = [
    [
      { name: ":method", value: "GET" },
      { name: "x-request-id", value: "first" },
    ],
    [
      { name: ":method", value: "GET" },
      { name: "x-request-id", value: "second" },
    ],
  ];

  for (let index = 0; index < sections.length; index += 1) {
    const streamId = index * 4;
    const fieldSection = encoder.encodeFieldSection(streamId, sections[index]);
    decoder.processEncoderStream(encoder.takeEncoderStreamData());
    const decoded = decoder.decodeFieldSection(streamId, fieldSection);
    assert.equal(decoded.status, "decoded");
    assert.deepEqual(decoded.fields, sections[index]);
    encoder.processDecoderStream(decoder.takeDecoderStreamData());
  }
  assert.equal(encoder.knownReceivedCount, decoder.insertCount);
});
