import { test } from 'node:test';
import assert from 'node:assert/strict';
import { evaluateFlag, matchesFlagType, type FlagConfig } from '../src/index.js';

const BOOLEAN_FLAG: FlagConfig = {
  key: 'new-checkout',
  type: 'boolean',
  defaultVariant: 'off',
  variants: { on: true, off: false },
};

test('static flag returns the default variant with STATIC reason', () => {
  const decision = evaluateFlag(BOOLEAN_FLAG, { targetingKey: 'u1' });
  assert.equal(decision.ok, true);
  assert.equal(decision.variant, 'off');
  assert.equal(decision.value, false);
  assert.equal(decision.reason, 'STATIC');
  assert.equal(decision.openFeatureReason, 'STATIC');
});

test('ordered targeting rules match with TARGETING_MATCH', () => {
  const flag: FlagConfig = {
    ...BOOLEAN_FLAG,
    targetingRules: [
      { name: 'acme-prod', when: { and: [{ '==': [{ var: 'tenant' }, 'acme'] }, { '==': [{ var: 'env' }, 'prod'] }] }, variant: 'on' },
      { when: { '==': [{ var: 'env' }, 'dev'] }, variant: 'on' },
    ],
  };
  const hit = evaluateFlag(flag, { tenant: 'acme', env: 'prod' });
  assert.equal(hit.variant, 'on');
  assert.equal(hit.value, true);
  assert.equal(hit.reason, 'TARGETING_MATCH');
  assert.equal(hit.matched, 'acme-prod');
  assert.equal(hit.openFeatureReason, 'TARGETING_MATCH');

  const miss = evaluateFlag(flag, { tenant: 'other', env: 'test' });
  assert.equal(miss.variant, 'off');
  assert.equal(miss.reason, 'DEFAULT');
  assert.equal(miss.ok, true);
});

test('JsonLogic targeting tree with nested if and sem_ver resolves variants', () => {
  const flag: FlagConfig = {
    key: 'client-gate',
    type: 'boolean',
    defaultVariant: 'off',
    variants: { enabled: true, disabled: false },
    targeting: {
      if: [
        { sem_ver: [{ var: 'client.version' }, '>=', '2.0.0'] },
        'enabled',
        'disabled',
      ],
    },
  };
  assert.equal(evaluateFlag(flag, { client: { version: '2.4.0' } }).variant, 'enabled');
  assert.equal(evaluateFlag(flag, { client: { version: '1.9.0' } }).variant, 'disabled');
});

test('explicit fractional distribution adjudicates with SPLIT and hash metadata', () => {
  const flag: FlagConfig = {
    key: 'rollout',
    type: 'string',
    defaultVariant: 'red',
    variants: { red: 'red-value', green: 'green-value' },
    fractional: {
      key: { var: 'targetingKey' },
      buckets: [
        ['red', 50],
        ['green', 50],
      ],
    },
  };
  const decision = evaluateFlag(flag, { targetingKey: 'user-12345' });
  // Cross-language oracle: murmur3('user-12345') = 0xa8e286a0 -> 65.97% -> green slice.
  assert.equal(decision.ok, true);
  assert.equal(decision.variant, 'green');
  assert.equal(decision.value, 'green-value');
  assert.equal(decision.reason, 'SPLIT');
  assert.equal(decision.openFeatureReason, 'SPLIT');
  assert.equal(decision.hash, 0xa8e286a0);
  assert.equal(decision.hashHex, '0xa8e286a0');
  assert.equal(decision.bucketIndex, 1);
  assert.ok(Math.abs((decision.coordinate ?? 0) - 65.9706510603) < 1e-9);

  // Sticky across repeated requests.
  for (let i = 0; i < 50; i += 1) {
    assert.equal(evaluateFlag(flag, { targetingKey: 'user-12345' }).variant, 'green');
  }
});

test('variant type mismatch safely falls back to default with accurate Reason', () => {
  const flag: FlagConfig = {
    key: 'strict-bool',
    type: 'boolean',
    defaultVariant: 'off',
    variants: { on: 'yes-not-boolean', off: false },
    fractional: {
      key: 'always-on-key',
      buckets: [
        ['on', 100],
        ['off', 0],
      ],
    },
  };
  const decision = evaluateFlag(flag, { targetingKey: 'anyone' });
  assert.equal(decision.ok, false);
  assert.equal(decision.variant, 'off');
  assert.equal(decision.value, false);
  assert.equal(decision.reason, 'TYPE_MISMATCH_FALLBACK');
  assert.equal(decision.openFeatureReason, 'ERROR');
  assert.equal(decision.errorCode, 'VARIANT_TYPE_MISMATCH');
  assert.match(decision.message ?? '', /boolean/);
  assert.match(decision.message ?? '', /string/);
  assert.match(decision.message ?? '', /"on"/);
});

test('type mismatch via targeting rule also falls back', () => {
  const flag: FlagConfig = {
    type: 'number',
    defaultVariant: 'baseline',
    variants: { boosted: '120', baseline: 1 },
    targetingRules: [{ when: { '==': [{ var: 'campaign' }, 'summer'] }, variant: 'boosted' }],
  };
  const decision = evaluateFlag(flag, { campaign: 'summer' });
  assert.equal(decision.reason, 'TYPE_MISMATCH_FALLBACK');
  assert.equal(decision.errorCode, 'VARIANT_TYPE_MISMATCH');
  assert.equal(decision.variant, 'baseline');
  assert.equal(decision.value, 1);
});

