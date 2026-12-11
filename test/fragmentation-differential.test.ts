import { test } from 'node:test';
import assert from 'node:assert/strict';
import { MqttStreamParser, parseMqttStream, type MqttPacket } from '../src/index.ts';
import {
  buildAck,
  buildConnack,
  buildPing,
  buildPublish,
  buildReasonCodeListPacket,
  buildSubscribe,
  buildUnsubscribe,
  bytes,
  concat,
  mulberry32,
  propertyBinary,
  propertyByte,
  propertyString,
  propertyU16,
  propertyU32,
  propertyVbi,
  splitFixed,
  splitRandom,
  userProperty,
  utf8Bytes,
} from './helpers.ts';
import { normalizePackets } from './canonical.ts';
import { referenceParseStream } from './byte-reference.ts';

const SINGLETON_PROPERTY_IDS = [
  0x01, 0x02, 0x03, 0x08, 0x09, 0x12, 0x13, 0x15, 0x16, 0x17, 0x18,
  0x19, 0x1a, 0x1c, 0x1f, 0x21, 0x22, 0x23, 0x24, 0x25, 0x27, 0x29,
  0x2a, 0x2b,
] as const;

const TOPIC_SEGMENTS = ['a', 'b', 'device', 'sensor-1', '温度', 'topic-α', 'x_y', '🏠'];
const TEXT_VALUES = ['', 'ok', '温度', 'café', 'αβγ', '🚀', 'line\nvalue'];

function randomText(random: () => number): string {
  return TEXT_VALUES[Math.floor(random() * TEXT_VALUES.length)];
}

function randomTopic(random: () => number, minSegments = 1, maxSegments = 4): string {
  const count = minSegments + Math.floor(random() * (maxSegments - minSegments + 1));
  return Array.from({ length: count }, () => TOPIC_SEGMENTS[Math.floor(random() * TOPIC_SEGMENTS.length)]).join('/');
}

function randomBytes(random: () => number, maxLength = 48): Uint8Array {
  const length = Math.floor(random() * maxLength);
  return Uint8Array.from({ length }, () => Math.floor(random() * 256));
}

function randomProperty(random: () => number, id: number): Uint8Array {
  switch (id) {
    case 0x01:
    case 0x17:
    case 0x19:
    case 0x25:
    case 0x29:
    case 0x2a:
    case 0x2b:
      return propertyByte(id, Math.floor(random() * 2));
    case 0x24:
      return propertyByte(id, Math.floor(random() * 3));
    case 0x13:
    case 0x21:
    case 0x22:
    case 0x23:
      return propertyU16(id, Math.floor(random() * 65_536));
    case 0x02:
    case 0x11:
    case 0x18:
    case 0x27:
      return propertyU32(id, Math.floor(random() * 0x1_0000_0000));
    case 0x03:
    case 0x12:
    case 0x15:
    case 0x1a:
    case 0x1c:
    case 0x1f:
      return propertyString(id, randomText(random));
    case 0x08:
      return propertyString(id, randomTopic(random, 1, 3));
    case 0x09:
    case 0x16:
      return propertyBinary(id, randomBytes(random));
    default:
      throw new Error(`Unexpected property id ${id}`);
  }
}

function randomSingletonProperties(random: () => number, maxCount = 5): Uint8Array[] {
  const ids = [...SINGLETON_PROPERTY_IDS];
  for (let index = ids.length - 1; index > 0; index -= 1) {
    const swap = Math.floor(random() * (index + 1));
    [ids[index], ids[swap]] = [ids[swap], ids[index]];
  }
  const count = Math.floor(random() * Math.min(maxCount, ids.length) + 1);
  return ids.slice(0, count).map((id) => randomProperty(random, id));
}

function randomUserProperties(random: () => number, maxCount = 4): Uint8Array[] {
  const count = Math.floor(random() * (maxCount + 1));
  return Array.from({ length: count }, () =>
    userProperty(randomText(random), randomText(random)),
  );
}

