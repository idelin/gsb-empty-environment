import { ProtocolError } from './errors.ts';
import { ByteReader } from './reader.ts';

export type PropertyKind =
  | 'byte'
  | 'u16'
  | 'u32'
  | 'varint'
  | 'string'
  | 'binary'
  | 'stringPair';

export interface MqttUserProperty {
  key: string;
  value: string;
}

export type MqttPropertyValue = number | string | Uint8Array | MqttUserProperty;

export interface MqttProperty {
  id: number;
  name: string;
  kind: PropertyKind;
  value: MqttPropertyValue;
  offset: number;
}

export interface PropertyDefinition {
  id: number;
  name: string;
  kind: PropertyKind;
  repeatable?: boolean;
}

export const PROPERTY_REGISTRY: ReadonlyMap<number, PropertyDefinition> = new Map<
  number,
  PropertyDefinition
>([
  [0x01, { id: 0x01, name: 'payloadFormatIndicator', kind: 'byte' }],
  [0x02, { id: 0x02, name: 'messageExpiryInterval', kind: 'u32' }],
  [0x03, { id: 0x03, name: 'contentType', kind: 'string' }],
  [0x08, { id: 0x08, name: 'responseTopic', kind: 'string' }],
  [0x09, { id: 0x09, name: 'correlationData', kind: 'binary' }],
  [0x0b, { id: 0x0b, name: 'subscriptionIdentifier', kind: 'varint' }],
  [0x11, { id: 0x11, name: 'sessionExpiryInterval', kind: 'u32' }],
  [0x12, { id: 0x12, name: 'assignedClientIdentifier', kind: 'string' }],
  [0x13, { id: 0x13, name: 'serverKeepAlive', kind: 'u16' }],
  [0x15, { id: 0x15, name: 'authenticationMethod', kind: 'string' }],
  [0x16, { id: 0x16, name: 'authenticationData', kind: 'binary' }],
  [0x17, { id: 0x17, name: 'requestProblemInformation', kind: 'byte' }],
  [0x18, { id: 0x18, name: 'willDelayInterval', kind: 'u32' }],
  [0x19, { id: 0x19, name: 'requestResponseInformation', kind: 'byte' }],
  [0x1a, { id: 0x1a, name: 'responseInformation', kind: 'string' }],
  [0x1c, { id: 0x1c, name: 'serverReference', kind: 'string' }],
  [0x1f, { id: 0x1f, name: 'reasonString', kind: 'string' }],
  [0x21, { id: 0x21, name: 'receiveMaximum', kind: 'u16' }],
  [0x22, { id: 0x22, name: 'topicAliasMaximum', kind: 'u16' }],
  [0x23, { id: 0x23, name: 'topicAlias', kind: 'u16' }],
  [0x24, { id: 0x24, name: 'maximumQos', kind: 'byte' }],
  [0x25, { id: 0x25, name: 'retainAvailable', kind: 'byte' }],
  [0x26, { id: 0x26, name: 'userProperty', kind: 'stringPair', repeatable: true }],
  [0x27, { id: 0x27, name: 'maximumPacketSize', kind: 'u32' }],
  [0x29, { id: 0x29, name: 'wildcardSubscriptionAvailable', kind: 'byte' }],
  [0x2a, { id: 0x2a, name: 'subscriptionIdentifiersAvailable', kind: 'byte' }],
  [0x2b, { id: 0x2b, name: 'sharedSubscriptionAvailable', kind: 'byte' }],
]);

export interface PropertyBlockContext {
  packetType?: number;
  location?: 'top-level' | 'will';
  repeatablePropertyIds?: ReadonlySet<number>;
}

export interface ParsedPropertyBlock {
  properties: MqttProperty[];
  userProperties: MqttUserProperty[];
  propertyLength: number;
  lengthFieldOffset: number;
  propertiesStart: number;
  propertiesEnd: number;
}

function readPropertyValue(definition: PropertyDefinition, reader: ByteReader): MqttPropertyValue {
  switch (definition.kind) {
    case 'byte':
      return reader.u8(definition.name);
    case 'u16':
      return reader.u16(definition.name);
    case 'u32':
      return reader.u32(definition.name);
    case 'varint': {
      const value = reader.variableByteInteger(definition.name);
      if (definition.id === 0x0b && value === 0) {
        throw new ProtocolError('Subscription Identifier must be greater than zero', {
          offset: reader.offset - 1,
          code: 'invalid-property-value',
          field: definition.name,
        });
      }
      return value;
    }
    case 'string':
      return reader.lengthPrefixedBytes(definition.name).value;
    case 'binary':
      return reader.binaryData(definition.name);
    case 'stringPair': {
      const key = reader.lengthPrefixedBytes(`${definition.name}.key`).value;
      const value = reader.lengthPrefixedBytes(`${definition.name}.value`).value;
      return { key, value };
    }
  }
}

export function readPropertyBlock(
  reader: ByteReader,
  context: PropertyBlockContext = {},
): ParsedPropertyBlock {
  const lengthFieldOffset = reader.offset;
  const propertyLength = reader.variableByteInteger('propertyLength');
  const propertiesStart = reader.pos;
  const propertiesEnd = propertiesStart + propertyLength;

  if (propertiesEnd > reader.end) {
    throw new ProtocolError(
      `Property total length ${propertyLength} does not fit the remaining packet bytes (${reader.end - reader.pos} available)`,
      {
        offset: lengthFieldOffset,
        code: 'property-length-mismatch',
        field: 'propertyLength',
        packetStart: reader.packetStart,
        expected: reader.end - reader.pos,
        actual: propertyLength,
      },
    );
  }

  const propertyReader = new ByteReader(
    reader.data,
    propertiesStart,
    propertiesEnd,
    reader.baseOffset,
    reader.packetStart,
  );
  const properties: MqttProperty[] = [];
  const userProperties: MqttUserProperty[] = [];
  const seen = new Set<number>();

  while (propertyReader.pos < propertiesEnd) {
    const idOffset = propertyReader.offset;
    const id = propertyReader.u8('propertyId');
    const definition = PROPERTY_REGISTRY.get(id);

    if (!definition) {
      throw new ProtocolError(`Unknown or unsupported MQTT property identifier 0x${id.toString(16)}`, {
        offset: idOffset,
        code: 'unknown-property',
        field: 'propertyId',
        packetStart: reader.packetStart,
        actual: id,
      });
    }

    const explicitlyRepeatable = context.repeatablePropertyIds?.has(id) ?? false;
    if (!definition.repeatable && !explicitlyRepeatable && seen.has(id)) {
      throw new ProtocolError(`Duplicate prohibited property 0x${id.toString(16)} (${definition.name})`, {
        offset: idOffset,
        code: 'duplicate-property',
        field: definition.name,
        packetStart: reader.packetStart,
        actual: id,
      });
    }
    seen.add(id);

    const value = readPropertyValue(definition, propertyReader);
    properties.push({ id, name: definition.name, kind: definition.kind, value, offset: idOffset });

    if (id === 0x26 && typeof value === 'object' && value !== null && 'key' in value) {
      userProperties.push(value as MqttUserProperty);
    }
  }

  if (propertyReader.pos !== propertiesEnd) {
    throw new ProtocolError('Property list did not consume its declared total length', {
      offset: propertyReader.offset,
      code: 'property-length-mismatch',
      field: 'propertyList',
      packetStart: reader.packetStart,
      expected: propertiesEnd,
      actual: propertyReader.pos,
    });
  }

  reader.pos = propertiesEnd;
  return { properties, userProperties, propertyLength, lengthFieldOffset, propertiesStart, propertiesEnd };
}
