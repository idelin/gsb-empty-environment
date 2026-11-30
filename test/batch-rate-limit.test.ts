import assert from 'node:assert/strict';
import { describe, it } from 'node:test';
import {
  buildSignedManifest,
  GateError,
  HmacManifestSigner,
  HmacManifestVerifier,
  PersistedQueryRegistry,
  SecurityGate,
  TokenBucket,
} from '../src/index.ts';
import {
  ACCOUNT_QUERY,
  ACCOUNT_QUERY_HASH,
  DEFAULT_REGISTRY,
  INT_QUERY,
  INT_QUERY_HASH,
} from './helpers.ts';

function gateWithClock(capacity: number, refillPerSecond: number): {
  gate: SecurityGate;
  bucket: TokenBucket;
  clock: { now: number; tick(ms: number): void };
} {
  const clock = {
    now: 1_000,
    tick(ms: number): void {
      this.now += ms;
    },
  };
  const bucket = new TokenBucket({
    capacity,
    refillPerSecond,
    now: () => clock.now,
  });
  const gate = new SecurityGate({
    registry: DEFAULT_REGISTRY,
    maxBatchEntries: 25,
    tokenBucket: bucket,
    complexityBudget: 1_000,
  });
  return { gate, bucket, clock };
}

function persistedAccountBatch(size: number): unknown[] {
  return Array.from({ length: size }, () => ({
    extensions: { persistedQuery: { version: 1, sha256Hash: ACCOUNT_QUERY_HASH } },
    variables: { id: 'acct-1' },
  }));
}

describe('批处理限流：禁止按 HTTP 请求数计 1 次', () => {
  it('100 条子查询共享同一令牌桶，按条目数整体计费', () => {
    const { gate, bucket } = gateWithClock(50, 0);
    assert.throws(
      () => gate.evaluate(persistedAccountBatch(100)),
      (error: unknown) =>
        error instanceof GateError &&
        error.code === 'BATCH_TOO_LARGE',
    );
    // 超量批次在校验阶段即拒绝，不得消耗任何令牌
    assert.equal(bucket.available, 50);
  });

 it('未超条目上限但令牌不足时整批原子拒绝（模拟批量 OTP 爆破）', () => {
    const { gate, bucket } = gateWithClock(10, 0);
    const batch = persistedAccountBatch(20);
    assert.throws(
      () => gate.evaluate(batch),
      (error: unknown) => error instanceof GateError && error.code === 'RATE_LIMITED',
    );
    assert.equal(bucket.available, 10, '拒绝时不得部分扣费');
  });

  it('令牌足够时按每条 1 令牌扣费，而非整批 1 令牌', () => {
    const { gate, bucket } = gateWithClock(20, 0);
    const decision = gate.evaluate(persistedAccountBatch(5));
    assert.equal(decision.totalTokenCost, 5);
    assert.equal(decision.entryCount, 5);
    assert.equal(bucket.available, 15);
  });

  it('单请求与批处理使用同一个桶：先消耗后限流', () => {
    const { gate, bucket } = gateWithClock(3, 0);
    gate.evaluate({
      extensions: { persistedQuery: { version: 1, sha256Hash: ACCOUNT_QUERY_HASH } },
      variables: { id: 'a' },
    });
    assert.equal(bucket.available, 2);
    assert.throws(
      () => gate.evaluate(persistedAccountBatch(3)),
      (error: unknown) => error.code === 'RATE_LIMITED',
    );
  });

  it('令牌桶按时间补充，补充量不超过容量', () => {
    const { bucket, clock } = gateWithClock(10, 2);
    clock.tick(2_000);
    assert.equal(bucket.available, 10);
    assert.ok(bucket.tryTake(8));
    clock.tick(500);
    assert.equal(bucket.available, 3);
  });

  it('拒绝空批处理数组与非对象/非数组请求体', () => {
    const { gate } = gateWithClock(10, 0);
    assert.throws(
      () => gate.evaluate([]),
      (error: unknown) => error instanceof GateError && error.code === 'BATCH_EMPTY',
    );
    assert.throws(
      () => gate.evaluate('not-json'),
      (error: unknown) => error.code === 'BAD_REQUEST',
    );
  });
});

describe('总复杂度预算', () => {
  it('批内各子查询复杂度累加，超预算整批拒绝', () => {
    const bucket = new TokenBucket({ capacity: 100, refillPerSecond: 0 });
    const gate = new SecurityGate({
      registry: DEFAULT_REGISTRY,
      maxBatchEntries: 25,
      tokenBucket: bucket,
      complexityBudget: 10,
    });
    // ACCOUNT_QUERY 含 4 个字段（account/id/email/roles）
    assert.throws(
      () => gate.evaluate(persistedAccountBatch(3)),
      (error: unknown) =>
        error instanceof GateError && error.code === 'COMPLEXITY_BUDGET_EXCEEDED',
    );
    const decision = gate.evaluate(persistedAccountBatch(2));
    assert.equal(decision.totalComplexity, 8);
  });

  it('清单预签名复杂度优先于解析估算', () => {
    const secret = 'budget-secret';
    const hmacManifest = buildSignedManifest(new HmacManifestSigner(secret, 'budget'), {
      keyId: 'budget',
      entries: [{ query: INT_QUERY, complexity: 50 }],
    });
    const registry = PersistedQueryRegistry.load(
      hmacManifest,
      new HmacManifestVerifier(secret, 'budget'),
    );
    const gate = new SecurityGate({
      registry,
      maxBatchEntries: 10,
      tokenBucket: new TokenBucket({ capacity: 100, refillPerSecond: 0 }),
      complexityBudget: 49,
    });
    assert.throws(
      () =>
        gate.evaluate({
          extensions: { persistedQuery: { version: 1, sha256Hash: INT_QUERY_HASH } },
        }),
      (error: unknown) => error.code === 'COMPLEXITY_BUDGET_EXCEEDED',
    );
    assert.equal(hmacManifest.entries[0].complexity, 50);
  });
});
