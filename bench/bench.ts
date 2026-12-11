import { performance } from 'node:perf_hooks';
import { MqttStreamParser, parseMqttStream } from '../src/index.ts';
import {
  buildPublish,
  concat,
  mulberry32,
  propertyString,
  propertyU16,
  userProperty,
} from '../test/helpers.ts';

const TARGET_BYTES = 10 * 1024 * 1024;

function buildTenMegabyteStream(): { stream: Uint8Array; packetCount: number } {
  const packets: Uint8Array[] = [];
  let total = 0;
  let index = 0;

  while (total < TARGET_BYTES) {
    const payload = new Uint8Array(1024);
    for (let offset = 0; offset < payload.length; offset += 1) {
      payload[offset] = (index + offset) & 0xff;
    }

    const packet = buildPublish({
      topic: `device/sensor-${index % 128}/telemetry`,
      qos: index % 3 === 0 ? 1 : 0,
      packetId: 1 + (index % 65_535),
      properties: [
        propertyString(0x03, 'application/json'),
        propertyU16(0x21, 65_535),
        userProperty('source', `gateway-${index % 16}`),
      ],
      payload,
    });

    packets.push(packet);
    total += packet.length;
    index += 1;
  }

  return { stream: concat(...packets), packetCount: packets.length };
}

function elapsedMilliseconds(start: number): number {
  return Number((performance.now() - start).toFixed(3));
}

function runWholeStream(stream: Uint8Array): number {
  const start = performance.now();
  const packets = parseMqttStream(stream);
  const elapsed = elapsedMilliseconds(start);
  if (packets.length === 0) throw new Error('Benchmark produced no packets');
  console.log(`whole-buffer: ${elapsed} ms for ${packets.length} packets`);
  return elapsed;
}

function runRandomChunks(stream: Uint8Array, seed: number, maxChunk: number): number {
  const random = mulberry32(seed);
  const parser = new MqttStreamParser();
  let count = 0;
  const start = performance.now();
  let offset = 0;
  while (offset < stream.length) {
    const size = 1 + Math.floor(random() * maxChunk);
    const end = Math.min(stream.length, offset + size);
    count += parser.push(stream.subarray(offset, end)).length;
    offset = end;
  }
  parser.end();
  const elapsed = elapsedMilliseconds(start);
  console.log(`random-chunks(max=${maxChunk}): ${elapsed} ms, ${count} packets`);
  return elapsed;
}

function runSingleBytes(stream: Uint8Array): number {
  const parser = new MqttStreamParser();
  let count = 0;
  const start = performance.now();
  for (let offset = 0; offset < stream.length; offset += 1) {
    count += parser.push(stream[offset] as number).length;
  }
  parser.end();
  const elapsed = elapsedMilliseconds(start);
  console.log(`single-byte: ${elapsed} ms, ${count} packets`);
  return elapsed;
}

const { stream, packetCount } = buildTenMegabyteStream();
console.log(`stream: ${stream.length} bytes (${(stream.length / 1024 / 1024).toFixed(3)} MiB), ${packetCount} packets`);

parseMqttStream(stream);
const whole = runWholeStream(stream);
const random64 = runRandomChunks(stream, 20261211, 64);
const random16 = runRandomChunks(stream, 77, 16);
const singleByte = runSingleBytes(stream);

if (whole > 1200) {
  console.error(`FAIL: whole-stream time ${whole} ms exceeds 1200 ms`);
  process.exitCode = 1;
}
if (random64 > 1200) {
  console.error(`FAIL: random-chunk time ${random64} ms exceeds 1200 ms`);
  process.exitCode = 1;
}
if (random16 > 1200) {
  console.error(`FAIL: small random-chunk time ${random16} ms exceeds 1200 ms`);
  process.exitCode = 1;
}
if (singleByte > 1200) {
  console.error(`FAIL: single-byte time ${singleByte} ms exceeds 1200 ms`);
  process.exitCode = 1;
}

console.log(`threshold: 1200 ms; whole=${whole} random64=${random64} random16=${random16} single=${singleByte}`);