function generateDifferentialStream(seed: number, packetCount = 132): Uint8Array {
  const random = mulberry32(seed);
  const packets: Uint8Array[] = [];

  for (let index = 0; index < packetCount; index += 1) {
    const kind = index % 11;
    if (kind === 0) {
      packets.push(
        buildPublish({
          topic: randomTopic(random),
          qos: (Math.floor(random() * 3) as 0 | 1 | 2),
          packetId: 1 + Math.floor(random() * 1000),
          retain: random() > 0.5,
          dup: random() > 0.7,
          properties: [...randomSingletonProperties(random), ...randomUserProperties(random)],
          payload: randomBytes(random, 120),
        }),
      );
    } else if (kind === 1) {
      packets.push(
        buildPublish({
          topic: randomTopic(random, 2, 5),
          qos: 2,
          packetId: index + 1,
          properties: [
            propertyString(0x03, randomText(random)),
            propertyString(0x1f, `reason-${index}`),
            ...randomUserProperties(random, 3),
          ],
          payload: utf8Bytes(`unicode-payload-${index}-温度`),
        }),
      );
    } else if (kind === 2) {
      const filterCount = 1 + Math.floor(random() * 4);
      const filters = Array.from({ length: filterCount }, () => {
        const qos = Math.floor(random() * 3) as 0 | 1 | 2;
        const retainHandling = Math.floor(random() * 3);
        const options =
          qos |
          (random() > 0.5 ? 0x04 : 0) |
          (random() > 0.5 ? 0x08 : 0) |
          (retainHandling << 4);
        return { topic: randomTopic(random), qos, options };
      });
      packets.push(buildSubscribe(1000 + index, filters, randomSingletonProperties(random, 3)));
    } else if (kind === 3) {
      packets.push(
        buildUnsubscribe(2000 + index, Array.from({ length: 1 + Math.floor(random() * 4) }, () => randomTopic(random)), randomSingletonProperties(random, 2)),
      );
    } else if (kind === 4) {
      const codes = Array.from({ length: 1 + Math.floor(random() * 4) }, () =>
        [0, 1, 2, 0x80, 0x87][Math.floor(random() * 5)],
      );
      packets.push(
        buildReasonCodeListPacket(9, 100 + index, codes, randomSingletonProperties(random, 2)),
      );
    } else if (kind === 5) {
      const codes = Array.from({ length: 1 + Math.floor(random() * 3) }, () =>
        [0, 0x80, 0x8f][Math.floor(random() * 3)],
      );
      packets.push(buildReasonCodeListPacket(11, 200 + index, codes));
    } else if (kind === 6) {
      packets.push(
        buildConnack(random() > 0.5, [0, 0x80, 0x87][Math.floor(random() * 3)], randomSingletonProperties(random, 4)),
      );
    } else if (kind === 7) {
      const typeCodes = [4, 5, 6, 7] as const;
      const typeCode = typeCodes[index % typeCodes.length];
      packets.push(
        buildAck(typeCode, 3000 + index, random() > 0.8 ? 0x80 : 0, randomSingletonProperties(random, 3)),
      );
    } else if (kind === 8) {
      packets.push(buildPing(index % 2 === 0 ? 12 : 13));
    } else if (kind === 9) {
      const subscriptionIds = Array.from({ length: 1 + Math.floor(random() * 4) }, () =>
        propertyVbi(0x0b, 1 + Math.floor(random() * 100_000)),
      );
      packets.push(
        buildPublish({
          topic: `multi/sub/${index}`,
          qos: 1,
          packetId: 4000 + index,
          properties: [...subscriptionIds, ...randomUserProperties(random, 5), propertyU16(0x23, 1 + index)],
          payload: randomBytes(random, 300),
        }),
      );
    } else {
      packets.push(
        buildPublish({
          topic: `large/${index}`,
          qos: 0,
          properties: [propertyBinary(0x09, randomBytes(random, 200))],
          payload: randomBytes(random, 2_000),
        }),
      );
    }
  }

  return concat(...packets);
}

function feedWithChunks(chunks: Uint8Array[]): MqttPacket[] {
  const parser = new MqttStreamParser();
  const packets: MqttPacket[] = [];
  for (const chunk of chunks) {
    packets.push(...parser.push(chunk));
  }
  assert.equal(parser.pendingBytes, 0);
  assert.deepEqual(parser.end(), []);
  return packets;
}

test('streamed packets match byte reference across fixed and random fragmentation', () => {
  const stream = generateDifferentialStream(20261211, 132);
  const expected = referenceParseStream(stream);
  const oneShot = parseMqttStream(stream);

  assert.deepStrictEqual(normalizePackets(oneShot), expected);

  for (const size of [1, 2, 3, 5, 7, 13, 64, 256]) {
    const actual = feedWithChunks(splitFixed(stream, size));
    assert.deepStrictEqual(normalizePackets(actual), expected, `fixed chunk size ${size}`);
  }

  for (const seed of [1, 2, 3, 42, 999]) {
    const chunks = splitRandom(stream, mulberry32(seed), 64);
    const actual = feedWithChunks(chunks);
    assert.deepStrictEqual(normalizePackets(actual), expected, `random seed ${seed}`);
  }
});

test('random one-byte and tiny chunks preserve global offsets', () => {
  const stream = generateDifferentialStream(77, 36);
  const expected = referenceParseStream(stream);
  const actual = feedWithChunks(splitFixed(stream, 1));
  assert.deepStrictEqual(normalizePackets(actual), expected);
  assert.deepStrictEqual(actual.map((packet) => packet.packetStart), expected.map((packet) => packet.packetStart));
  assert.deepStrictEqual(actual.map((packet) => packet.packetEnd), expected.map((packet) => packet.packetEnd));
});
