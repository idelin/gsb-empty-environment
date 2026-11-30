import assert from 'node:assert/strict';
import { describe, it } from 'node:test';
import {
  buildSignedManifest,
  Ed25519ManifestSigner,
  Ed25519ManifestVerifier,
  GateError,
  HmacManifestSigner,
  HmacManifestVerifier,
  PersistedQueryRegistry,
  SecurityGate,
  TokenBucket,
  extractPersistedQuery,
  generateEd25519KeyPair,
  resolveQuery,
  sha256Hex,
} from '../src/index.ts';
import {
  ACCOUNT_QUERY,
  ACCOUNT_QUERY_HASH,
  DEFAULT_MANIFEST,
  DEFAULT_REGISTRY,
  OTP_QUERY,
  OTP_QUERY_HASH,
  VERIFIER,
} from './helpers.ts';

function strictGate(registry = DEFAULT_REGISTRY): SecurityGate {
  return new SecurityGate({
    registry,
    maxBatchEntries: 10,
    tokenBucket: new TokenBucket({ capacity: 100, refillPerSecond: 0 }),
    complexityBudget: 10_000,
  });
}

const malicious = `mutation Evil { resetPassword(code: "000000") { ok } }`;

describe('APQ 哈希完整性', () => {
  it('接受仅哈希请求并从只读清单取回查询原文', () => {
    const decision = strictGate().evaluate({
      extensions: { persistedQuery: { version: 1, sha256Hash: OTP_QUERY_HASH } },
      variables: { code: '123456', deviceId: 'dev-1' },
    });
    assert.equal(decision.entryCount, 1);
    assert.equal(decision.entries[0].query, OTP_QUERY);
    assert.equal(decision.entries[0].fromRegistry, true);
  });

  it('拒绝空查询且无 persistedQuery 扩展', () => {
    assert.throws(
      () => strictGate().evaluate({ query: '   ' }),
      (error: unknown) => error instanceof GateError && error.code === 'APQ_EMPTY_QUERY',
    );
  });

  it('拒绝哈希与查询原文 SHA-256 不匹配', () => {
    assert.throws(
      () =>
        strictGate().evaluate({
          query: OTP_QUERY,
          extensions: {
            persistedQuery: { version: 1, sha256Hash: sha256Hex('unregistered-body') },
          },
        }),
      (error: unknown) => error instanceof GateError && error.code === 'APQ_HASH_MISMATCH',
    );
  });

  it('拒绝畸形哈希（非 64 位 hex）与错误版本号', () => {
    assert.throws(
      () =>
        extractPersistedQuery(
          { persistedQuery: { version: 1, sha256Hash: 'deadbeef' } },
          0,
        ),
      (error: unknown) => error instanceof GateError && error.code === 'APQ_HASH_MALFORMED',
    );
    assert.throws(
      () =>
        extractPersistedQuery(
          { persistedQuery: { version: 2, sha256Hash: OTP_QUERY_HASH } },
          0,
        ),
      (error: unknown) => error instanceof GateError && error.code === 'APQ_HASH_MALFORMED',
    );
  });

  it('大写哈希被规范化后仍可精确匹配', () => {
    const decision = strictGate().evaluate({
      extensions: {
        persistedQuery: { version: 1, sha256Hash: OTP_QUERY_HASH.toUpperCase() },
      },
    });
    assert.equal(decision.entries[0].sha256Hash, OTP_QUERY_HASH);
  });
});

describe('APQ 缓存投毒防护', () => {
  it('拒绝动态注册：哈希匹配但查询不在签名清单', () => {
    assert.throws(
      () =>
        strictGate().evaluate({
          query: malicious,
          extensions: {
            persistedQuery: { version: 1, sha256Hash: sha256Hex(malicious) },
          },
        }),
      (error: unknown) =>
        error instanceof GateError &&
        error.code === 'QUERY_NOT_WHITELISTED' &&
        error.details?.reason === 'dynamic-registration',
    );
  });

  it('拒绝覆盖已有哈希：攻击者复用 OTP 哈希却提交恶意查询体（投毒）', () => {
    assert.throws(
      () =>
        strictGate().evaluate({
          query: malicious,
          extensions: {
            persistedQuery: { version: 1, sha256Hash: OTP_QUERY_HASH },
          },
        }),
      (error: unknown) =>
        error instanceof GateError &&
        error.code === 'PERSISTED_QUERY_NOT_ALLOWED' &&
        error.details?.reason === 'hash-override',
    );
  });

  it('resolveQuery 直接暴露 hash-override 拒绝原因，且不修改注册表', () => {
    const registry = PersistedQueryRegistry.load(DEFAULT_MANIFEST, VERIFIER);
    assert.throws(
      () =>
        resolveQuery({
          query: malicious,
          extensions: {
            persistedQuery: { version: 1, sha256Hash: sha256Hex(OTP_QUERY) },
          },
          registry,
          requirePersisted: true,
          entryIndex: 0,
        }),
      (error: unknown) =>
        error instanceof GateError &&
        error.code === 'PERSISTED_QUERY_NOT_ALLOWED' &&
        error.details?.reason === 'hash-override',
    );
    // 投毒失败后原始映射保持不变
    assert.equal(registry.get(OTP_QUERY_HASH)?.query, OTP_QUERY);
  });

  it('严格模式拒绝一切原文查询（即使无 APQ 扩展）', () => {
    assert.throws(
      () => strictGate().evaluate({ query: ACCOUNT_QUERY }),
      (error: unknown) => error instanceof GateError && error.code === 'QUERY_NOT_WHITELISTED',
    );
  });

  it('清单内查询随附正确哈希与原文时通过（身份证明而非注册）', () => {
    const decision = strictGate().evaluate({
      query: ACCOUNT_QUERY,
      extensions: { persistedQuery: { version: 1, sha256Hash: ACCOUNT_QUERY_HASH } },
      variables: { id: 'acct-9' },
    });
    assert.equal(decision.entries[0].fromRegistry, true);
  });

  it('未知哈希的仅哈希请求被拒绝，绝不自动注册', () => {
    assert.throws(
      () =>
        strictGate().evaluate({
          extensions: { persistedQuery: { version: 1, sha256Hash: sha256Hex('not registered') } },
        }),
      (error: unknown) =>
        error instanceof GateError && error.code === 'PERSISTED_QUERY_NOT_ALLOWED',
    );
  });

  it('注册表不提供任何运行期写入/修改入口', () => {
    const registry = DEFAULT_REGISTRY;
    const internalMap = (
      registry as unknown as { byHash: Map<string, unknown> }
    ).byHash;
    assert.equal(Object.isFrozen(internalMap), true);
    assert.throws(() => {
      internalMap.set('x', {});
    }, TypeError);
    assert.equal(Object.isFrozen(registry.manifest), true);
    assert.equal(Object.isFrozen(registry.manifest.entries), true);
    assert.equal(registry.size, DEFAULT_MANIFEST.entries.length);
  });
});

