import type { MqttProperty, MqttUserProperty } from './properties.ts';
import type { PacketTypeName } from './packet-types.ts';

export interface TopicSubscription {
  topicFilter: string;
  qos?: 0 | 1 | 2;
  options?: number;
  noLocal?: boolean;
  retainAsPublished?: boolean;
  retainHandling?: 0 | 1 | 2;
  offset: number;
}

export interface ConnectFlags {
  reserved: boolean;
  cleanStart: boolean;
  willFlag: boolean;
  willQos: 0 | 1 | 2;
  willRetain: boolean;
  userNameFlag: boolean;
  passwordFlag: boolean;
  raw: number;
}

export interface MqttPacket {
  protocol: 'mqtt-5.0-stream';
  type: number;
  typeName: PacketTypeName;
  flags: number;
  packetStart: number;
  packetEnd: number;
  remainingLength: number;
  remainingLengthOffset: number;
  remainingLengthEncodedLength: number;
  properties: MqttProperty[];
  userProperties: MqttUserProperty[];
  payload: Uint8Array;

  dup?: boolean;
  qos?: 0 | 1 | 2;
  retain?: boolean;
  packetId?: number;
  packetIdentifier?: number;
  topicName?: string;
  topic?: string;
  topicAlias?: number;
  subscriptionIdentifiers?: number[];

  protocolName?: string;
  protocolVersion?: number;
  connectFlags?: ConnectFlags;
  cleanStart?: boolean;
  keepAlive?: number;
  clientId?: string;
  willFlag?: boolean;
  willQos?: 0 | 1 | 2;
  willRetain?: boolean;
  willProperties?: MqttProperty[];
  willUserProperties?: MqttUserProperty[];
  willTopic?: string;
  willPayload?: Uint8Array;
  userName?: string;
  password?: Uint8Array;

  sessionPresent?: boolean;
  acknowledgeFlags?: number;
  reasonCode?: number;
  reasonCodeName?: string;
  reasonString?: string;

  topicFilters?: TopicSubscription[];
  reasonCodes?: number[];

  payloadFormatIndicator?: number;
  messageExpiryInterval?: number;
  contentType?: string;
  responseTopic?: string;
  correlationData?: Uint8Array;
  sessionExpiryInterval?: number;
  assignedClientIdentifier?: string;
  serverKeepAlive?: number;
  authenticationMethod?: string;
  authenticationData?: Uint8Array;
  requestProblemInformation?: number;
  willDelayInterval?: number;
  requestResponseInformation?: number;
  responseInformation?: string;
  serverReference?: string;
  receiveMaximum?: number;
  topicAliasMaximum?: number;
  maximumQos?: number;
  retainAvailable?: boolean;
  maximumPacketSize?: number;
  wildcardSubscriptionAvailable?: boolean;
  subscriptionIdentifiersAvailable?: boolean;
  sharedSubscriptionAvailable?: boolean;
}

export const MQTT_REASON_CODE_NAMES: Readonly<Record<number, string>> = {
  0x00: 'Success',
  0x01: 'Granted QoS 1',
  0x02: 'Granted QoS 2',
  0x04: 'Disconnect with Will Message',
  0x10: 'No matching subscribers',
  0x11: 'No subscription existed',
  0x18: 'Continue authentication',
  0x19: 'Re-authenticate',
  0x80: 'Unspecified error',
  0x81: 'Malformed Packet',
  0x82: 'Protocol Error',
  0x83: 'Implementation specific error',
  0x84: 'Unsupported Protocol Version',
  0x85: 'Client Identifier not valid',
  0x86: 'Bad User Name or Password',
  0x87: 'Not authorized',
  0x88: 'Server unavailable',
  0x89: 'Server busy',
  0x8a: 'Banned',
  0x8b: 'Server shutting down',
  0x8c: 'Bad authentication method',
  0x8d: 'Keep Alive timeout',
  0x8e: 'Session taken over',
  0x8f: 'Topic Filter invalid',
  0x90: 'Topic Name invalid',
  0x91: 'Packet Identifier in use',
  0x92: 'Packet Identifier not found',
  0x93: 'Maximum Receive exceeded',
  0x94: 'Topic Alias invalid',
  0x95: 'Packet too large',
  0x96: 'Message rate too high',
  0x97: 'Quota exceeded',
  0x98: 'Administrative action',
  0x99: 'Payload format invalid',
  0x9a: 'Retain not supported',
  0x9b: 'QoS not supported',
  0x9c: 'Use another server',
  0x9d: 'Server moved',
  0x9e: 'Shared Subscriptions not supported',
  0x9f: 'Connection rate limit exceeded',
  0xa0: 'Maximum connect time',
  0xa1: 'Subscription Identifiers not supported',
  0xa2: 'Wildcard Subscriptions not supported',
};
