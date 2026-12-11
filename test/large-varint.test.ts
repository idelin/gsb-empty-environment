import { test } from 'node:test';
import assert from 'node:assert/strict';
import { MqttStreamParser, parseMqttStream, type MqttPacket } from '../src/index.ts';
import {
  buildPing,
  buildPublish,
  concat,
  mulberry32,
  splitRandom,
} from './helpers.ts';
import { referenceParseStream } from './byte-reference.ts';
import {
  canonicalVariableByteIntegerLength,
  decodeVariableByteIntegerAt,
  encodeVariableByteInteger,
  MAX_VARIABLE_BYTE_INTEGER,
} from '../src/varint.ts';

function pattern(length: number, seed: number): Uint8Array {
  const result = new Uint8Array(length);
  for (let index = 0; index < length; index += 1) {
    result[index] = (index * 31 + seed) & 0xff;
  }
  return result;
}

test('canonical VBI boundaries round-trip through all four bytes', () => {
  const values = [0, 1, 127, 128, 16_383, 16_384, 2_097_151, 2_097_152, MAX_VARIABLE_BYTE_INTEGER];
  for (const value of values) {
    const encoded = encodeVariableByteInteger(value);
    assert.equal(encoded.length, canonicalVariableByteIntegerLength(value));
    const decoded = decodeVariableByteIntegerAt(encoded, 0, encoded.length, 0, 'test');
    assert.equal(decoded.value, value);
    assert.equal(decoded.encodedLength, encoded.length);
  }
  assert.deepEqual(Array.from(encodeVariableByteInteger(MAX_VARIABLE_BYTE_INTEGER)), [0xff, 0xff, 0xff, 0x7f]);
});

test('3-byte and 4-byte Remaining Length frames match reference under tearing', () => {
  const payloadThreeByte = pattern(20_000, 3);
  const payloadFourByte = pattern(2_200_000, 4);
  const packetThree = buildPublish({ topic: 'large/three', payload: payloadThreeByte });
  const packetFour = buildPublish({ topic: 'large/four', payload: payloadFourByte });
  const ping = buildPing(12);
  const stream = concat(packetThree, packetFour, ping);

  const reference = referenceParseStream(stream);
  assert.equal(reference.length, 3);
  assert.deepEqual(Uint8Array.from(reference[0]?.payload ?? []), payloadThreeByte);
  assert.deepEqual(Uint8Array.from(reference[1]?.payload ?? []), payloadFourByte);

  const oneShot = parseMqttStream(stream);
  assert.equal(oneShot.length, 3);
  assert.equal(oneShot[0]?.remainingLengthEncodedLength, 3);
  assert.equal(oneShot[1]?.remainingLengthEncodedLength, 4);
  assert.equal(oneShot[2]?.typeName, 'PINGREQ');
  assert.equal(oneShot[0]?.packetStart, 0);
  assert.equal(oneShot[0]?.packetEnd, packetThree.length);
  assert.equal(oneShot[1]?.packetStart, packetThree.length);
  assert.equal(oneShot[1]?.packetEnd, packetThree.length + packetFour.length);
  assert.deepEqual(oneShot[0]?.payload, payloadThreeByte);
  assert.deepEqual(oneShot[1]?.payload, payloadFourByte);

  const runMode = (label: string, chunks: Uint8Array[] | null, oneByte = false): void => {
    const parser = new MqttStreamParser();
    const packets: MqttPacket[] = [];
    if (oneByte) {
      for (let offset = 0; offset < stream.length; offset += 1) {
        packets.push(...parser.push(stream[offset] as number));
      }
    } else if (chunks) {
      for (const chunk of chunks) packets.push(...parser.push(chunk));
    }
    parser.end();

    assert.equal(packets.length, 3, label);
    assert.equal(packets[0]?.remainingLengthEncodedLength, 3, label);
    assert.equal(packets[1]?.remainingLengthEncodedLength, 4, label);
    assert.equal(packets[0]?.packetStart, 0, label);
    assert.equal(packets[1]?.packetStart, packetThree.length, label);
    assert.deepEqual(packets[0]?.payload, payloadThreeByte, `${label}: 3-byte payload`);
    assert.deepEqual(packets[1]?.payload, payloadFourByte, `${label}: 4-byte payload`);
    assert.equal(packets[2]?.typeName, 'PINGREQ', label);
  };

  runMode('one-byte', null, true);
  runMode('fixed-64', Array.from({ length: Math.ceil(stream.length / 64) }, (_, index) =>
    stream.subarray(index * 64, Math.min(stream.length, (index + 1) * 64)).slice(),
  ));
  runMode('fixed-4096', Array.from({ length: Math.ceil(stream.length / 4096) }, (_, index) =>
    stream.subarray(index * 4096, Math.min(stream.length, (index + 1) * 4096)).slice(),
  ));
  runMode('random-128', splitRandom(stream, mulberry32(909), 128));
});