test('unknown variant name falls back with UNKNOWN_VARIANT reason', () => {
  const flag: FlagConfig = {
    type: 'boolean',
    defaultVariant: 'off',
    variants: { on: true, off: false },
    targeting: { if: [{ '==': [{ var: 'x' }, 1] }, 'ghost', 'off'] },
  };
  const decision = evaluateFlag(flag, { x: 1 });
  assert.equal(decision.ok, false);
  assert.equal(decision.reason, 'UNKNOWN_VARIANT_FALLBACK');
  assert.equal(decision.errorCode, 'UNKNOWN_VARIANT');
  assert.equal(decision.variant, 'off');
  assert.equal(decision.value, false);
});

test('missing Targeting Key in fractional config falls back', () => {
  const flag: FlagConfig = {
    type: 'string',
    defaultVariant: 'default-arm',
    variants: { arm: 'arm-value', 'default-arm': 'default-value' },
    fractional: { buckets: [['arm', 50], ['default-arm', 50]] },
  };
  const decision = evaluateFlag(flag, {});
  assert.equal(decision.ok, false);
  assert.equal(decision.reason, 'MISSING_TARGETING_KEY_FALLBACK');
  assert.equal(decision.errorCode, 'MISSING_TARGETING_KEY');
  assert.equal(decision.variant, 'default-arm');
  assert.equal(decision.value, 'default-value');
});

test('invalid weight sum falls back with INVALID_WEIGHTS reason', () => {
  const flag: FlagConfig = {
    defaultVariant: 'd',
    variants: { a: 1, b: 2, d: 0 },
    fractional: { key: 'k', buckets: [['a', 0], ['b', 0]] },
  };
  const decision = evaluateFlag(flag, {});
  assert.equal(decision.ok, false);
  assert.equal(decision.reason, 'INVALID_WEIGHTS_FALLBACK');
  assert.equal(decision.errorCode, 'INVALID_WEIGHT_SUM');
  assert.equal(decision.variant, 'd');
});

test('cyclic $ref in targeting tree is intercepted and falls back', () => {
  const flag: FlagConfig = {
    type: 'boolean',
    defaultVariant: 'safe',
    variants: { safe: false, risky: true },
    targeting: { $ref: 'cycle-a' },
    refs: {
      'cycle-a': { $ref: 'cycle-b' },
      'cycle-b': { $ref: 'cycle-a' },
    },
  };
  const decision = evaluateFlag(flag, {});
  assert.equal(decision.ok, false);
  assert.equal(decision.reason, 'REF_CYCLE_FALLBACK');
  assert.equal(decision.errorCode, 'REF_CYCLE');
  assert.deepEqual(decision.cycle, ['cycle-a', 'cycle-b', 'cycle-a']);
  assert.equal(decision.variant, 'safe');
  assert.equal(decision.value, false);
});

test('missing $ref fragment falls back with REF_NOT_FOUND reason', () => {
  const flag: FlagConfig = {
    defaultVariant: 'safe',
    variants: { safe: 'ok' },
    targeting: { $ref: 'gone' },
  };
  const decision = evaluateFlag(flag, {});
  assert.equal(decision.reason, 'REF_NOT_FOUND_FALLBACK');
  assert.equal(decision.errorCode, 'REF_NOT_FOUND');
  assert.equal(decision.value, 'ok');
});

test('embedded fractional inside a targeting tree feeds strict type protection', () => {
  const flag: FlagConfig = {
    type: 'boolean',
    defaultVariant: 'off',
    variants: { on: 'wrong-type', off: false },
    targeting: {
      fractional: [{ var: 'targetingKey' }, ['on', 100], ['off', 0]],
    },
  };
  const decision = evaluateFlag(flag, { targetingKey: 'u' });
  assert.equal(decision.reason, 'TYPE_MISMATCH_FALLBACK');
  assert.equal(decision.variant, 'off');
  assert.equal(decision.value, false);
});

test('object and number type guards behave strictly', () => {
  assert.equal(matchesFlagType({ a: 1 }, 'object'), true);
  assert.equal(matchesFlagType([], 'object'), true);
  assert.equal(matchesFlagType(null, 'object'), false);
  assert.equal(matchesFlagType(Number.NaN, 'number'), false);
  assert.equal(matchesFlagType(42, 'number'), true);
  assert.equal(matchesFlagType('42', 'number'), false);

  const objectFlag: FlagConfig = {
    type: 'object',
    defaultVariant: 'base',
    variants: { base: { enabled: false }, feature: { enabled: true } },
    targetingRules: [{ when: { '==': [{ var: 'segment' }, 'beta'] }, variant: 'feature' }],
  };
  assert.deepEqual(evaluateFlag(objectFlag, { segment: 'beta' }).value, { enabled: true });
  const nullObjectFlag: FlagConfig = {
    type: 'object',
    defaultVariant: 'base',
    variants: { base: { ok: true }, broken: null },
    targetingRules: [{ when: { '==': [{ var: 'x' }, 1] }, variant: 'broken' }],
  };
  const decision = evaluateFlag(nullObjectFlag, { x: 1 });
  assert.equal(decision.reason, 'TYPE_MISMATCH_FALLBACK');
  assert.deepEqual(decision.value, { ok: true });
});

test('evaluateFlag never throws for malformed rules', () => {
  const flag: FlagConfig = {
    defaultVariant: 'd',
    variants: { d: 'default-value' },
    targeting: { unknownOperatorX: [1] } as never,
  };
  const decision = evaluateFlag(flag, {});
  assert.equal(decision.reason, 'EVALUATION_ERROR');
  assert.equal(decision.errorCode, 'RULE_EVALUATION_ERROR');
  assert.equal(decision.value, 'default-value');
});
