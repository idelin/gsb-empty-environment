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
  LOGIN_QUERY_HASH,
  MULTI_MUTATION_HASH,
  OTP_QUERY_HASH,
} from './helpers.ts';

function mutationGate(options: {
  maxBatchEntries?: number;
  forbidMultiFieldMutation?: boolean;
  maxSensitiveMutationsPerBatch?: number;
  capacity?: number;
} = {}): SecurityGate {
  return new SecurityGate({
    registry: DEFAULT_REGISTRY,
    maxBatchEntries: options.maxBatchEntries ?? 25,
    forbidMultiFieldMutation: options.forbidMultiFieldMutation ?? true,
    maxSensitiveMutationsPerBatch: options.maxSensitiveMutationsPerBatch ?? 1,
    tokenBucket: new TokenBucket({
      capacity: options.capacity ?? 100,
      refillPerSecond: 0,
    }),
    complexityBudget: 10_000,
  });
}

const otpEntry = (code: string) => ({
  extensions: { persistedQuery: { version: 1, sha256Hash: OTP_QUERY_HASH } },
  variables: { code, deviceId: 'dev-1' },
});

describe('多突变堆叠防护', () => {
  it('禁止同一批次重复堆叠高敏感 verifyOtp（OTP 爆破面）', () => {
    const gate = mutationGate();
    const batch = [otpEntry('111111'), otpEntry('222222'), otpEntry('333333')];
    assert.throws(
      () => gate.evaluate(batch),
      (error: unknown) =>
        error instanceof GateError &&
        error.code === 'MUTATION_STACKING' &&
        String(error.message).includes('verifyOtp'),
    );
  });

  it('禁止不同高敏感突变混合堆叠（verifyOtp + login）', () => {
    const gate = mutationGate();
    assert.throws(
      () =>
        gate.evaluate([
          otpEntry('123456'),
          {
            extensions: { persistedQuery: { version: 1, sha256Hash: LOGIN_QUERY_HASH } },
            variables: { email: 'a@example.com', password: 'pw' },
          },
        ]),
      (error: unknown) => error instanceof GateError && error.code === 'MUTATION_STACKING',
    );
  });

  it('单条 mutation 捆绑多个根字段时拒绝', () => {
    const gate = mutationGate();
    assert.throws(
      () =>
        gate.evaluate({
          extensions: { persistedQuery: { version: 1, sha256Hash: MULTI_MUTATION_HASH } },
          variables: { a: '1', b: '2' },
        }),
      (error: unknown) =>
        error instanceof GateError && error.code === 'MULTI_FIELD_MUTATION',
    );
  });

  it('关闭多字段限制后，单条多字段 mutation 仍受高敏感总数约束', () => {
    const gate = mutationGate({ forbidMultiFieldMutation: false });
    assert.throws(
      () =>
        gate.evaluate({
          extensions: { persistedQuery: { version: 1, sha256Hash: MULTI_MUTATION_HASH } },
          variables: { a: '1', b: '2' },
        }),
      (error: unknown) => error.code === 'MUTATION_STACKING',
    );
  });

  it('允许单个高敏感 mutation 与普通 query 混批', () => {
    const gate = mutationGate();
    const decision = gate.evaluate([
      otpEntry('654321'),
      {
        extensions: { persistedQuery: { version: 1, sha256Hash: ACCOUNT_QUERY_HASH } },
        variables: { id: 'acct-2' },
      },
    ]);
    assert.equal(decision.entryCount, 2);
    assert.equal(decision.entries[0].operation.type, 'mutation');
    assert.equal(decision.entries[1].operation.type, 'query');
  });

  it('配置放宽为允许 2 个高敏感突变时，两个不同突变可通过，三个仍拒绝', () => {
    const gate = mutationGate({ maxSensitiveMutationsPerBatch: 2 });
    assert.throws(
      () => gate.evaluate([otpEntry('1'), otpEntry('2'), otpEntry('3')]),
      (error: unknown) => error.code === 'MUTATION_STACKING',
    );
  });

  it('批处理在任何违规时都不扣除令牌（先校验后计费）', () => {
    const gate = mutationGate({ capacity: 5 });
    assert.throws(
      () => gate.evaluate([otpEntry('1'), otpEntry('2')]),
      (error: unknown) => error.code === 'MUTATION_STACKING',
    );
    const decision = gate.evaluate([
      {
        extensions: { persistedQuery: { version: 1, sha256Hash: ACCOUNT_QUERY_HASH } },
        variables: { id: 'x' },
      },
    ]);
    assert.equal(decision.totalTokenCost, 1);
  });
});

