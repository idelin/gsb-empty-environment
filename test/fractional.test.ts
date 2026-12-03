import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  fractionalPick,
  fractionalOperator,
  selectFractionalVariant,
  FractionalConfigError,
  evaluateRule,
} from '../src/index.js';
import { FRACTIONAL_CASES } from './vectors/reference-vectors.js';

test('replays all 105 cross-language fractional vectors (ratio mode)', () => {
  assert.equal(FRACTIONAL_CASES.length, 105);
  for (const vector of FRACTIONAL_CASES) {
    const result = fractionalPick(vector.key, vector.weights, {
      seed: vector.seed,
      mode: 'ratio',
    });
    assert.ok(result.ok, `expected success for key=${JSON.stringify(vector.key)}: ${JSON.stringify(result)}`);
    if (!result.ok) {
      continue;
    }
    assert.equal(result.hash, vector.hash, `hash mismatch for ${vector.key}`);
    assert.equal(result.hashHex, vector.hashHex);
    assert.equal(result.index, vector.ratioIndex, `ratio index for key=${vector.key} weights=${JSON.stringify(vector.weights)}`);
    assert.equal(result.variant, vector.ratioPick, `ratio variant for key=${vector.key}`);
    assert.ok(result.coordinate >= 0 && result.coordinate < 100);
  }
});

test('replays the classic hash%100 cumulative-threshold convention', () => {
  for (const vector of FRACTIONAL_CASES) {
    const result = fractionalPick(vector.key, vector.weights, {
      seed: vector.seed,
      mode: 'mod100',
    });
    assert.ok(result.ok);
    if (!result.ok) {
      continue;
    }
    assert.equal(result.bucket, vector.mod100);
    assert.equal(result.index, vector.classicIndex, `classic index for key=${vector.key}`);
    assert.equal(result.variant, vector.classicPick, `classic variant for key=${vector.key}`);
  }
});

test('normalizes arbitrary relative weights to the [0,100) slices', () => {
  // [1, 2, 3] behaves like [16.666..., 33.333..., 50] and matches the Go oracle.
  const result = fractionalPick('user-1', [
    ['a', 1],
    ['b', 2],
    ['c', 3],
  ]);
  assert.ok(result.ok);
  if (result.ok) {
    const vector = FRACTIONAL_CASES.find(
      (candidate) =>
        candidate.key === 'user-1' &&
        candidate.weights.length === 3 &&
        candidate.weights[0].variant === 'a' &&
        candidate.weights[0].weight === 1,
    )!;
    assert.equal(result.variant, vector.ratioPick);
    assert.equal(result.index, vector.ratioIndex);
    assert.equal(result.totalWeight, 6);
  }

  // Equal weights split the line evenly; empty-string key hashes to 0 -> first slice.
  const emptyKey = fractionalPick('', [
    ['red', 50],
    ['green', 50],
  ]);
  assert.ok(emptyKey.ok && emptyKey.variant === 'red');
});

test('is sticky: the same Targeting Key always resolves to the same variant', () => {
  const buckets: Array<[string, number]> = [
    ['canary', 5],
    ['stable', 95],
  ];
  const first = selectFractionalVariant('user-4242', buckets);
  for (let attempt = 0; attempt < 200; attempt += 1) {
    assert.equal(selectFractionalVariant('user-4242', buckets), first);
  }
});

test('large synthetic population approximates configured proportions', () => {
  const counts = new Map<string, number>([
    ['A', 0],
    ['B', 0],
    ['C', 0],
  ]);
  const buckets: Array<[string, number]> = [
    ['A', 10],
    ['B', 20],
    ['C', 70],
  ];
  const population = 30000;
  for (let index = 0; index < population; index += 1) {
    const variant = selectFractionalVariant(`population-user-${index}`, buckets);
    counts.set(variant, (counts.get(variant) ?? 0) + 1);
  }
  const ratio = (variant: string) => (counts.get(variant)! / population) * 100;
  assert.ok(Math.abs(ratio('A') - 10) < 1.2, `A ratio ${ratio('A')}`);
  assert.ok(Math.abs(ratio('B') - 20) < 1.2, `B ratio ${ratio('B')}`);
  assert.ok(Math.abs(ratio('C') - 70) < 1.5, `C ratio ${ratio('C')}`);
});

