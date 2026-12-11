const textDecoder = new TextDecoder('utf-8', { fatal: true });

const TYPE_NAMES: Record<number, string> = {
  1: 'CONNECT',
  2: 'CONNACK',
  3: 'PUBLISH',
  4: 'PUBACK',
  5: 'PUBREC',
  6: 'PUBREL',
  7: 'PUBCOMP',
  8: 'SUBSCRIBE',
  9: 'SUBACK',
  10: 'UNSUBSCRIBE',
  11: 'UNSUBACK',
  12: 'PINGREQ',
  13: 'PINGRESP',
  14: 'DISCONNECT',
  15: 'AUTH',
};

const PROPERTY_KINDS: Record<number, string> = {
  0x01: 'byte',
  0x02: 'u32',
  0x03: 'string',
  0x08: 'string',
  0x09: 'binary',
  0x0b: 'varint',
  0x11: 'u32',
  0x12: 'string',
  0x13: 'u16',
  0x15: 'string',
  0x16: 'binary',
  0x17: 'byte',
  0x18: 'u32',
  0x19: 'byte',
  0x1a: 'string',
  0x1c: 'string',
  0x1f: 'string',
  0x21: 'u16',
  0x22: 'u16',
  0x23: 'u16',
  0x24: 'byte',
  0x25: 'byte',
  0x26: 'stringPair',
  0x27: 'u32',
  0x29: 'byte',
  0x2a: 'byte',
  0x2b: 'byte',
};

interface ReferenceProperty {
  id: number;
  kind: string;
  value: unknown;
}

export interface ReferencePacket {
  type: number;
  typeName: string;
  flags: number;
  packetStart: number;
  packetEnd: number;
  remainingLength: number;
  topicName?: string;
  packetId?: number;
  qos?: number;
  dup?: boolean;
  retain?: boolean;
  sessionPresent?: boolean;
  reasonCode?: number;
  properties: ReferenceProperty[];
  userProperties: Array<{ key: string; value: string }>;
  payload: number[];
  topicFilters?: Array<{ topicFilter: string; qos?: number; options?: number }>;
  reasonCodes?: number[];
}

class ReferenceCursor {
  pos = 0;

  private readonly bytes: Uint8Array;

  constructor(bytes: Uint8Array) {
    this.bytes = bytes;
  }

  u8(): number {
    return this.bytes[this.pos++];
  }

  u16(): number {
    const value = (this.bytes[this.pos] << 8) | this.bytes[this.pos + 1];
    this.pos += 2;
    return value >>> 0;
  }

  u32(): number {
    const value =
      this.bytes[this.pos] * 0x1000000 +
      (this.bytes[this.pos + 1] << 16) +
      (this.bytes[this.pos + 2] << 8) +
      this.bytes[this.pos + 3];
    this.pos += 4;
    return value >>> 0;
  }

  vbi(): number {
    let value = 0;
    for (let index = 0; index < 4; index += 1) {
      const byte = this.u8();
      value += (byte & 0x7f) << (7 * index);
      if ((byte & 0x80) === 0) return value;
    }
    throw new Error('Reference VBI too long');
  }

  utf8(): string {
    const length = this.u16();
    const value = textDecoder.decode(this.bytes.subarray(this.pos, this.pos + length));
    this.pos += length;
    return value;
  }

  binary(): number[] {
    const length = this.u16();
    const value = Array.from(this.bytes.subarray(this.pos, this.pos + length));
    this.pos += length;
    return value;
  }

  restBytes(end: number): number[] {
    const value = Array.from(this.bytes.subarray(this.pos, end));
    this.pos = end;
    return value;
  }

  properties(end: number): {
    properties: ReferenceProperty[];
    userProperties: Array<{ key: string; value: string }>;
  } {
    const length = this.vbi();
    const propertyEnd = this.pos + length;
    const properties: ReferenceProperty[] = [];
    const userProperties: Array<{ key: string; value: string }> = [];

    while (this.pos < propertyEnd) {
      const id = this.u8();
      const kind = PROPERTY_KINDS[id] ?? 'unknown';
      let value: unknown;
      if (kind === 'byte') value = this.u8();
      else if (kind === 'u16') value = this.u16();
      else if (kind === 'u32') value = this.u32();
      else if (kind === 'varint') value = this.vbi();
      else if (kind === 'string') value = this.utf8();
      else if (kind === 'binary') value = this.binary();
      else if (kind === 'stringPair') {
        const key = this.utf8();
        const pairValue = this.utf8();
        value = { key, value: pairValue };
        userProperties.push({ key, value: pairValue });
      } else {
        throw new Error(`Reference does not know property ${id}`);
      }
      properties.push({ id, kind, value });
    }

    if (propertyEnd !== end && this.pos > propertyEnd) throw new Error('Property overrun');
    this.pos = propertyEnd;
    return { properties, userProperties };
  }
}