describe('预签名清单验签', () => {
  it('篡改 entries 中任一查询体即验签失败', () => {
    const tampered = structuredClone(DEFAULT_MANIFEST);
    tampered.entries[0].query = `query Tampered { forbiddenField }`;
    assert.throws(
      () => PersistedQueryRegistry.load(tampered, VERIFIER),
      (error: unknown) =>
        error instanceof GateError &&
        (error.code === 'MANIFEST_SIGNATURE_INVALID' || error.code === 'MANIFEST_INVALID'),
    );
  });

  it('篡改签名本身即验签失败', () => {
    const tampered = structuredClone(DEFAULT_MANIFEST);
    const original = tampered.signature;
    tampered.signature = original.endsWith('A')
      ? `${original.slice(0, -1)}B`
      : `${original.slice(0, -1)}A`;
    assert.notEqual(tampered.signature, original);
    assert.throws(
      () => PersistedQueryRegistry.load(tampered, VERIFIER),
      (error: unknown) => error.code === 'MANIFEST_SIGNATURE_INVALID',
    );
  });

  it('清单条目哈希与查询体不一致直接拒绝', () => {
    const tampered = structuredClone(DEFAULT_MANIFEST);
    tampered.entries[1].sha256Hash = sha256Hex('different body');
    assert.throws(
      () => PersistedQueryRegistry.load(tampered, VERIFIER),
      (error: unknown) => error.code === 'MANIFEST_INVALID',
    );
  });

  it('Ed25519 与 HMAC 两种算法都可签发并验证', () => {
    const pair = generateEd25519KeyPair();
    const edSigner = new Ed25519ManifestSigner(pair.privateKey, 'k1');
    const edVerifier = new Ed25519ManifestVerifier(pair.publicKey, 'k1');
    const edManifest = buildSignedManifest(edSigner, { entries: [{ query: OTP_QUERY }] });
    assert.equal(PersistedQueryRegistry.load(edManifest, edVerifier).size, 1);

    const secret = Buffer.from('unit-test-secret');
    const hmacSigner = new HmacManifestSigner(secret, 'k2');
    const hmacVerifier = new HmacManifestVerifier(secret, 'k2');
    const hmacManifest = buildSignedManifest(hmacSigner, { entries: [{ query: OTP_QUERY }] });
    assert.equal(PersistedQueryRegistry.load(hmacManifest, hmacVerifier).size, 1);

    // 交叉验证必须失败
    assert.throws(
      () => PersistedQueryRegistry.load(hmacManifest, edVerifier),
      (error: unknown) => error.code === 'MANIFEST_SIGNATURE_INVALID',
    );
  });

  it('keyId 不匹配时拒绝加载', () => {
    const pair = generateEd25519KeyPair();
    const manifest = buildSignedManifest(new Ed25519ManifestSigner(pair.privateKey, 'a'), {
      keyId: 'a',
      entries: [{ query: OTP_QUERY }],
    });
    const wrongVerifier = new Ed25519ManifestVerifier(pair.publicKey, 'b');
    assert.throws(
      () => PersistedQueryRegistry.load(manifest, wrongVerifier),
      (error: unknown) => error.code === 'MANIFEST_SIGNATURE_INVALID',
    );
  });
});

describe('宽松模式（显式 requirePersisted:false，无注册表）', () => {
  const looseGate = new SecurityGate({
    requirePersisted: false,
    maxBatchEntries: 10,
    tokenBucket: new TokenBucket({ capacity: 100, refillPerSecond: 0 }),
    complexityBudget: 10_000,
  });

  it('允许原文查询，但 APQ 哈希仍必须精确匹配', () => {
    assert.equal(
      looseGate.evaluate({ query: ACCOUNT_QUERY }).entries[0].fromRegistry,
      false,
    );
    assert.throws(
      () =>
        looseGate.evaluate({
          query: ACCOUNT_QUERY,
          extensions: { persistedQuery: { version: 1, sha256Hash: OTP_QUERY_HASH } },
        }),
      (error: unknown) => error instanceof GateError && error.code === 'APQ_HASH_MISMATCH',
    );
  });

  it('无注册表时仅哈希查找不可用', () => {
    assert.throws(
      () =>
        resolveQuery({
          query: undefined,
          extensions: { persistedQuery: { version: 1, sha256Hash: OTP_QUERY_HASH } },
          registry: undefined,
          requirePersisted: false,
          entryIndex: 0,
        }),
      (error: unknown) => error.code === 'PERSISTED_QUERY_NOT_ALLOWED',
    );
  });
});
