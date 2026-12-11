import { encodeVariableByteInteger } from '../src/varint.ts';

export function bytes(...values: number[]): Uint8Array {
  return Uint8Array.from(values);
}

export function concat(...parts: Array<Uint8Array | number[]>): Uint8Array {
  const arrays = parts.map((part) => (part instanceof Uint8Array ? part : Uint8Array.from(part)));
  const length = arrays.reduce((total, part) => total + part.length, 0);
  const result = new Uint8Array(length);
  let offset = 0;
  for (const part of arrays) {
    result.set(part, offset);
    offset += part.length;
  }
  return result;
}

const textEncoder = new TextEncoder();

export function utf8Bytes(value: string): Uint8Array {
  return textEncoder.encode(value);
}

export function encodeString(value: string): Uint8Array {
  const body = utf8Bytes(value);
  return concat([(body.length >> 8) & 0xff, body.length & 0xff], body);
}

export function u16(value: number): Uint8Array {
  return bytes((value >> 8) & 0xff, value & 0xff);
}

export function u32(value: number): Uint8Array {
  return bytes((value >>> 24) & 0xff, (value >>> 16) & 0xff, (value >>> 8) & 0xff, value & 0xff);
}

export function vbi(value: number): Uint8Array {
  return encodeVariableByteInteger(value);
}

export function propertyByte(id: number, value: number): Uint8Array {
  return bytes(id, value & 0xff);
}

export function propertyU16(id: number, value: number): Uint8Array {
  return concat([id], u16(value));
}

export function propertyU32(id: number, value: number): Uint8Array {
  return concat([id], u32(value));
}

export function propertyVbi(id: number, value: number): Uint8Array {
  return concat([id], vbi(value));
}

export function propertyString(id: number, value: string): Uint8Array {
  return concat([id], encodeString(value));
}

export function propertyBinary(id: number, value: Uint8Array): Uint8Array {
  return concat([id], u16(value.length), value);
}

export function userProperty(key: string, value: string): Uint8Array {
  return concat([0x26], encodeString(key), encodeString(value));
}

export function buildPacket(
  typeCode: number,
  flags: number,
  body: Uint8Array,
  remainingEncoding?: Uint8Array,
): Uint8Array {
  return concat([(typeCode << 4) | (flags & 0x0f)], remainingEncoding ?? vbi(body.length), body);
}

export interface PublishOptions {
  topic?: string;
  qos?: 0 | 1 | 2;
  retain?: boolean;
  dup?: boolean;
  packetId?: number;
  properties?: Uint8Array[];
  payload?: Uint8Array;
}

export function buildPublish(options: PublishOptions = {}): Uint8Array {
  const {
    topic = 'test/topic',
    qos = 0,
    retain = false,
    dup = false,
    packetId = 1,
    properties = [],
    payload = utf8Bytes('payload'),
  } = options;

  const bodyParts: Uint8Array[] = [encodeString(topic)];
  if (qos > 0) bodyParts.push(u16(packetId));
  const propertyBytes = concat(...properties);
  bodyParts.push(vbi(propertyBytes.length), propertyBytes);
  bodyParts.push(payload);

  const flags = ((qos & 0x03) << 1) | (retain ? 0x01 : 0) | (dup ? 0x08 : 0);
  return buildPacket(3, flags, concat(...bodyParts));
}

export function buildPing(typeCode: 12 | 13 = 12): Uint8Array {
  return buildPacket(typeCode, 0, new Uint8Array(0));
}

export function buildSubscribe(
  packetId: number,
  filters: Array<{ topic: string; qos?: 0 | 1 | 2; options?: number }>,
  properties: Uint8Array[] = [],
): Uint8Array {
  const propertyBytes = concat(...properties);
  const body = concat(
    u16(packetId),
    vbi(propertyBytes.length),
    propertyBytes,
    ...filters.map((filter) =>
      concat(encodeString(filter.topic), bytes(filter.options ?? ((filter.qos ?? 0) & 0x03))),
    ),
  );
  return buildPacket(8, 0x02, body);
}

export function buildUnsubscribe(packetId: number, topics: string[], properties: Uint8Array[] = []): Uint8Array {
  const propertyBytes = concat(...properties);
  const body = concat(
    u16(packetId),
    vbi(propertyBytes.length),
    propertyBytes,
    ...topics.map(encodeString),
  );
  return buildPacket(10, 0x02, body);
}

export function buildConnack(
  sessionPresent: boolean,
  reasonCode: number,
  properties: Uint8Array[] = [],
): Uint8Array {
  const propertyBytes = concat(...properties);
  return buildPacket(2, 0x00, concat(bytes(sessionPresent ? 1 : 0, reasonCode), vbi(propertyBytes.length), propertyBytes));
}

export function buildAck(typeCode: 4 | 5 | 6 | 7 | 14, packetId: number, reasonCode = 0, properties: Uint8Array[] = []): Uint8Array {
  const propertyBytes = concat(...properties);
  const flags = typeCode === 4 || typeCode === 6 ? 0x02 : 0;
  return buildPacket(
    typeCode,
    flags,
    concat(u16(packetId), bytes(reasonCode), vbi(propertyBytes.length), propertyBytes),
  );
}

export function buildReasonCodeListPacket(
  typeCode: 9 | 11,
  packetId: number,
  reasonCodes: number[],
  properties: Uint8Array[] = [],
): Uint8Array {
  const propertyBytes = concat(...properties);
  return buildPacket(
    typeCode,
    0,
    concat(u16(packetId), vbi(propertyBytes.length), propertyBytes, bytes(...reasonCodes)),
  );
}

export function buildDisconnect(reasonCode = 0, properties: Uint8Array[] = []): Uint8Array {
  const propertyBytes = concat(...properties);
  return buildPacket(14, 0, concat(bytes(reasonCode), vbi(propertyBytes.length), propertyBytes));
}

export function mulberry32(seed: number): () => number {
  let state = seed >>> 0;
  return () => {
    state = (state + 0x6d2b79f5) >>> 0;
    let value = state;
    value = Math.imul(value ^ (value >>> 15), value | 1);
    value ^= value + Math.imul(value ^ (value >>> 7), value | 61);
    return ((value ^ (value >>> 14)) >>> 0) / 4_294_967_296;
  };
}

export function splitFixed(input: Uint8Array, size: number): Uint8Array[] {
  const chunks: Uint8Array[] = [];
  for (let offset = 0; offset < input.length; offset += size) {
    chunks.push(input.subarray(offset, Math.min(input.length, offset + size)).slice());
  }
  return chunks;
}

export function splitRandom(input: Uint8Array, random: () => number, maxSize = 32): Uint8Array[] {
  const chunks: Uint8Array[] = [];
  let offset = 0;
  while (offset < input.length) {
    const size = 1 + Math.floor(random() * maxSize);
    const end = Math.min(input.length, offset + size);
    chunks.push(input.subarray(offset, end).slice());
    offset = end;
  }
  return chunks;
}

export function feedChunks(
  chunks: Uint8Array[],
  feed: (chunk: Uint8Array) => unknown,
): void {
  for (const chunk of chunks) feed(chunk);
}
