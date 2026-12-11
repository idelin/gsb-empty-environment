import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  MqttStreamParser,
  parsePacketAt,
  parseMqttStream,
} from '../src/index.ts';
import {
  buildAck,
  buildDisconnect,
  buildPacket,
  buildPing,
  bytes,
  concat,
  encodeString,
  propertyString,
  propertyU32,
  u16,
  userProperty,
  utf8Bytes,
  vbi,
} from './helpers.ts';

test('decodes a complete MQTT 5 CONNECT with top-level properties', () => {
  const properties = concat(propertyU32(0x11, 120), propertyString(0x15, 'mqtt-auth'));
  const body = concat(
    encodeString('MQTT'),
    bytes(5),
    bytes(0x02),
    u16(30),
    vbi(properties.length),
    properties,
    encodeString('device-001'),
  );
  const packet = parseMqttStream(buildPacket(1, 0, body))[0];

  assert.equal(packet.typeName, 'CONNECT');
  assert.equal(packet.protocolName, 'MQTT');
  assert.equal(packet.protocolVersion, 5);
  assert.equal(packet.cleanStart, true);
  assert.equal(packet.keepAlive, 30);
  assert.equal(packet.clientId, 'device-001');
  assert.equal(packet.sessionExpiryInterval, 120);
  assert.equal(packet.authenticationMethod, 'mqtt-auth');
  assert.equal(packet.properties.length, 2);
});

test('decodes CONNECT Will properties, topic, payload and credentials', () => {
  const topProperties = concat(userProperty('gateway', 'edge-1'));
  const willProperties = concat(propertyU32(0x18, 10), propertyString(0x1f, 'offline'));
  const willPayload = utf8Bytes('bye');
  const connectPayload = concat(
    encodeString('client-will'),
    vbi(willProperties.length),
    willProperties,
    encodeString('will/device/001'),
    u16(willPayload.length),
    willPayload,
    encodeString('operator'),
    u16(4),
    utf8Bytes('pass'),
  );

  const connectFlags = 0xee;
  const body = concat(
    encodeString('MQTT'),
    bytes(5),
    bytes(connectFlags),
    u16(60),
    vbi(topProperties.length),
    topProperties,
    connectPayload,
  );

  const packet = parseMqttStream(buildPacket(1, 0, body))[0];
  assert.equal(packet.willFlag, true);
  assert.equal(packet.willQos, 1);
  assert.equal(packet.willRetain, true);
  assert.equal(packet.willTopic, 'will/device/001');
  assert.deepEqual(Array.from(packet.willPayload ?? []), [98, 121, 101]);
  assert.equal(packet.willDelayInterval, 10);
  assert.equal(packet.willProperties?.length, 2);
  assert.equal(packet.userName, 'operator');
  assert.deepEqual(Array.from(packet.password ?? []), [112, 97, 115, 115]);
  assert.equal(packet.userProperties[0]?.key, 'gateway');
  assert.equal(packet.userProperties[0]?.value, 'edge-1');
  assert.deepEqual(Array.from(packet.payload), Array.from(connectPayload));
});

test('decodes minimal QoS acknowledgement and optional reason/properties', () => {
  const minimal = buildPacket(4, 0x02, u16(7));
  const minimalPacket = parseMqttStream(minimal)[0];
  assert.equal(minimalPacket.typeName, 'PUBACK');
  assert.equal(minimalPacket.packetId, 7);
  assert.equal(minimalPacket.reasonCode, 0);
  assert.deepEqual(minimalPacket.properties, []);

  const extended = buildAck(5, 8, 0x80, [propertyString(0x1f, 'error')]);
  const extendedPacket = parseMqttStream(extended)[0];
  assert.equal(extendedPacket.typeName, 'PUBREC');
  assert.equal(extendedPacket.packetId, 8);
  assert.equal(extendedPacket.reasonCode, 0x80);
  assert.equal(extendedPacket.reasonString, 'error');
});

test('decodes DISCONNECT and AUTH reason/properties', () => {
  const disconnect = buildDisconnect(0x80, [propertyString(0x1f, 'shutdown')]);
  const disconnectPacket = parseMqttStream(disconnect)[0];
  assert.equal(disconnectPacket.typeName, 'DISCONNECT');
  assert.equal(disconnectPacket.reasonCode, 0x80);
  assert.equal(disconnectPacket.reasonString, 'shutdown');

  const auth = buildPacket(15, 0x00, concat(bytes(0x18), vbi(0)));
  const authPacket = parseMqttStream(auth)[0];
  assert.equal(authPacket.typeName, 'AUTH');
  assert.equal(authPacket.reasonCode, 0x18);
  assert.deepEqual(authPacket.properties, []);
});

test('supports packet callbacks and low-level parsePacketAt offsets', () => {
  const events: string[] = [];
  const parser = new MqttStreamParser({
    onPacket: (packet) => events.push(packet.typeName),
  });
  const stream = concat(buildPing(12), buildPing(13));
  const returned = parser.push(stream);

  assert.deepEqual(returned.map((packet) => packet.typeName), ['PINGREQ', 'PINGRESP']);
  assert.deepEqual(events, ['PINGREQ', 'PINGRESP']);

  const first = parsePacketAt(stream, 0);
  assert.equal(first.packet.typeName, 'PINGREQ');
  assert.equal(first.nextOffset, 2);
  const second = parsePacketAt(stream, first.nextOffset);
  assert.equal(second.packet.typeName, 'PINGRESP');
  assert.equal(second.nextOffset, 4);
});
