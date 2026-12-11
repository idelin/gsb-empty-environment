import { ProtocolError } from './errors.ts';

export const PacketTypeCode = {
  RESERVED_0: 0,
  CONNECT: 1,
  CONNACK: 2,
  PUBLISH: 3,
  PUBACK: 4,
  PUBREC: 5,
  PUBREL: 6,
  PUBCOMP: 7,
  SUBSCRIBE: 8,
  SUBACK: 9,
  UNSUBSCRIBE: 10,
  UNSUBACK: 11,
  PINGREQ: 12,
  PINGRESP: 13,
  DISCONNECT: 14,
  AUTH: 15,
} as const;

export type PacketTypeName =
  | 'CONNECT'
  | 'CONNACK'
  | 'PUBLISH'
  | 'PUBACK'
  | 'PUBREC'
  | 'PUBREL'
  | 'PUBCOMP'
  | 'SUBSCRIBE'
  | 'SUBACK'
  | 'UNSUBSCRIBE'
  | 'UNSUBACK'
  | 'PINGREQ'
  | 'PINGRESP'
  | 'DISCONNECT'
  | 'AUTH';

export const PACKET_TYPE_NAMES: Readonly<Record<number, PacketTypeName>> = {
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

export interface FrameInfo {
  packetStart: number;
  fixedByteIndex: number;
  fixedByteOffset: number;
  fixedByte: number;
  typeCode: number;
  flags: number;
  remainingLength: number;
  remainingLengthOffset: number;
  remainingLengthEncodedLength: number;
  headerLength: number;
}

export function validateFixedHeader(
  typeCode: number,
  flags: number,
  fixedByteOffset: number,
  packetStart: number,
): void {
  if (typeCode === 0 || !PACKET_TYPE_NAMES[typeCode]) {
    throw new ProtocolError(`Reserved or unknown MQTT packet type ${typeCode}`, {
      offset: fixedByteOffset,
      code: 'invalid-packet-type',
      field: 'fixedHeader.type',
      packetStart,
      actual: typeCode,
    });
  }

  const expectedFlagsByType: Partial<Record<number, number>> = {
    [PacketTypeCode.CONNECT]: 0x00,
    [PacketTypeCode.CONNACK]: 0x00,
    [PacketTypeCode.PUBACK]: 0x02,
    [PacketTypeCode.PUBREC]: 0x00,
    [PacketTypeCode.PUBREL]: 0x02,
    [PacketTypeCode.PUBCOMP]: 0x00,
    [PacketTypeCode.SUBSCRIBE]: 0x02,
    [PacketTypeCode.SUBACK]: 0x00,
    [PacketTypeCode.UNSUBSCRIBE]: 0x02,
    [PacketTypeCode.UNSUBACK]: 0x00,
    [PacketTypeCode.PINGREQ]: 0x00,
    [PacketTypeCode.PINGRESP]: 0x00,
    [PacketTypeCode.DISCONNECT]: 0x00,
    [PacketTypeCode.AUTH]: 0x00,
  };

  if (typeCode === PacketTypeCode.PUBLISH) {
    const qos = (flags >> 1) & 0x03;
    if (qos === 3) {
      throw new ProtocolError('PUBLISH fixed-header QoS must be 0, 1, or 2', {
        offset: fixedByteOffset,
        code: 'invalid-fixed-flags',
        field: 'fixedHeader.qos',
        packetStart,
        expected: 'QoS 0..2',
        actual: qos,
      });
    }
    return;
  }

  const expectedFlags = expectedFlagsByType[typeCode];
  if (expectedFlags !== undefined && flags !== expectedFlags) {
    throw new ProtocolError(
      `Invalid fixed-header flags 0x${flags.toString(16)} for ${PACKET_TYPE_NAMES[typeCode]}; expected 0x${expectedFlags.toString(16)}`,
      {
        offset: fixedByteOffset,
        code: 'invalid-fixed-flags',
        field: 'fixedHeader.flags',
        packetStart,
        expected: expectedFlags,
        actual: flags,
      },
    );
  }
}
