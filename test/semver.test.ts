import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  compareSemVer,
  parseSemVer,
  satisfiesSemVer,
  semVerRule,
  SemVerError,
  evaluateRule,
} from '../src/index.js';

const SPEC_ORDER = [
  '1.0.0-alpha',
  '1.0.0-alpha.1',
  '1.0.0-alpha.beta',
  '1.0.0-beta',
  '1.0.0-beta.2',
  '1.0.0-beta.11',
  '1.0.0-rc.1',
  '1.0.0',
];

test('SemVer 2.0 canonical prerelease precedence sequence', () => {
  for (let index = 0; index < SPEC_ORDER.length - 1; index += 1) {
    assert.equal(
      compareSemVer(SPEC_ORDER[index], SPEC_ORDER[index + 1]),
      -1,
      `${SPEC_ORDER[index]} should be < ${SPEC_ORDER[index + 1]}`,
    );
    assert.equal(compareSemVer(SPEC_ORDER[index + 1], SPEC_ORDER[index]), 1);
  }
  const shuffled = [...SPEC_ORDER].reverse();
  const sorted = [...shuffled].sort(compareSemVer);
  assert.deepEqual(sorted, SPEC_ORDER);
});

test('numeric prerelease identifiers compare by value (beta.2 < beta.11)', () => {
  assert.equal(compareSemVer('1.0.0-beta.2', '1.0.0-beta.11'), -1);
  assert.equal(compareSemVer('1.0.0-beta.10', '1.0.0-beta.2'), 1);
  assert.equal(compareSemVer('1.0.0-alpha.9', '1.0.0-alpha.10'), -1);
});

test('core version comparison and build metadata indifference', () => {
  assert.equal(compareSemVer('1.2.3', '1.2.3'), 0);
  assert.equal(compareSemVer('1.2.3+build.42', '1.2.3+other'), 0);
  assert.equal(compareSemVer('1.2.3-beta+sha', '1.2.3-beta+build'), 0);
  assert.equal(compareSemVer('1.2.3', '1.2.4'), -1);
  assert.equal(compareSemVer('1.3.0', '1.2.9'), 1);
  assert.equal(compareSemVer('2.0.0', '1.99.99'), 1);
  // A stable release outranks the same core with a prerelease.
  assert.equal(compareSemVer('1.0.0', '1.0.0-rc.1'), 1);
});

test('parser accepts v-prefix and partial versions, rejects garbage', () => {
  assert.deepEqual(
    { major: parseSemVer('v1.2.3').major, minor: parseSemVer('v1.2.3').minor, patch: parseSemVer('v1.2.3').patch },
    { major: 1, minor: 2, patch: 3 },
  );
  assert.equal(parseSemVer('1.2').patch, 0);
  assert.equal(parseSemVer('1').minor, 0);
  assert.throws(() => parseSemVer('not-a-version'), SemVerError);
  assert.throws(() => parseSemVer('1.2.3-01'), SemVerError);
  assert.throws(() => satisfiesSemVer('1.0.0', '?', '1.0.0'), SemVerError);
});

test('equality and inequality operators', () => {
  assert.equal(satisfiesSemVer('1.2.3', '=', '1.2.3'), true);
  assert.equal(satisfiesSemVer('1.2.3+build', '=', '1.2.3'), true);
  assert.equal(satisfiesSemVer('1.2.4', '=', '1.2.3'), false);
  assert.equal(satisfiesSemVer('1.2.4', '==', '1.2.4'), true);
  assert.equal(satisfiesSemVer('1.2.4', '!=', '1.2.3'), true);
  assert.equal(satisfiesSemVer('1.2.3', '!=', '1.2.3'), false);
});

test('ordering operators with prereleases', () => {
  assert.equal(satisfiesSemVer('1.0.0-alpha', '<', '1.0.0'), true);
  assert.equal(satisfiesSemVer('1.0.0', '<=', '1.0.0'), true);
  assert.equal(satisfiesSemVer('1.0.0-rc.1', '>=', '1.0.0-alpha'), true);
  assert.equal(satisfiesSemVer('1.0.0-beta.11', '>', '1.0.0-beta.2'), true);
  assert.equal(satisfiesSemVer('0.9.9', '>=', '1.0.0'), false);
  assert.equal(satisfiesSemVer('2.0.0', '>', '1.9.9'), true);
  assert.equal(satisfiesSemVer('1.2.3', '<=', '1.2.3'), true);
  assert.equal(satisfiesSemVer('1.2.3', '<', '1.2.3'), false);
});

