# CMP PKIMessage 认证与事务裁决模块

无第三方依赖的 C++17 库，面向工业设备 / 电信网元的 RA/CA 宿主，解析并裁决
RFC 4210 与 RFC 9480 的 CMP `PKIMessage`。库只负责 DER 结构、协议策略和事务状态；
MAC/签名密码学运算通过宿主注入的 `ProtectionVerifier` 完成。

## 能力范围

- 严格 DER 解析：长度、标签、边界、嵌套深度、尾随数据、BIT STRING 未用位、
  INTEGER/OID/GeneralizedTime 规范性。
- 解码 `PKIHeader`、`PKIBody`、`PKIProtection`、`extraCerts`。
- 支持 `pvno` 2（cmp2000）和 3（cmp2021）。
- 校验 `sender` / `recipient` 的 GeneralName、`messageTime` 偏差窗口。
- 解码 `PasswordBasedMac` 的 `PBMParameter` 和 PKCS#5 `PBMAC1`/PBKDF2 参数。
- 对 MAC/签名调用注入回调；回调收到被保护的 `header || body` 精确 DER 字节。
- 策略拦截低迭代次数、弱/未知杂凑、未知保护算法和缺失保护字段。
- 状态机覆盖 `ir/ip`、`cr/cp`、`kur/kup` 到 `certConf` / `pkiConf`。
- 全程锁定 `transactionID`；每步入站 `recipNonce` 必须等于上一轮本端
  `senderNonce`。
- 核对 `certConf` 中每个 `CertStatus` 的 `certReqId` 与 `certHash`；支持 RFC
  9480 的显式 `hashAlg [0]`。
- 默认禁止 `implicitConfirm` 绕过显式确认阶段。
- 本地实现 SHA-1、SHA-224、SHA-256、SHA-384、SHA-512，用于证书确认哈希。

`certConf` body tag 使用 RFC 4210/9480 的 `[24]`，`pkiConf` 使用 `[19]`。

## 构建与测试

```bash
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

在仅有 Apple Command Line Tools、未设置 Xcode GUI 的环境中，CMake 会自动优先
使用 `/Library/Developer/CommandLineTools/usr/bin/ar`，避免 `/usr/bin/ar`
的 `xcrun` 包装器失败。

## 最小接入

```cpp
#include "cmp/cmp.hpp"

cmp::SessionConfig config;
config.localIdentity = cmp::GeneralName::dns("ca.example");
config.expectedPeer = cmp::GeneralName::dns("device-01.example");

config.policy.minimumIterationCount = 100000;
config.policy.minimumDigest = cmp::HashAlgorithm::Sha256;
config.policy.messageTimeSkew = std::chrono::seconds(120);
config.policy.allowImplicitConfirm = false; // 强制显式 certConf

config.verifyProtection = [](const cmp::ProtectionVerificationContext& ctx) {
    // 宿主使用自己的密码库验证：
    // ctx.mechanism: PasswordBasedMac / Pbmac1 / Signature
    // ctx.algorithm.oid + ctx.algorithm.parameters
    // ctx.passwordBasedMac / ctx.pbmac1: 已解码并已通过策略下限的结构
    // ctx.message.protectedContent: 被 MAC/签名的 header+body DER
    // ctx.message.protection: MAC 或签名值
    return myRaHostVerify(ctx);
};

cmp::CmpSession session(std::move(config));

// 客户端 ir/cr/kur 进站
cmp::AuthResult in = session.acceptInbound(derRequest);
if (!in) {
    // in.error.code 可用于审计/告警
}

// 宿主实际发出 ip/cp/kup/certConf/pkiConf 后，必须登记出站报文。
// 引擎会从此报文读取本端 senderNonce 和已签发证书。
cmp::AuthResult out = session.observeOutbound(derResponse);
```

典型显式确认链：

```text
acceptInbound(ir)           -> AwaitingResponse
observeOutbound(ip)         -> AwaitingCertificateConfirmation
acceptInbound(certConf)     -> AwaitingPkiConfirmation
observeOutbound(pkiConf)    -> Complete
```

`cr/cp` 与 `kur/kup` 使用相同状态链。若出站响应未包含证书（例如失败状态），
事务在该响应登记后完成。

## 安全策略

`SecurityPolicy` 的默认值是失败关闭（fail-closed）：

| 字段 | 默认值 | 作用 |
| --- | --- | --- |
| `requireProtection` | `true` | 缺失 `PKIProtection` 直接拒绝 |
| `minimumIterationCount` | `100000` | PBMParameter / PBMAC1 PBKDF2 下限 |
| `minimumDigest` | `SHA-256` | 拒绝 MD5、SHA-1、SHA-224 等降级 |
| `allowUnknownProtectionAlgorithms` | `false` | 未知 MAC/签名算法默认拒绝 |
| `allowUnknownDigestAlgorithms` | `false` | 未知杂凑 OID 默认拒绝 |
| `requireMessageTime` | `true` | 入站报文必须带时间 |
| `messageTimeSkew` | 300 秒 | 允许的本地时钟偏差 |
| `requireTransactionId` | `true` | 首报文及后续报文都必须携带 |
| `requireSenderNonce` | `true` | 入站必须带 `senderNonce` |
| `allowImplicitConfirm` | `false` | 拒绝客户端单方面跳过 `certConf` |

PBMAC1 的 PBKDF2 `prf` 缺省为 HMAC-SHA1；该缺省值会按弱杂凑策略拒绝。PBKDF2
仅接受 OCTET STRING salt。证书确认在 `CertStatus` 未带 `hashAlg` 时优先沿用
X.509 证书 `signatureAlgorithm` 中的杂凑，无法推导时使用
`certificateHashAlgorithm`（默认 SHA-256）。显式 `hashAlg` 与推导结果都受杂凑下限约束。

## 关键拒绝场景

- `TransactionIdMismatch`：首报文锁定后，任何入站/出站报文改变事务标识。
- `RecipNonceMismatch`：入站 `recipNonce` 与上一轮本端 `senderNonce` 非逐字节相等。
- `IterationCountBelowPolicy`：PBMParameter 或 PBMAC1 迭代次数低于策略。
- `WeakDigestAlgorithm`：SHA-1/MD5 等保护杂凑或证书确认杂凑低于下限。
- `MissingProtection` / `MissingProtectionAlgorithm`：保护字段或算法参数被剥离。
- `ImplicitConfirmForbidden`：策略禁止时客户端注入 `id-it-implicitConfirm`。
- `CertReqIdMismatch` / `CertHashMismatch`：`certConf` 不能绑定到已签发证书。
- `MissingCertificateConfirmation`：在必须显式确认时直接发送 `pkiConf` 或跳过阶段。

## 测试覆盖

`tests/test_cmp.cpp` 自带轻量 DER 构造器，不依赖第三方测试框架，覆盖：

- cmp2000 + PasswordBasedMac、cmp2021 + PBMAC1、cmp2021 + Ed25519 签名的完整链。
- `ir/ip`、`cr/cp`、`kur/kup`。
- 事务劫持、Nonce 失配、低迭代、弱杂凑、保护字段剥离、回调失败。
- 隐式确认注入、跳过 `certConf`、`certReqId` / `certHash` 失配。
- 身份与时钟窗口拒绝、DER 尾随数据和非零 BIT STRING 未用位。
- SHA-1/SHA-2 已知向量。