export function referenceParseStream(input: Uint8Array): ReferencePacket[] {
  const cursor = new ReferenceCursor(input);
  const packets: ReferencePacket[] = [];

  while (cursor.pos < input.length) {
    const packetStart = cursor.pos;
    const fixed = cursor.u8();
    const type = (fixed >> 4) & 0x0f;
    const flags = fixed & 0x0f;
    const remainingLength = cursor.vbi();
    const packetEnd = cursor.pos + remainingLength;

    const packet: ReferencePacket = {
      type,
      typeName: TYPE_NAMES[type] ?? `UNKNOWN_${type}`,
      flags,
      packetStart,
      packetEnd,
      remainingLength,
      properties: [],
      userProperties: [],
      payload: [],
    };

    if (type === 3) {
      packet.topicName = cursor.utf8();
      packet.qos = (flags >> 1) & 0x03;
      packet.dup = (flags & 0x08) !== 0;
      packet.retain = (flags & 0x01) !== 0;
      if (packet.qos > 0) packet.packetId = cursor.u16();
      const block = cursor.properties(packetEnd);
      packet.properties = block.properties;
      packet.userProperties = block.userProperties;
      packet.payload = cursor.restBytes(packetEnd);
    } else if (type === 2) {
      const acknowledgeFlags = cursor.u8();
      packet.sessionPresent = (acknowledgeFlags & 1) !== 0;
      packet.reasonCode = cursor.u8();
      const block = cursor.properties(packetEnd);
      packet.properties = block.properties;
      packet.userProperties = block.userProperties;
    } else if (type === 8 || type === 10) {
      packet.packetId = cursor.u16();
      const block = cursor.properties(packetEnd);
      packet.properties = block.properties;
      packet.userProperties = block.userProperties;
      const payloadStart = cursor.pos;
      packet.payload = cursor.restBytes(packetEnd);
      const filters: NonNullable<ReferencePacket['topicFilters']> = [];
      const filterCursor = new ReferenceCursor(input.subarray(payloadStart, packetEnd));
      while (filterCursor.pos < packetEnd - payloadStart) {
        const topicFilter = filterCursor.utf8();
        if (type === 8) {
          const options = filterCursor.u8();
          filters.push({ topicFilter, qos: options & 0x03, options });
        } else {
          filters.push({ topicFilter });
        }
      }
      packet.topicFilters = filters;
    } else if (type === 9 || type === 11) {
      packet.packetId = cursor.u16();
      const block = cursor.properties(packetEnd);
      packet.properties = block.properties;
      packet.userProperties = block.userProperties;
      const payloadStart = cursor.pos;
      packet.payload = cursor.restBytes(packetEnd);
      const codes: number[] = [];
      const codeCursor = new ReferenceCursor(input.subarray(payloadStart, packetEnd));
      while (codeCursor.pos < packetEnd - payloadStart) codes.push(codeCursor.u8());
      packet.reasonCodes = codes;
    } else if (type === 4 || type === 5 || type === 6 || type === 7 || type === 14 || type === 15) {
      packet.packetId = cursor.u16();
      if (cursor.pos < packetEnd) {
        packet.reasonCode = cursor.u8();
        const block = cursor.properties(packetEnd);
        packet.properties = block.properties;
        packet.userProperties = block.userProperties;
      }
    } else if (type === 12 || type === 13) {
      if (cursor.pos !== packetEnd) throw new Error('Ping packet has body');
    } else {
      throw new Error(`Reference does not support packet type ${type}`);
    }

    if (cursor.pos !== packetEnd) {
      throw new Error(`Reference consumed ${cursor.pos - packetStart} bytes but packet ends at ${packetEnd}`);
    }
    cursor.pos = packetEnd;
    packets.push(packet);
  }

  return packets;
}
