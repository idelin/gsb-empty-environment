import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  evaluateRule,
  evaluateBoolean,
  getPath,
  RefRegistry,
  RefCycleError,
  RefNotFoundError,
  UnknownOperatorError,
  globalRefRegistry,
  registerRuleOperator,
  unregisterRuleOperator,
} from '../src/index.js';

const CONTEXT = {
  targetingKey: 'user-7',
  tenant: 'acme',
  env: 'production',
  client: { version: '2.1.0', platform: 'ios' },
  attrs: { plan: 'enterprise', region: 'cn-east', score: 87 },
  tags: ['beta', 'internal'],
  servers: [{ ip: '10.0.0.1' }, { ip: '192.168.1.10' }],
};

test('var resolves dotted, bracketed and default paths', () => {
  assert.equal(evaluateRule({ var: 'tenant' }, CONTEXT), 'acme');
  assert.equal(evaluateRule({ var: 'client.version' }, CONTEXT), '2.1.0');
  assert.equal(evaluateRule({ var: 'attrs.region' }, CONTEXT), 'cn-east');
  assert.equal(evaluateRule({ var: 'servers[1].ip' }, CONTEXT), '192.168.1.10');
  assert.equal(evaluateRule({ var: 'servers[0]["ip"]' }, CONTEXT), '10.0.0.1');
  assert.equal(evaluateRule({ var: ['missing.path', 'fallback'] }, CONTEXT), 'fallback');
  assert.equal(evaluateRule({ var: '' }, CONTEXT), CONTEXT);
  assert.equal(getPath(CONTEXT, 'attrs.score'), 87);
  assert.equal(getPath(CONTEXT, 'attrs.missing.deep'), undefined);
});

test('and / or implement JsonLogic return-value and short-circuit semantics', () => {
  assert.equal(evaluateRule({ and: [true, true, true] }, CONTEXT), true);
  assert.equal(evaluateRule({ and: [true, 0, 'x'] }, CONTEXT), 0);
  assert.equal(evaluateRule({ and: [false, { $ref: 'never-evaluated' }] }, CONTEXT, new RefRegistry()), false);
  assert.equal(evaluateRule({ or: [false, null, 'hit'] }, CONTEXT), 'hit');
  assert.equal(evaluateRule({ or: [0, '', false] }, CONTEXT), false);
  assert.equal(evaluateBoolean({ and: [{ '==': [{ var: 'tenant' }, 'acme'] }, true] }, CONTEXT), true);
});

test('not negates with JS truthiness', () => {
  assert.equal(evaluateRule({ '!': false }, {}), true);
  assert.equal(evaluateRule({ '!': { var: 'missing' } }, CONTEXT), true);
  assert.equal(evaluateRule({ '!': { '==': [{ var: 'env' }, 'staging'] } }, CONTEXT), true);
});

test('comparison operators (strict and loose) over nested attributes', () => {
  assert.equal(evaluateRule({ '==': [{ var: 'tenant' }, 'acme'] }, CONTEXT), true);
  assert.equal(evaluateRule({ '==': [{ var: 'attrs.score' }, 87] }, CONTEXT), true);
  assert.equal(evaluateRule({ '==': ['42', 42] }, {}), true);
  assert.equal(evaluateRule({ '===': ['42', 42] }, {}), false);
  assert.equal(evaluateRule({ '!=': [{ var: 'env' }, 'dev'] }, CONTEXT), true);
  assert.equal(evaluateRule({ '!==': [1, '1'] }, {}), true);
  assert.equal(evaluateRule({ '>': [{ var: 'attrs.score' }, 80] }, CONTEXT), true);
  assert.equal(evaluateRule({ '>=': [{ var: 'attrs.score' }, 87] }, CONTEXT), true);
  assert.equal(evaluateRule({ '<': [{ var: 'attrs.score' }, 100] }, CONTEXT), true);
  assert.equal(evaluateRule({ '<=': [99, 87] }, {}), false);
  assert.equal(evaluateRule({ '>': ['b', 'a'] }, {}), true);
});

test('in supports array membership, string substring and object keys', () => {
  assert.equal(evaluateRule({ in: [{ var: 'attrs.plan' }, ['free', 'pro', 'enterprise']] }, CONTEXT), true);
  assert.equal(evaluateRule({ in: ['beta', { var: 'tags' }] }, CONTEXT), true);
  assert.equal(evaluateRule({ in: ['ga', { var: 'tags' }] }, CONTEXT), false);
  assert.equal(evaluateRule({ in: ['192.168', '192.168.1.10'] }, {}), true);
  assert.equal(evaluateRule({ in: ['10.0', '192.168.1.10'] }, {}), false);
  assert.equal(evaluateRule({ in: ['plan', { var: 'obj' }] }, { obj: { plan: 'x' } }), true);
  assert.equal(evaluateRule({ in: ['missing', { var: 'obj' }] }, { obj: { plan: 'x' } }), false);
});

test('starts_with / ends_with evaluate nested var arguments', () => {
  assert.equal(evaluateRule({ starts_with: [{ var: 'servers[1].ip' }, '192.168'] }, CONTEXT), true);
  assert.equal(evaluateRule({ starts_with: [{ var: 'servers[0].ip' }, '192.168'] }, CONTEXT), false);
  assert.equal(evaluateRule({ ends_with: [{ var: 'client.platform' }, 'ios'] }, CONTEXT), true);
  assert.equal(evaluateRule({ ends_with: ['build-42', '-42'] }, {}), true);
  assert.equal(evaluateRule({ starts_with: [null, 'x'] }, {}), false);
  assert.equal(evaluateRule({ ends_with: ['x', { var: 'missing.path' }] }, {}), false);
});