test('missing or null Targeting Key produces the MISSING_TARGETING_KEY failure', () => {
  const buckets: Array<[string, number]> = [
    ['on', 50],
    ['off', 50],
  ];
  const undefinedKey = fractionalPick(undefined, buckets);
  assert.equal(undefinedKey.ok, false);
  if (!undefinedKey.ok) {
    assert.equal(undefinedKey.code, 'MISSING_TARGETING_KEY');
    assert.match(undefinedKey.message, /Targeting Key/);
  }
  const nullKey = fractionalPick(null, buckets);
  assert.equal(nullKey.ok, false);
  if (!nullKey.ok) {
    assert.equal(nullKey.code, 'MISSING_TARGETING_KEY');
  }
  // Empty string is a present key and hashes deterministically (hash of "" = 0).
  assert.equal(fractionalPick('', buckets).ok, true);
});

test('invalid weight sums and weights are rejected with precise codes', () => {
  const zeroSum = fractionalPick('user-1', [
    ['a', 0],
    ['b', 0],
  ]);
  assert.equal(zeroSum.ok, false);
  if (!zeroSum.ok) {
    assert.equal(zeroSum.code, 'INVALID_WEIGHT_SUM');
  }

  const negative = fractionalPick('user-1', [
    ['a', -1],
    ['b', 2],
  ]);
  assert.equal(negative.ok, false);
  if (!negative.ok) {
    assert.equal(negative.code, 'INVALID_WEIGHT');
  }

  for (const badWeight of [Number.NaN, Number.POSITIVE_INFINITY, Number.NEGATIVE_INFINITY, '50', null]) {
    const result = fractionalPick('user-1', [
      ['a', 10],
      ['b', badWeight as unknown as number],
    ]);
    assert.equal(result.ok, false, `expected failure for weight ${String(badWeight)}`);
    if (!result.ok) {
      assert.ok(
        result.code === 'INVALID_WEIGHT' || result.code === 'INVALID_BUCKET_SHAPE',
        `unexpected code ${result.code}`,
      );
    }
  }

  const noBuckets = fractionalPick('user-1', []);
  assert.equal(noBuckets.ok, false);
  if (!noBuckets.ok) {
    assert.equal(noBuckets.code, 'TOO_FEW_BUCKETS');
  }

  const badShape = fractionalPick('user-1', [['a']] as unknown as Array<[string, number]>);
  assert.equal(badShape.ok, false);
});

test('accepts { variant, weight } bucket objects and tuple pairs', () => {
  const result = fractionalPick('user--shape', [
    { variant: 'x', weight: 1 },
    { variant: 'y', weight: 1 },
  ]);
  assert.ok(result.ok);
  if (result.ok) {
    assert.ok(['x', 'y'].includes(result.variant));
  }
});

test('fractional JsonLogic operator supports pair-array and legacy flat shapes', () => {
  const context = { targetingKey: 'user-12345' };
  const pairForm = {
    fractional: [
      { var: 'targetingKey' },
      ['red', 50],
      ['green', 50],
    ],
  };
  assert.equal(evaluateRule(pairForm, context), 'green');

  const flatForm = {
    fractional: [{ var: 'targetingKey' }, 'red', 50, 'green', 50],
  };
  assert.equal(evaluateRule(flatForm, context), 'green');

  const literalKey = { fractional: ['user-12345', ['red', 50], ['green', 50]] };
  assert.equal(evaluateRule(literalKey, {}), 'green');
});

test('fractional operator throws typed errors for invalid configuration', () => {
  assert.throws(
    () => fractionalOperator([undefined, ['a', 1], ['b', 2]]),
    (error: unknown) => error instanceof FractionalConfigError && error.code === 'MISSING_TARGETING_KEY',
  );
  assert.throws(
    () => fractionalOperator(['k', ['a', 0], ['b', 0]]),
    (error: unknown) => error instanceof FractionalConfigError && error.code === 'INVALID_WEIGHT_SUM',
  );
  assert.throws(() => selectFractionalVariant('k', [['a', 0], ['b', 0]]), FractionalConfigError);
});