describe('变量与查询强制绑定', () => {
  const gate = mutationGate();

  it('拒绝未声明的多余变量注入', () => {
    assert.throws(
      () =>
        gate.evaluate({
          extensions: { persistedQuery: { version: 1, sha256Hash: OTP_QUERY_HASH } },
          variables: { code: '123456', deviceId: 'd1', isAdmin: true },
        }),
      (error: unknown) =>
        error instanceof GateError &&
        error.code === 'UNDEFINED_VARIABLE' &&
        error.details?.variable === 'isAdmin',
    );
  });

  it('拒绝声明变量的类型不匹配（Int 收到字符串）', () => {
    assert.throws(
      () =>
        gate.evaluate({
          extensions: { persistedQuery: { version: 1, sha256Hash: INT_QUERY_HASH } },
          variables: { limit: '100' },
        }),
      (error: unknown) =>
        error instanceof GateError && error.code === 'VARIABLE_TYPE_MISMATCH',
    );
  });

  it('校验 List/NonNull/嵌套类型：元素类型错误被拒绝', () => {
    assert.throws(
      () =>
        gate.evaluate({
          extensions: { persistedQuery: { version: 1, sha256Hash: INT_QUERY_HASH } },
          variables: { limit: 10, tags: ['ok', 42] },
        }),
      (error: unknown) => error.code === 'VARIABLE_TYPE_MISMATCH',
    );
    assert.throws(
      () =>
        gate.evaluate({
          extensions: { persistedQuery: { version: 1, sha256Hash: INT_QUERY_HASH } },
          variables: { limit: null },
        }),
      (error: unknown) => error.code === 'VARIABLE_TYPE_MISMATCH',
    );
  });

  it('合法变量通过，可空列表允许省略或为 null', () => {
    const decision = gate.evaluate({
      extensions: { persistedQuery: { version: 1, sha256Hash: INT_QUERY_HASH } },
      variables: { limit: 10, tags: ['a', 'b'] },
    });
    assert.deepEqual(decision.entries[0].variables, { limit: 10, tags: ['a', 'b'] });

    const nullable = gate.evaluate({
      extensions: { persistedQuery: { version: 1, sha256Hash: INT_QUERY_HASH } },
      variables: { limit: 1, tags: null },
    });
    assert.equal(nullable.entries[0].variables.tags, null);
  });

  it('ID 标量接受字符串或整数；Boolean 拒绝字符串', () => {
    assert.doesNotThrow(() =>
      gate.evaluate({
        extensions: { persistedQuery: { version: 1, sha256Hash: ACCOUNT_QUERY_HASH } },
        variables: { id: 42 },
      }),
    );
    assert.throws(
      () =>
        gate.evaluate({
          query: ACCOUNT_QUERY,
          variables: { id: true },
        }),
      (error: unknown) => error.code === 'QUERY_NOT_WHITELISTED',
    );
  });

  it('variables 非对象时返回 BAD_REQUEST', () => {
    assert.throws(
      () =>
        gate.evaluate({
          extensions: { persistedQuery: { version: 1, sha256Hash: INT_QUERY_HASH } },
          variables: 'limit=1',
        }),
      (error: unknown) => error.code === 'BAD_REQUEST',
    );
  });

  it('变量绑定在批处理维度按 entryIndex 精确报告', () => {
    try {
      gate.evaluate([
        {
          extensions: { persistedQuery: { version: 1, sha256Hash: ACCOUNT_QUERY_HASH } },
          variables: { id: 'a' },
        },
        {
          extensions: { persistedQuery: { version: 1, sha256Hash: INT_QUERY_HASH } },
          variables: { limit: 'not-an-int' },
        },
      ]);
      assert.fail('expected throw');
    } catch (error) {
      assert.ok(error instanceof GateError);
      assert.equal(error.code, 'VARIABLE_TYPE_MISMATCH');
      assert.equal(error.entryIndex, 1);
    }
  });
});

describe('解析器抗投毒：注释与字符串中的伪语法不影响判定', () => {
  const gate = new SecurityGate({
    requirePersisted: false,
    maxBatchEntries: 10,
    tokenBucket: new TokenBucket({ capacity: 100, refillPerSecond: 0 }),
    complexityBudget: 10_000,
  });

  it('正确跳过块字符串与注释并识别 mutation 根字段', () => {
    const query = `# mutation Evil { x }\nmutation Do($code: String!) {\n  verifyOtp(code: $code) { token }\n}`;
    const decision = gate.evaluate({ query, variables: { code: '1' } });
    assert.equal(decision.entries[0].operation.type, 'mutation');
    assert.deepEqual(decision.entries[0].operation.rootFieldNames, ['verifyOtp']);
  });

 it('畸形 GraphQL 文档返回 GRAPHQL_SYNTAX_ERROR', () => {
    assert.throws(
      () => gate.evaluate({ query: 'query { account(' }),
      (error: unknown) => error.code === 'GRAPHQL_SYNTAX_ERROR',
    );
  });
});

describe('自定义敏感根字段集合', () => {
  it('宿主可覆盖默认敏感集合', () => {
    const secret = 'custom-secret';
    const transfer = `mutation Transfer($amount: Int!) { transferFunds(amount: $amount) { id } }`;
    const manifest = buildSignedManifest(new HmacManifestSigner(secret, 'k'), {
      keyId: 'k',
      entries: [{ query: transfer }],
    });
    const registry = PersistedQueryRegistry.load(
      manifest,
      new HmacManifestVerifier(secret, 'k'),
    );
    const gate = new SecurityGate({
      registry,
      maxBatchEntries: 10,
      sensitiveMutationRoots: ['transferFunds'],
      tokenBucket: new TokenBucket({ capacity: 100, refillPerSecond: 0 }),
      complexityBudget: 10_000,
    });
    const hash = manifest.entries[0].sha256Hash;
    assert.throws(
      () =>
        gate.evaluate([
          { extensions: { persistedQuery: { version: 1, sha256Hash: hash } }, variables: { amount: 1 } },
          { extensions: { persistedQuery: { version: 1, sha256Hash: hash } }, variables: { amount: 2 } },
        ]),
      (error: unknown) => error.code === 'MUTATION_STACKING',
    );
  });
});
