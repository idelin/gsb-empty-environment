import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  murmur3X86_32,
  murmur3X86_32Signed,
  murmur3Hex,
  hashToPercent,
  murmur3Modulo,
  utf8Encode,
  MURMUR3_DEFAULT_SEED,
} from '../src/index.js';
import { MURMUR_HASH_VECTORS } from './vectors/reference-vectors.js';

/**
 * Golden vectors were produced by two independent reference implementations
 * in the offline cross-language harness:
 *   - scripts/reference/murmur_ref.c  (canonical MurmurHash3_x86_32 C port)
 *   - scripts/reference/gen_vectors.go (independent Go translation)
 * Both agree on every vector below; the famous `foo` value additionally
 * matches the published Python `mmh3.hash('foo') === -156908512` golden.
 */
test('MurmurHash3 standard cross-language vectors (C + Go oracle table)', () => {
  assert.ok(MURMUR_HASH_VECTORS.length >= 40);
  for (const vector of MURMUR_HASH_VECTORS) {
    const actual = murmur3X86_32(vector.input, vector.seed);
    assert.equal(
      actual,
      vector.dec,
      `murmur3(${JSON.stringify(vector.input)}, seed=0x${vector.seed.toString(16)}) ` +
        `expected ${vector.hex} but got ${murmur3Hex(actual)}`,
    );
    assert.equal(murmur3Hex(actual), vector.hex);
  }
});

test('canonical anchor vectors with the standard zero seed', () => {
  assert.equal(MURMUR3_DEFAULT_SEED, 0);
  assert.equal(murmur3X86_32(''), 0x00000000);
  assert.equal(murmur3X86_32('foo'), 0xf6a5c420);
  assert.equal(murmur3X86_32Signed('foo'), -156908512);
  assert.equal(murmur3X86_32('hello'), 0x248bfa47);
  assert.equal(murmur3X86_32('targetingKey'), 0x4f1d2caa);
  assert.equal(murmur3X86_32('user-12345'), 0xa8e286a0);
  assert.equal(murmur3X86_32('你好世界'), 0x300f1ae1);
  assert.equal(murmur3X86_32('🎉🚀'), 0x09224716);
});

test('non-zero seed follows the seed specification', () => {
  assert.equal(murmur3X86_32('hello', 0x9747b28c), 0x5d7f56e8);
  assert.equal(murmur3X86_32('', 0x9747b28c), 0xebb6c228);
  assert.notEqual(murmur3X86_32('hello', 0), murmur3X86_32('hello', 1));
  // Seeds are coerced to uint32.
  assert.equal(murmur3X86_32('hello', 0x1_0000_0000 + 0x9747b28c), 0x5d7f56e8);
});

test('UTF-8 byte encoding is used (multibyte and emoji)', () => {
  assert.deepEqual([...utf8Encode('你')], [0xe4, 0xbd, 0xa0]);
  assert.deepEqual([...utf8Encode('🎉')], [0xf0, 0x9f, 0x8e, 0x89]);
  // Same bytes must hash identically whether passed as string or Uint8Array.
  const bytes = utf8Encode('café');
  assert.equal(murmur3X86_32('café'), murmur3X86_32(bytes));
  assert.equal(murmur3X86_32(bytes), 0x241c0f08);
});

test('exercises every block/tail length 1..24 for the "a" run', () => {
  for (let length = 1; length <= 24; length += 1) {
    const input = 'a'.repeat(length);
    const vector = MURMUR_HASH_VECTORS.find(
      (candidate) => candidate.input === input && candidate.seed === 0,
    );
    assert.ok(vector, `missing vector for a*${length}`);
    assert.equal(murmur3X86_32(input), vector!.dec);
  }
});

test('output is always an unsigned 32-bit integer and deterministic', () => {
  for (const key of ['', 'x', 'user-42', '租户-α', 'very-long-key'.repeat(10)]) {
    const first = murmur3X86_32(key);
    const second = murmur3X86_32(key);
    assert.equal(first, second);
    assert.ok(Number.isInteger(first));
    assert.ok(first >= 0 && first <= 0xffffffff);
  }
});

test('percent coordinate and modulo bucket helpers', () => {
  assert.equal(hashToPercent(0), 0);
  assert.ok(hashToPercent(0xffffffff) > 99.9999);
  assert.ok(hashToPercent(0xffffffff) < 100);
  assert.ok(Math.abs(hashToPercent(0xa8e286a0) - 65.9706510603) < 1e-9);
  assert.equal(murmur3Modulo('user-12345', 100), 88);
  assert.equal(murmur3Modulo('hello', 100), 51);
  assert.throws(() => murmur3Modulo('x', 0), /positive integer/);
});
