import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  MqttStreamParser,
  ProtocolError,
  parseMqttStream,
} from '../src/index.ts';
import {
  buildPublish,
  bytes,
  concat,
  propertyString,
  splitFixed,
  splitRandom,
  mulberry32,
  utf8Bytes,
} from './helpers.ts';

function assertProtocolError(
  fn: () => unknown,
  code: string,
  offset: number,
): ProtocolError {
  try {
    fn();
  } catch (error) {
    assert.ok(error instanceof ProtocolError, `expected ProtocolError, got ${String(error)}`);
    assert.equal(error.code, code);
    assert.equal(error.offset, offset);
    assert.equal(error.absoluteOffset, offset);
    assert.match(error.message, new RegExp(`offset ${offset}(?![0-9])`), 'message should include exact offset');
    return error;
  }
  assert.fail(`expected ${code} at offset ${offset}`);
}

function assertSameViolationAcrossFragments(
  data: Uint8Array,
  code: string,
  offset: number,
): void {
  for (const size of [1, 2, 3, 7, 16, 64]) {
    const parser = new MqttStreamParser();
    let caught: ProtocolError | undefined;
    try {
      for (const chunk of splitFixed(data, size)) parser.push(chunk);
    } catch (error) {
      caught = error as ProtocolError;
    }
    assert.ok(caught instanceof ProtocolError, `size ${size} should throw`);
    assert.equal(caught.code, code, `size ${size} code`);
    assert.equal(caught.offset, offset, `size ${size} offset`);
  }

  for (const seed of [1, 2, 3]) {
    const parser = new MqttStreamParser();
    let caught: ProtocolError | undefined;
    try {
      for (const chunk of splitRandom(data, mulberry32(seed), 17)) parser.push(chunk);
    } catch (error) {
      caught = error as ProtocolError;
    }
    assert.ok(caught instanceof ProtocolError, `random seed ${seed} should throw`);
    assert.equal(caught.code, code, `random seed ${seed} code`);
    assert.equal(caught.offset, offset, `random seed ${seed} offset`);
  }
}

test('rejects non-canonical redundant Remaining Length encoding at final redundant byte', () => {
  const data = bytes(0xc0, 0x80, 0x00);
  const error = assertProtocolError(() => parseMqttStream(data), 'varint-non-canonical', 2);
  assert.equal(error.packetStart, 0);
  assert.equal(error.packetOffset, 2);
  assertSameViolationAcrossFragments(data, 'varint-non-canonical', 2);
});

test('rejects five-byte Variable Byte Integer at fifth byte', () => {
  const data = bytes(0xc0, 0x80, 0x80, 0x80, 0x80, 0x00);
  assertProtocolError(() => parseMqttStream(data), 'varint-too-long', 5);
  assertSameViolationAcrossFragments(data, 'varint-too-long', 5);
});

test('rejects non-canonical overlong UTF-8 topic at first invalid byte', () => {
  const data = concat(
    bytes(0x30, 0x06),
    bytes(0x00, 0x02, 0xc0, 0xaf),
    bytes(0x00),
    utf8Bytes('x'),
  );
  assertProtocolError(() => parseMqttStream(data), 'invalid-topic-name', 4);
  assertSameViolationAcrossFragments(data, 'invalid-topic-name', 4);
});

test('rejects surrogate UTF-8 topic at lead byte', () => {
  const data = concat(
    bytes(0x30, 0x07),
    bytes(0x00, 0x03, 0xed, 0xa0, 0x80),
    bytes(0x00),
    utf8Bytes('x'),
  );
  assertProtocolError(() => parseMqttStream(data), 'invalid-topic-name', 4);
});

test('rejects duplicate prohibited property at duplicate property identifier', () => {
  const data = buildPublish({
    topic: 'a/b',
    properties: [propertyString(0x03, 'x'), propertyString(0x03, 'y')],
    payload: new Uint8Array(0),
  });
  const duplicateOffset = data.indexOf(0x03, 9);
  assert.ok(duplicateOffset > 0);
  assertProtocolError(() => parseMqttStream(data), 'duplicate-property', duplicateOffset);
  assertSameViolationAcrossFragments(data, 'duplicate-property', duplicateOffset);
});

test('rejects property total length exceeding packet Remaining Length at length prefix', () => {
  const data = bytes(
    0x30,
    0x0a,
    0x00, 0x01, 0x61,
    0x40,
    0x01, 0x00,
    0x00, 0x00, 0x00, 0x00,
  );
  assert.equal(data.length, 12);
  assertProtocolError(() => parseMqttStream(data), 'property-length-mismatch', 5);
  assertSameViolationAcrossFragments(data, 'property-length-mismatch', 5);
});

test('rejects invalid PUBLISH QoS flag at fixed header', () => {
  const data = bytes(0x3e, 0x00);
  assertProtocolError(() => parseMqttStream(data), 'invalid-fixed-flags', 0);
  assertSameViolationAcrossFragments(data, 'invalid-fixed-flags', 0);
});

test('rejects reserved packet type at fixed header', () => {
  const data = bytes(0x00, 0x00);
  assertProtocolError(() => parseMqttStream(data), 'invalid-packet-type', 0);
});

test('stream parser returns earlier complete packet before later violation', () => {
  const parser = new MqttStreamParser();
  const good = bytes(0xc0, 0x00);
  assert.deepEqual(parser.push(good).map((packet) => packet.typeName), ['PINGREQ']);

  const bad = bytes(0xc0, 0x80, 0x00);
  let error: ProtocolError | undefined;
  try {
    parser.push(bad);
  } catch (caught) {
    error = caught as ProtocolError;
  }
  assert.ok(error instanceof ProtocolError);
  assert.equal(error.code, 'varint-non-canonical');
  assert.equal(error.offset, 4);
  assert.equal(parser.pendingBytes, bad.length);
});

test('end rejects a truncated packet', () => {
  const parser = new MqttStreamParser();
  parser.push(bytes(0x30, 0x10, 0x00));
  assert.throws(() => parser.end(), ProtocolError);
});