test('caret (^) ranges honor zero-major / zero-minor semantics', () => {
  // ^1.2.3 => [1.2.3, 2.0.0)
  assert.equal(satisfiesSemVer('1.2.3', '^', '1.2.3'), true);
  assert.equal(satisfiesSemVer('1.2.9', '^', '1.2.3'), true);
  assert.equal(satisfiesSemVer('1.9.9', '^', '1.2.3'), true);
  assert.equal(satisfiesSemVer('1.2.2', '^', '1.2.3'), false);
  assert.equal(satisfiesSemVer('2.0.0', '^', '1.2.3'), false);
  // ^0.2.3 => [0.2.3, 0.3.0)
  assert.equal(satisfiesSemVer('0.2.3', '^', '0.2.3'), true);
  assert.equal(satisfiesSemVer('0.2.9', '^', '0.2.3'), true);
  assert.equal(satisfiesSemVer('0.2.2', '^', '0.2.3'), false);
  assert.equal(satisfiesSemVer('0.3.0', '^', '0.2.3'), false);
  // ^0.0.3 => [0.0.3, 0.0.4)
  assert.equal(satisfiesSemVer('0.0.3', '^', '0.0.3'), true);
  assert.equal(satisfiesSemVer('0.0.4', '^', '0.0.3'), false);
  assert.equal(satisfiesSemVer('0.0.2', '^', '0.0.3'), false);
  // Partial bounds
  assert.equal(satisfiesSemVer('1.9.9', '^', '1.2'), true);
  assert.equal(satisfiesSemVer('2.0.0', '^', '1.2'), false);
  assert.equal(satisfiesSemVer('0.2.9', '^', '0.2'), true);
  assert.equal(satisfiesSemVer('0.3.0', '^', '0.2'), false);
  assert.equal(satisfiesSemVer('1.9.9', '^', '1'), true);
  assert.equal(satisfiesSemVer('0.9.9', '^', '1'), false);
});

test('tilde (~) ranges patch-level locking', () => {
  // ~1.2.3 => [1.2.3, 1.3.0)
  assert.equal(satisfiesSemVer('1.2.3', '~', '1.2.3'), true);
  assert.equal(satisfiesSemVer('1.2.9', '~', '1.2.3'), true);
  assert.equal(satisfiesSemVer('1.2.2', '~', '1.2.3'), false);
  assert.equal(satisfiesSemVer('1.3.0', '~', '1.2.3'), false);
  // ~1.2 => [1.2.0, 1.3.0)
  assert.equal(satisfiesSemVer('1.2.0', '~', '1.2'), true);
  assert.equal(satisfiesSemVer('1.2.99', '~', '1.2'), true);
  assert.equal(satisfiesSemVer('1.3.0', '~', '1.2'), false);
  // ~1 => [1.0.0, 2.0.0)
  assert.equal(satisfiesSemVer('1.0.0', '~', '1'), true);
  assert.equal(satisfiesSemVer('1.9.9', '~', '1'), true);
  assert.equal(satisfiesSemVer('2.0.0', '~', '1'), false);
});

test('sem_ver JsonLogic operator with nested context and both arg shapes', () => {
  const context = {
    client: { version: '1.4.2-beta.2' },
    tenant: 'acme',
  };
  const threeArg = { sem_ver: [{ var: 'client.version' }, '>=', '1.4.0'] };
  assert.equal(evaluateRule(threeArg, context), true);
  const prereleaseGate = { sem_ver: [{ var: 'client.version' }, '>', '1.4.2-beta.1'] };
  assert.equal(evaluateRule(prereleaseGate, context), true);
  const embedded = { sem_ver: [{ var: 'client.version' }, '^1.4.0'] };
  assert.equal(evaluateRule(embedded, context), true);
  const blocked = { sem_ver: [{ var: 'client.version' }, '~', '1.5.0'] };
  assert.equal(evaluateRule(blocked, context), false);

  assert.equal(semVerRule(['2.0.0', '^', '1.0.0']), false);
  assert.equal(semVerRule(['1.5.0', '>=1.4.0']), true);
  assert.throws(() => semVerRule(['1.0.0']), SemVerError);
});
