# WebAuthn/Passkey 宿主核验引擎（零外部依赖）

面向无密码身份服务宿主的 TypeScript 原始二进制解码与策略核验引擎。仅依赖
Node.js 内置的 `node:crypto`，不引入任何 CBOR/COSE/WebAuthn 第三方库。

## 模块结构

- `src/cbor.ts` — RFC 8949 Core Deterministic Encoding 确定性 CBOR 解码/编码。
  硬拒绝非最短整数、重复映射键、不定长容器、CBOR tag、非规范浮点与尾部多余字节。
- `src/cose.ts` — COSE_Key（ES256/EdDSA/RS256）解码为冻结 `KeyObject`，
  含算法白名单、标签白名单与 IEEE P-1363 → DER 的 ES256 签名适配。
- `src/authenticatorData.ts` — 完整解析 `rpIdHash`、`UP/UV/BE/BS/AT/ED` 标志、
  大端 `signCount`、变长 `attestedCredentialData` 与 CBOR 扩展，保留位必须为 0。
- `src/clientData.ts` — 严格 `clientDataJSON` 解析与 base64url challenge 解码。
- `src/challengeStore.ts` — 单次消费 + TTL 的 challenge 存储（按 SHA-256 索引）。
- `src/attestation.ts` — `packed` 证明语句、X.509 有效期与 AAGUID 扩展核验。
- `src/webauthn.ts` — `WebAuthnVerifier` 注册/登录编排与全部策略判定。
- `src/errors.ts` — 带稳定 `code` 的错误类型，`CloneDetectedError` 携带冻结凭证。

## 关键安全策略

- 注册：`packed`（self/full）与 `none` 证明；`type` 精确匹配；`origin` 白名单；
  跨域 `crossOrigin/topOrigin` 必须命中 `(topOrigin, origin)` 绑定白名单；
  `rpIdHash === SHA-256(rpId)`；`BS=1` 要求 `BE=1`；算法白名单校验。
- 登录：以冻结 COSE 公钥验证 `authenticatorData || SHA-256(clientDataJSON)`；
  强制 `UP`、按策略强制 `UV`；`BE` 注册后不可变；断言不得携带 `AT` 凭证数据。
- 克隆风控：非备份凭证（`BE=0`）且任一计数器曾 `>0` 时，
  `newSignCount <= storedSignCount` 即判克隆，立即阻断并返回冻结凭证；
  多设备备份凭证（`BE=1`）按规范豁免计数器比较。
- challenge 在任何后续策略拒绝之前即被消费，杜绝重放与二次提交。

## 运行测试

```sh
npm test
```

测试使用 `node:crypto` 生成真实 ES256/EdDSA/RS256 密钥，并通过本机 `openssl`
构造带 AAGUID 扩展的真实 X.509 证明证书，覆盖合法与非法 CBOR 畸形、跨源钓鱼、
`BE/BS` 违例、`signCount` 回退冻结等场景。
