import { ProtocolError } from './errors.ts';
import { ByteReader } from './reader.ts';
import { readPropertyBlock, type MqttProperty } from './properties.ts';
import { inspectFrame } from './frame.ts';
import {
  PacketTypeCode,
  PACKET_TYPE_NAMES,
  type FrameInfo,
} from './packet-types.ts';
import {
  MQTT_REASON_CODE_NAMES,
  type ConnectFlags,
  type MqttPacket,
  type TopicSubscription,
} from './packet.ts';
import { assertMqttTopicName } from './utf8.ts';

export interface DecodePacketInput {
  data: Uint8Array;
  packetStart: number;
  frame: FrameInfo;
  packetEnd: number;
  baseOffset: number;
}

function reasonName(code: number): string {
  return MQTT_REASON_CODE_NAMES[code] ?? `Reason code 0x${code.toString(16)}`;
}

function readReasonAndProperties(reader: ByteReader, packet: MqttPacket): void {
  if (reader.remaining === 0) {
    packet.reasonCode = 0;
    packet.reasonCodeName = reasonName(0);
    return;
  }

  packet.reasonCode = reader.u8('reasonCode');
  packet.reasonCodeName = reasonName(packet.reasonCode);
  const block = readPropertyBlock(reader, { packetType: packet.type });
  packet.properties = block.properties;
  packet.userProperties = block.userProperties;
}

function readAcknowledgement(reader: ByteReader, packet: MqttPacket): void {
  const packetIdOffset = reader.offset;
  packet.packetId = reader.u16('packetIdentifier');
  packet.packetIdentifier = packet.packetId;
  if (packet.packetId === 0) {
    throw new ProtocolError(`${packet.typeName} Packet Identifier must be non-zero`, {
      offset: packetIdOffset,
      code: 'invalid-protocol',
      field: 'packetIdentifier',
      packetStart: reader.packetStart,
    });
  }
  readReasonAndProperties(reader, packet);
}

function decodeConnect(reader: ByteReader, packet: MqttPacket): void {
  const protocol = reader.lengthPrefixedBytes('protocolName');
  packet.protocolName = protocol.value;
  if (protocol.value !== 'MQTT') {
    throw new ProtocolError(`Unsupported protocol name ${JSON.stringify(protocol.value)}; expected MQTT`, {
      offset: protocol.valueOffset,
      code: 'invalid-protocol',
      field: 'protocolName',
      packetStart: reader.packetStart,
      expected: 'MQTT',
      actual: protocol.value,
    });
  }

  const versionOffset = reader.offset;
  packet.protocolVersion = reader.u8('protocolVersion');
  if (packet.protocolVersion !== 5) {
    throw new ProtocolError(`Unsupported MQTT protocol version ${packet.protocolVersion}; this component decodes MQTT 5.0`, {
      offset: versionOffset,
      code: 'invalid-protocol',
      field: 'protocolVersion',
      packetStart: reader.packetStart,
      expected: 5,
      actual: packet.protocolVersion,
    });
  }

  const flagsOffset = reader.offset;
  const rawConnectFlags = reader.u8('connectFlags');
  if ((rawConnectFlags & 0x01) !== 0) {
    throw new ProtocolError('CONNECT flags bit 0 (reserved) must be zero', {
      offset: flagsOffset,
      code: 'invalid-fixed-flags',
      field: 'connectFlags.reserved',
      packetStart: reader.packetStart,
      actual: rawConnectFlags,
    });
  }

  const willQos = ((rawConnectFlags >> 3) & 0x03) as 0 | 1 | 2;
  if (willQos === 3) {
    throw new ProtocolError('CONNECT Will QoS must be 0, 1, or 2', {
      offset: flagsOffset,
      code: 'invalid-fixed-flags',
      field: 'connectFlags.willQos',
      packetStart: reader.packetStart,
      actual: willQos,
    });
  }

  const willFlag = (rawConnectFlags & 0x04) !== 0;
  const willRetain = (rawConnectFlags & 0x20) !== 0;
  if (!willFlag && (willQos !== 0 || willRetain)) {
    throw new ProtocolError('Will QoS and Will Retain must be zero when Will Flag is clear', {
      offset: flagsOffset,
      code: 'invalid-fixed-flags',
      field: 'connectFlags',
      packetStart: reader.packetStart,
      actual: rawConnectFlags,
    });
  }

  const connectFlags: ConnectFlags = {
    reserved: false,
    cleanStart: (rawConnectFlags & 0x02) !== 0,
    willFlag,
    willQos,
    willRetain,
    userNameFlag: (rawConnectFlags & 0x80) !== 0,
    passwordFlag: (rawConnectFlags & 0x40) !== 0,
    raw: rawConnectFlags,
  };
  packet.connectFlags = connectFlags;
  packet.cleanStart = connectFlags.cleanStart;
  packet.willFlag = willFlag;
  packet.willQos = willQos;
  packet.willRetain = willRetain;
  packet.keepAlive = reader.u16('keepAlive');

  const properties = readPropertyBlock(reader, { packetType: PacketTypeCode.CONNECT });
  packet.properties = properties.properties;
  packet.userProperties = properties.userProperties;

  const payloadStart = reader.pos;
  const clientId = reader.lengthPrefixedBytes('clientId');
  packet.clientId = clientId.value;
  if (clientId.value.length === 0 && !connectFlags.cleanStart) {
    throw new ProtocolError('Empty Client Identifier requires Clean Start', {
      offset: clientId.valueOffset,
      code: 'invalid-protocol',
      field: 'clientId',
      packetStart: reader.packetStart,
    });
  }

  if (willFlag) {
    const willProperties = readPropertyBlock(reader, {
      packetType: PacketTypeCode.CONNECT,
      location: 'will',
    });
    packet.willProperties = willProperties.properties;
    packet.willUserProperties = willProperties.userProperties;

    const willTopic = reader.lengthPrefixedBytes('willTopic', 'invalid-topic-name');
    assertMqttTopicName(willTopic.value, willTopic.valueOffset);
    packet.willTopic = willTopic.value;
    packet.willPayload = reader.binaryData('willPayload');
    const willDelay = willProperties.properties.find((property) => property.id === 0x18);
    if (willDelay !== undefined) packet.willDelayInterval = willDelay.value as number;
  }

  if (connectFlags.userNameFlag) {
    packet.userName = reader.lengthPrefixedBytes('userName').value;
  }
  if (connectFlags.passwordFlag) {
    packet.password = reader.binaryData('password');
  }

  packet.payload = reader.data.slice(payloadStart, reader.end);
}

