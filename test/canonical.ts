import type { MqttPacket, MqttPropertyValue } from '../src/index.ts';

export interface CanonicalProperty {
  id: number;
  kind: string;
  value: unknown;
}

export interface CanonicalPacket {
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
  properties: CanonicalProperty[];
  userProperties: Array<{ key: string; value: string }>;
  payload: number[];
  topicFilters?: Array<{
    topicFilter: string;
    qos?: number;
    options?: number;
  }>;
  reasonCodes?: number[];
}

export function normalizePropertyValue(value: MqttPropertyValue): unknown {
  if (value instanceof Uint8Array) return Array.from(value);
  if (typeof value === 'object' && value !== null && 'key' in value && 'value' in value) {
    return { key: String((value as { key: unknown }).key), value: String((value as { value: unknown }).value) };
  }
  return value;
}

export function normalizePacket(packet: MqttPacket): CanonicalPacket {
  const canonical: CanonicalPacket = {
    type: packet.type,
    typeName: packet.typeName,
    flags: packet.flags,
    packetStart: packet.packetStart,
    packetEnd: packet.packetEnd,
    remainingLength: packet.remainingLength,
    properties: packet.properties.map((property) => ({
      id: property.id,
      kind: property.kind,
      value: normalizePropertyValue(property.value),
    })),
    userProperties: packet.userProperties.map((property) => ({ ...property })),
    payload: Array.from(packet.payload),
  };

  if (packet.topicName !== undefined) canonical.topicName = packet.topicName;
  if (packet.packetId !== undefined) canonical.packetId = packet.packetId;
  if (packet.qos !== undefined) canonical.qos = packet.qos;
  if (packet.dup !== undefined) canonical.dup = packet.dup;
  if (packet.retain !== undefined) canonical.retain = packet.retain;
  if (packet.sessionPresent !== undefined) canonical.sessionPresent = packet.sessionPresent;
  if (packet.reasonCode !== undefined) canonical.reasonCode = packet.reasonCode;
  if (packet.topicFilters !== undefined) {
    canonical.topicFilters = packet.topicFilters.map((filter) => ({
      topicFilter: filter.topicFilter,
      ...(filter.qos === undefined ? {} : { qos: filter.qos }),
      ...(filter.options === undefined ? {} : { options: filter.options }),
    }));
  }
  if (packet.reasonCodes !== undefined) canonical.reasonCodes = [...packet.reasonCodes];
  return canonical;
}

export function normalizePackets(packets: MqttPacket[]): CanonicalPacket[] {
  return packets.map(normalizePacket);
}
