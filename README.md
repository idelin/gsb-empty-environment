# graphql-apq-batch-gate

零外部依赖的 TypeScript GraphQL 网关安全门禁库，仅使用 Node.js 内置模块
（`node:crypto`、`node:test`），离线可用。面向同时启用 **APQ（自动持久化查询）**
与 **JSON 数组批处理（Batching）** 的生产网关，封堵三类攻击面：

1. **APQ 缓存投毒 / 白名单绕过**：客户端在“注册阶段”提交查询体覆盖已有
   `sha256Hash`，或动态注册清单外查询。
2. **批处理限流绕过 / 批量 OTP 爆破**：一个 HTTP 请求携带上百条子查询，
   网关若按请求数只计 1 次限流则被打穿。
3. **多突变堆叠与变量注入**：重复高敏感 Mutation 堆叠、未声明的多余变量注入、
   变量类型伪造。

## 威胁模型与防护映射

| 攻击手法 | 防护组件 | 拒绝错误码 |
| --- | --- | --- |
| 空查询 / 无持久化扩展 | `apq.ts` | `APQ_EMPTY_QUERY` |
| 哈希格式畸形 / APQ 版本错误 | `apq.ts` | `APQ_HASH_MALFORMED` |
| `sha256Hash` 与查询原文不一致 | `hash.ts` + `apq.ts` | `APQ_HASH_MISMATCH` |
| 复用白名单哈希绑定恶意查询体（投毒覆盖） | `apq.ts` + 只读注册表 | `PERSISTED_QUERY_NOT_ALLOWED` |
| 动态注册清单外查询 | `manifest.ts` + `apq.ts` | `QUERY_NOT_WHITELISTED` |
| 清单被篡改 / 伪造签名 | `manifest.ts`（Ed25519 / HMAC） | `MANIFEST_SIGNATURE_INVALID` |
| 批处理超量条目 | `gate.ts` | `BATCH_TOO_LARGE` / `BATCH_EMPTY` |
| 百条子查询只扣 1 次令牌 | `token-bucket.ts`（按条目原子计费） | `RATE_LIMITED` |
| 批内总复杂度失控 | `gate.ts` | `COMPLEXITY_BUDGET_EXCEEDED` |
| 重复高敏感 Mutation 堆叠 | `gate.ts` | `MUTATION_STACKING` |
| 单条 Mutation 捆绑多个根字段 | `gate.ts` | `MULTI_FIELD_MUTATION` |
| 未声明的多余变量 | `variables.ts` | `UNDEFINED_VARIABLE` |
| 变量类型不匹配（Int/String/List/NonNull…） | `variables.ts` | `VARIABLE_TYPE_MISMATCH` |

## 模块结构

- `src/hash.ts` — SHA-256 摘要、严格 hex 校验、常量时间比较。
- `src/token-bucket.ts` — 统一令牌桶，支持注入时钟；扣费是原子的，余额不足不产生部分扣除。
- `src/graphql.ts` — 零依赖 GraphQL 词法/语法子集解析器，正确跳过注释、普通字符串与
  块字符串，提取操作类型、变量定义、根字段与字段计数（默认复杂度）。
- `src/variables.ts` — 变量与操作的强制绑定及运行时类型结构校验。
- `src/manifest.ts` — 预签名只读清单（Ed25519 或 HMAC-SHA256），规范化 JSON 签名、
  加载期验签、哈希一致性校验与深冻结；运行期不存在任何注册/覆盖写路径。
- `src/apq.ts` — APQ 扩展解析与查询解析：完整性校验 + 只读注册表查找。
- `src/gate.ts` — `SecurityGate` 门面：批处理展开、突变堆叠防护、复杂度预算、统一计费。
- `src/errors.ts` — 结构化 `GateError`（含 `code`、HTTP `status`、批内 `entryIndex`）。

## 快速开始

### 1. 离线构建并签名只读清单（部署期）

```ts
import {
  buildSignedManifest,
  Ed25519ManifestSigner,
  Ed25519ManifestVerifier,
  PersistedQueryRegistry,
  generateEd25519KeyPair,
} from './src/index.ts';

const pair = generateEd25519KeyPair();
const signer = new Ed25519ManifestSigner(pair.privateKey, 'gw-prod');

// 私钥只在构建期使用；网关进程只持有公钥验证器。
const manifest = buildSignedManifest(signer, {
  keyId: 'gw-prod',
  issuedAt: new Date().toISOString(),
  entries: [
    { query: 'mutation VerifyOtp($code: String!) { verifyOtp(code: $code) { token } }' },
    { query: 'query Me { me { id email } }', complexity: 5 },
  ],
});
```

### 2. 网关进程加载清单并配置门禁

```ts
import { SecurityGate, TokenBucket } from './src/index.ts';

const registry = PersistedQueryRegistry.load(
  manifest,
  new Ed25519ManifestVerifier(pair.publicKey, 'gw-prod'),
);

export const gate = new SecurityGate({
  registry,
  requirePersisted: true,                 // 严格白名单（默认）
  maxBatchEntries: 10,                    // 单批最多 10 条
  complexityBudget: 1000,                 // 批内总复杂度硬上限
  tokenBucket: new TokenBucket({ capacity: 100, refillPerSecond: 10 }),
  maxSensitiveMutationsPerBatch: 1,       // 每批最多 1 个高敏感 Mutation
  forbidMultiFieldMutation: true,         // 禁止单条 Mutation 多根字段
  sensitiveMutationRoots: ['verifyOtp', 'login', 'resetPassword'],
});
```

### 3. 在 HTTP 处理器中评估请求体

```ts
try {
  const decision = gate.evaluate(parsedJsonBody); // 对象或数组均可
  // 仅在 evaluate 通过后才转发到上游 GraphQL 执行器
  return forward(decision.entries);
} catch (error) {
  if (error instanceof GateError) {
    return respond(error.status, { code: error.code, message: error.message,
                                   entryIndex: error.entryIndex });
  }
  throw error;
}
```

## 关键安全语义

- **无运行期注册路径**：`PersistedQueryRegistry` 构造后即深冻结，内部映射的
  `set/clear/delete` 被显式禁用；APQ 请求携带查询体只能做身份证明，无法创建或改写映射。
- **哈希精确匹配**：声明哈希必须等于查询原文 SHA-256（hex 大小写不敏感、比较为常量时间）；
  命中白名单哈希但查询体不同一律按 `hash-override` 投毒拒绝。
- **批处理整体计费**：数组逐子查询展开，令牌成本 = 条目数 × 单条成本；
  所有校验先于扣费执行，任何子查询违规都不会产生部分扣费。
- **突变堆叠双闸**：同一高敏感根字段禁止在批内重复出现；高敏感 Mutation 总数受
  `maxSensitiveMutationsPerBatch` 约束；单条 Mutation 默认只允许一个根字段。
- **变量强绑定**：`variables` 中任何未在所选操作声明的键直接拒绝；
  已声明变量按 GraphQL 类型（含 `NonNull`/`List` 嵌套）做结构校验。
- **宽松模式**：显式传入 `requirePersisted: false` 且不提供注册表时允许原文查询，
  但 APQ 哈希完整性、变量绑定、批处理与突变防护仍然生效。

## 测试

```sh
npm test
```

测试基于 Node 内置 test runner（`node --experimental-strip-types --test`），
44 个用例覆盖：APQ 哈希完整性与缓存投毒、清单签名篡改、批处理限流绕过与
OTP 爆破场景、复杂度预算、多突变堆叠、变量注入与类型伪造、解析器注释/字符串抗投毒。