test('nested if chains select branches and support branch-table form', () => {
  const chain = {
    if: [
      { '==': [{ var: 'env' }, 'dev'] },
      'dev-variant',
      {
        if: [
          { sem_ver: [{ var: 'client.version' }, '^', '2.0.0'] },
          'new-client',
          'legacy-client',
        ],
      },
    ],
  };
  assert.equal(evaluateRule(chain, CONTEXT), 'new-client');
  assert.equal(evaluateRule(chain, { env: 'production', client: { version: '1.9.0' } }), 'legacy-client');
  assert.equal(evaluateRule(chain, { env: 'dev' }), 'dev-variant');

  const branchTable = {
    if: [
      [
        [{ '==': [{ var: 'tier' }, 'gold'] }, 'gold-arm'],
        [{ '==': [{ var: 'tier' }, 'silver'] }, 'silver-arm'],
      ],
      'default-arm',
    ],
  };
  assert.equal(evaluateRule(branchTable, { tier: 'silver' }), 'silver-arm');
  assert.equal(evaluateRule(branchTable, { tier: 'bronze' }), 'default-arm');
});

test('full composite rule tree over multi-level context', () => {
  const rule = {
    and: [
      { '==': [{ var: 'tenant' }, 'acme'] },
      { '==': [{ var: 'env' }, 'production'] },
      { sem_ver: [{ var: 'client.version' }, '>=', '2.0.0'] },
      { in: [{ var: 'attrs.plan' }, ['enterprise', 'pro']] },
      { starts_with: [{ var: 'attrs.region' }, 'cn'] },
      { '>=': [{ var: 'attrs.score' }, 80] },
    ],
  };
  assert.equal(evaluateBoolean(rule, CONTEXT), true);
  assert.equal(evaluateBoolean(rule, { ...CONTEXT, attrs: { ...CONTEXT.attrs, region: 'us-east' } }), false);
  assert.equal(evaluateBoolean(rule, { ...CONTEXT, client: { version: '1.9.9' } }), false);
});

test('shared global $ref registry resolves fragments', () => {
  const registry = new RefRegistry();
  registry.register('tenant-acme', {
    and: [
      { '==': [{ var: 'tenant' }, 'acme'] },
      { '==': [{ var: 'env' }, 'production'] },
    ],
  });
  const rule = { if: [{ $ref: 'tenant-acme' }, 'acme-prod', 'other'] };
  assert.equal(evaluateRule(rule, CONTEXT, registry), 'acme-prod');
  assert.equal(evaluateRule(rule, { tenant: 'other', env: 'production' }, registry), 'other');

  // Plain fragment maps are accepted as well.
  const mapResult = evaluateRule({ $ref: 'greeting' }, { name: 'Ada' }, {
    greeting: { starts_with: [{ var: 'name' }, 'A'] },
  });
  assert.equal(mapResult, true);

  // The process-wide shared registry is the default.
  globalRefRegistry.register('test-shared-fragment', { var: 'sharedValue' });
  assert.equal(evaluateRule({ $ref: 'test-shared-fragment' }, { sharedValue: 42 }), 42);
});

test('$ref cycle detection intercepts self and mutual cycles without deadlock', () => {
  const selfCycle = new RefRegistry({ loop: { $ref: 'loop' } });
  assert.throws(
    () => evaluateRule({ $ref: 'loop' }, {}, selfCycle),
    (error: unknown) => {
      if (!(error instanceof RefCycleError)) {
        return false;
      }
      assert.deepEqual([...error.cycle], ['loop', 'loop']);
      assert.match(error.message, /Cyclic/);
      return true;
    },
  );

  const mutualCycle = new RefRegistry({
    a: { $ref: 'b' },
    b: { $ref: 'a' },
  });
  assert.throws(
    () => evaluateRule({ $ref: 'a' }, {}, mutualCycle),
    (error: unknown) => error instanceof RefCycleError && error.cycle.join('->') === 'a->b->a',
  );

  // A cycle hidden inside an unchosen `if` branch is lazily skipped.
  const lazy = new RefRegistry({ evil: { $ref: 'evil' } });
  const lazyRule = { if: [true, 'safe', { $ref: 'evil' }] };
  assert.equal(evaluateRule(lazyRule, {}, lazy), 'safe');
});

test('missing $ref fragment raises RefNotFoundError', () => {
  assert.throws(
    () => evaluateRule({ $ref: 'does-not-exist' }, {}, new RefRegistry()),
    RefNotFoundError,
  );
});

test('unknown operators and custom operator registration', () => {
  assert.throws(() => evaluateRule({ frobnicate: [1] }, {}), UnknownOperatorError);
  registerRuleOperator('double', (argument, _context, evaluate) => {
    const value = evaluate(Array.isArray(argument) ? argument[0] : argument);
    return Number(value) * 2;
  });
  try {
    assert.equal(evaluateRule({ double: [{ var: 'n' }] }, { n: 21 }), 42);
  } finally {
    unregisterRuleOperator('double');
  }
  assert.throws(() => evaluateRule({ double: [1] }, {}), UnknownOperatorError);
});