function decodeConnack(reader: ByteReader, packet: MqttPacket): void {
  const flagsOffset = reader.offset;
  const acknowledgeFlags = reader.u8('connectAcknowledgeFlags');
  if ((acknowledgeFlags & 0xfe) !== 0) {
    throw new ProtocolError('CONNACK acknowledge flags contain reserved bits', {
      offset: flagsOffset,
      code: 'invalid-fixed-flags',
      field: 'connectAcknowledgeFlags',
      packetStart: reader.packetStart,
      actual: acknowledgeFlags,
    });
  }
  packet.acknowledgeFlags = acknowledgeFlags;
  packet.sessionPresent = (acknowledgeFlags & 0x01) !== 0;
  packet.reasonCode = reader.u8('reasonCode');
  packet.reasonCodeName = reasonName(packet.reasonCode);

  const properties = readPropertyBlock(reader, { packetType: PacketTypeCode.CONNACK });
  packet.properties = properties.properties;
  packet.userProperties = properties.userProperties;
}

function decodePublish(reader: ByteReader, packet: MqttPacket): void {
  const topic = reader.lengthPrefixedBytes('topicName', 'invalid-topic-name');
  packet.topicName = topic.value;
  packet.topic = topic.value;

  if (packet.qos !== undefined && packet.qos > 0) {
    const packetIdOffset = reader.offset;
    packet.packetId = reader.u16('packetIdentifier');
    packet.packetIdentifier = packet.packetId;
    if (packet.packetId === 0) {
      throw new ProtocolError('PUBLISH Packet Identifier must be non-zero for QoS 1/2', {
        offset: packetIdOffset,
        code: 'invalid-protocol',
        field: 'packetIdentifier',
        packetStart: reader.packetStart,
      });
    }
  }

  const properties = readPropertyBlock(reader, {
    packetType: PacketTypeCode.PUBLISH,
    repeatablePropertyIds: new Set([0x0b]),
  });
  packet.properties = properties.properties;
  packet.userProperties = properties.userProperties;

  const topicAlias = properties.properties.find((property) => property.id === 0x23);
  assertMqttTopicName(topic.value, topic.valueOffset, topicAlias !== undefined);
  const wildcardIndex = topic.value.search(/[#+]/);
  if (wildcardIndex >= 0) {
    throw new ProtocolError('PUBLISH Topic Name must not contain wildcard characters', {
      offset: topic.valueOffset + wildcardIndex,
      code: 'invalid-topic-name',
      field: 'topicName',
      packetStart: reader.packetStart,
      actual: topic.value[wildcardIndex],
    });
  }

  packet.payload = reader.copyBytes(reader.remaining, 'payload');
}

function decodeSubscribe(reader: ByteReader, packet: MqttPacket): void {
  const packetIdOffset = reader.offset;
  packet.packetId = reader.u16('packetIdentifier');
  packet.packetIdentifier = packet.packetId;
  if (packet.packetId === 0) {
    throw new ProtocolError('SUBSCRIBE Packet Identifier must be non-zero', {
      offset: packetIdOffset,
      code: 'invalid-protocol',
      field: 'packetIdentifier',
      packetStart: reader.packetStart,
    });
  }

  const properties = readPropertyBlock(reader, { packetType: PacketTypeCode.SUBSCRIBE });
  packet.properties = properties.properties;
  packet.userProperties = properties.userProperties;

  const payloadStart = reader.pos;
  const topicFilters: TopicSubscription[] = [];
  while (reader.remaining > 0) {
    const topic = reader.lengthPrefixedBytes('topicFilter', 'invalid-topic-filter');
    const optionsOffset = reader.offset;
    const options = reader.u8('subscriptionOptions');
    const qos = (options & 0x03) as 0 | 1 | 2;
    if (qos === 3) {
      throw new ProtocolError('Subscription QoS must be 0, 1, or 2', {
        offset: optionsOffset,
        code: 'invalid-topic-filter',
        field: 'subscriptionOptions.qos',
        packetStart: reader.packetStart,
        actual: qos,
      });
    }
    if ((options & 0xc0) !== 0) {
      throw new ProtocolError('Subscription Options reserved bits must be zero', {
        offset: optionsOffset,
        code: 'invalid-topic-filter',
        field: 'subscriptionOptions.reserved',
        packetStart: reader.packetStart,
        actual: options,
      });
    }
    const retainHandling = ((options >> 4) & 0x03) as 0 | 1 | 2;
    if (retainHandling === 3) {
      throw new ProtocolError('Retain Handling must be 0, 1, or 2', {
        offset: optionsOffset,
        code: 'invalid-topic-filter',
        field: 'subscriptionOptions.retainHandling',
        packetStart: reader.packetStart,
        actual: retainHandling,
      });
    }

    topicFilters.push({
      topicFilter: topic.value,
      qos,
      options,
      noLocal: (options & 0x04) !== 0,
      retainAsPublished: (options & 0x08) !== 0,
      retainHandling,
      offset: topic.lengthOffset,
    });
  }

  if (topicFilters.length === 0) {
    throw new ProtocolError('SUBSCRIBE must contain at least one Topic Filter', {
      offset: reader.offset,
      code: 'invalid-topic-filter',
      field: 'topicFilters',
      packetStart: reader.packetStart,
    });
  }

  packet.topicFilters = topicFilters;
  packet.payload = reader.data.slice(payloadStart, reader.end);
}

function decodeUnsubscribe(reader: ByteReader, packet: MqttPacket): void {
  const packetIdOffset = reader.offset;
  packet.packetId = reader.u16('packetIdentifier');
  packet.packetIdentifier = packet.packetId;
  if (packet.packetId === 0) {
    throw new ProtocolError('UNSUBSCRIBE Packet Identifier must be non-zero', {
      offset: packetIdOffset,
      code: 'invalid-protocol',
      field: 'packetIdentifier',
      packetStart: reader.packetStart,
    });
  }

  const properties = readPropertyBlock(reader, { packetType: PacketTypeCode.UNSUBSCRIBE });
  packet.properties = properties.properties;
  packet.userProperties = properties.userProperties;

  const payloadStart = reader.pos;
  const topicFilters: TopicSubscription[] = [];
  while (reader.remaining > 0) {
    const topic = reader.lengthPrefixedBytes('topicFilter', 'invalid-topic-filter');
    topicFilters.push({ topicFilter: topic.value, offset: topic.lengthOffset });
  }

  if (topicFilters.length === 0) {
    throw new ProtocolError('UNSUBSCRIBE must contain at least one Topic Filter', {
      offset: reader.offset,
      code: 'invalid-topic-filter',
      field: 'topicFilters',
      packetStart: reader.packetStart,
    });
  }

  packet.topicFilters = topicFilters;
  packet.payload = reader.data.slice(payloadStart, reader.end);
}

function decodeReasonCodeList(reader: ByteReader, packet: MqttPacket, field: string): void {
  const payloadStart = reader.pos;
  const reasonCodes: number[] = [];
  while (reader.remaining > 0) {
    reasonCodes.push(reader.u8(field));
  }
  if (reasonCodes.length === 0) {
    throw new ProtocolError(`${packet.typeName} must contain at least one Reason Code`, {
      offset: reader.offset,
      code: 'truncated-packet',
      field,
      packetStart: reader.packetStart,
    });
  }
  packet.reasonCodes = reasonCodes;
  packet.payload = reader.data.slice(payloadStart, reader.end);
}

function applyPropertyAliases(packet: MqttPacket): void {
  for (const property of packet.properties) {
    const value = property.value;
    switch (property.id) {
      case 0x01:
        packet.payloadFormatIndicator = value as number;
        break;
      case 0x02:
        packet.messageExpiryInterval = value as number;
        break;
      case 0x03:
        packet.contentType = value as string;
        break;
      case 0x08:
        packet.responseTopic = value as string;
        break;
      case 0x09:
        packet.correlationData = value as Uint8Array;
        break;
      case 0x0b:
        packet.subscriptionIdentifiers ??= [];
        packet.subscriptionIdentifiers.push(value as number);
        break;
      case 0x11:
        packet.sessionExpiryInterval = value as number;
        break;
      case 0x12:
        packet.assignedClientIdentifier = value as string;
        break;
      case 0x13:
        packet.serverKeepAlive = value as number;
        break;
      case 0x15:
        packet.authenticationMethod = value as string;
        break;
      case 0x16:
        packet.authenticationData = value as Uint8Array;
        break;
      case 0x17:
        packet.requestProblemInformation = value as number;
        break;
      case 0x18:
        packet.willDelayInterval = value as number;
        break;
      case 0x19:
        packet.requestResponseInformation = value as number;
        break;
      case 0x1a:
        packet.responseInformation = value as string;
        break;
      case 0x1c:
        packet.serverReference = value as string;
        break;
      case 0x1f:
        packet.reasonString = value as string;
        break;
      case 0x21:
        packet.receiveMaximum = value as number;
        break;
      case 0x22:
        packet.topicAliasMaximum = value as number;
        break;
      case 0x23:
        packet.topicAlias = value as number;
        break;
      case 0x24:
        packet.maximumQos = value as number;
        break;
      case 0x25:
        packet.retainAvailable = (value as number) !== 0;
        break;
      case 0x27:
        packet.maximumPacketSize = value as number;
        break;
      case 0x29:
        packet.wildcardSubscriptionAvailable = (value as number) !== 0;
        break;
      case 0x2a:
        packet.subscriptionIdentifiersAvailable = (value as number) !== 0;
        break;
      case 0x2b:
        packet.sharedSubscriptionAvailable = (value as number) !== 0;
        break;
      default:
        break;
    }
  }
}

export function decodePacket(input: DecodePacketInput): MqttPacket {
  const { data, packetStart, frame, packetEnd, baseOffset } = input;
  const absolutePacketStart = baseOffset + packetStart;
  const reader = new ByteReader(
    data,
    packetStart + frame.headerLength,
    packetEnd,
    baseOffset,
    absolutePacketStart,
  );

  const packet: MqttPacket = {
    protocol: 'mqtt-5.0-stream',
    type: frame.typeCode,
    typeName: PACKET_TYPE_NAMES[frame.typeCode],
    flags: frame.flags,
    packetStart: absolutePacketStart,
    packetEnd: baseOffset + packetEnd,
    remainingLength: frame.remainingLength,
    remainingLengthOffset: frame.remainingLengthOffset,
    remainingLengthEncodedLength: frame.remainingLengthEncodedLength,
    properties: [],
    userProperties: [],
    payload: new Uint8Array(0),
  };

  if (frame.typeCode === PacketTypeCode.PUBLISH) {
    packet.dup = (frame.flags & 0x08) !== 0;
    packet.qos = ((frame.flags >> 1) & 0x03) as 0 | 1 | 2;
    packet.retain = (frame.flags & 0x01) !== 0;
  }

  switch (frame.typeCode) {
    case PacketTypeCode.CONNECT:
      decodeConnect(reader, packet);
      break;
    case PacketTypeCode.CONNACK:
      decodeConnack(reader, packet);
      break;
    case PacketTypeCode.PUBLISH:
      decodePublish(reader, packet);
      break;
    case PacketTypeCode.PUBACK:
    case PacketTypeCode.PUBREC:
    case PacketTypeCode.PUBREL:
    case PacketTypeCode.PUBCOMP:
      readAcknowledgement(reader, packet);
      break;
    case PacketTypeCode.DISCONNECT:
    case PacketTypeCode.AUTH:
      readReasonAndProperties(reader, packet);
      break;
    case PacketTypeCode.SUBSCRIBE:
      decodeSubscribe(reader, packet);
      break;
    case PacketTypeCode.SUBACK: {
      const packetIdOffset = reader.offset;
      packet.packetId = reader.u16('packetIdentifier');
      packet.packetIdentifier = packet.packetId;
      if (packet.packetId === 0) {
        throw new ProtocolError('SUBACK Packet Identifier must be non-zero', {
          offset: packetIdOffset,
          code: 'invalid-protocol',
          field: 'packetIdentifier',
          packetStart: reader.packetStart,
        });
      }
      const properties = readPropertyBlock(reader, { packetType: PacketTypeCode.SUBACK });
      packet.properties = properties.properties;
      packet.userProperties = properties.userProperties;
      decodeReasonCodeList(reader, packet, 'reasonCode');
      break;
    }
    case PacketTypeCode.UNSUBSCRIBE:
      decodeUnsubscribe(reader, packet);
      break;
    case PacketTypeCode.UNSUBACK: {
      const packetIdOffset = reader.offset;
      packet.packetId = reader.u16('packetIdentifier');
      packet.packetIdentifier = packet.packetId;
      if (packet.packetId === 0) {
        throw new ProtocolError('UNSUBACK Packet Identifier must be non-zero', {
          offset: packetIdOffset,
          code: 'invalid-protocol',
          field: 'packetIdentifier',
          packetStart: reader.packetStart,
        });
      }
      const properties = readPropertyBlock(reader, { packetType: PacketTypeCode.UNSUBACK });
      packet.properties = properties.properties;
      packet.userProperties = properties.userProperties;
      decodeReasonCodeList(reader, packet, 'reasonCode');
      break;
    }
    case PacketTypeCode.PINGREQ:
    case PacketTypeCode.PINGRESP:
      break;
    default:
      throw new ProtocolError(`Decoder does not support packet type ${frame.typeCode}`, {
        offset: frame.fixedByteOffset,
        code: 'invalid-packet-type',
        packetStart: absolutePacketStart,
      });
  }

  if (reader.pos !== packetEnd) {
    throw new ProtocolError(
      `Packet parser left ${packetEnd - reader.pos} unparsed byte(s) for ${packet.typeName}`,
      {
        offset: reader.offset,
        code: 'packet-length-mismatch',
        field: 'packetBody',
        packetStart: absolutePacketStart,
        expected: packetEnd,
        actual: reader.pos,
      },
    );
  }

  applyPropertyAliases(packet);
  return packet;
}

export function parsePacketAt(
  input: Uint8Array,
  start = 0,
): { packet: MqttPacket; nextOffset: number } {
  const frame = inspectFrame(input, start, input.length, 0);
  if (!frame) {
    throw new ProtocolError('Cannot parse packet at incomplete frame header', {
      offset: input.length,
      code: 'stream-ended',
      packetStart: start,
    });
  }

  const packetEnd = start + frame.headerLength + frame.remainingLength;
  if (packetEnd > input.length) {
    throw new ProtocolError('Packet is incomplete', {
      offset: input.length,
      code: 'stream-ended',
      packetStart: start,
      expected: packetEnd,
      actual: input.length,
    });
  }

  const packet = decodePacket({
    data: input,
    packetStart: start,
    frame,
    packetEnd,
    baseOffset: 0,
  });
  return { packet, nextOffset: packetEnd };
}
