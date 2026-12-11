import { test } from 'node:test';
import assert from 'node:assert/strict';
import { MqttStreamParser, ProtocolError, parseMqttStream } from '../src/index.ts';
import { mulberry32, splitFixed } from './helpers.ts';

test('random byte streams either decode or raise ProtocolError', () => {
  const random = mulberry32(0x5eed);

  for (let caseIndex = 0; caseIndex < 500; caseIndex += 1) {
    const length = Math.floor(random() * 220);
    const data = Uint8Array.from({ length }, () => Math.floor(random() * 256));

    try {
      const packets = parseMqttStream(data);
      assert.ok(Array.isArray(packets));
    } catch (error) {
      assert.ok(error instanceof ProtocolError, `whole random case ${caseIndex}: ${String(error)}`);
    }

    const parser = new MqttStreamParser();
    let streamError: unknown;
    try {
      for (const chunk of splitFixed(data, 1 + Math.floor(random() * 9))) {
        parser.push(chunk);
      }
      parser.end();
    } catch (error) {
      streamError = error;
    }

    if (streamError !== undefined) {
      assert.ok(streamError instanceof ProtocolError, `fragmented random case ${caseIndex}: ${String(streamError)}`);
    }
  }
});

test('empty input produces no packets', () => {
  assert.deepEqual(parseMqttStream(new Uint8Array(0)), []);
  const parser = new MqttStreamParser();
  assert.deepEqual(parser.push(new Uint8Array(0)), []);
  assert.deepEqual(parser.end(), []);
});
