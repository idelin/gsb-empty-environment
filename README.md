企业园区网路由器与工业交换机使用 SCEP（RFC 8894）向注册机构（RA）申领与续签设备证书。缺乏双向 TLS 时，攻击者常重放历史 `PKCSReq`、将他人 PKCS#10 CSR 塞入自身事务 ID 实施跨密钥劫持、在 `GetCertInitial` 轮询伪造 Nonce，或持低权限旧证签署续签请求却在 CSR 填报核心网关 `CN`/`SAN` 越权冒领。为该 RA 宿主开发零第三方依赖的 C++17 SCEP 注册鉴权库，摘要与验签回调由调用方注入。

核心协议与防线：
1. **`pkiMessage` 与 SCEP 属性校验**：按严格 ASN.1 DER 解析签名包与 PKCS#10 CSR，提取 `transactionID`（`2.16.840.1.113733.1.9.7`）、`messageType`（`PKCSReq=19`/`CertRep=3`/`GetCertInitial=20`/`GetCert=21`/`GetCRL=22`）、`pkiStatus`、`failInfo`、`senderNonce`（16B）与 `recipientNonce`（16B）；拒绝非规范 DER、缺失、标签错配或重复属性。
2. **`transactionID` 绑定与 CSR 验签**：核验 CSR 自签名（POP），强制 `transactionID` 等于 CSR `SubjectPublicKeyInfo` DER 的 SHA-256 十六进制摘要；拦截 MD5/SHA-1 弱算法。
3. **双 Nonce 防重放**：`PKCSReq` 须带全新 16B `senderNonce` 且禁带 `recipientNonce`；`CertRep` 须回显请求 `senderNonce` 为 `recipientNonce` 并附新 `senderNonce`；`GetCertInitial` 仅放行 `PENDING` 态 `transactionID` 且公钥一致的轮询。
4. **首次注册与续签边界**：自签名首次注册须校验 CSR `challengePassword`（`1.2.840.113549.1.9.7`）并单次作废；旧证续签须核验旧证链有效未吊销、在续签窗内，且旧证与新 CSR 的 `Subject DN` 及 `SAN` 集合完全一致。

附带 CMake 构建定义与 C++17 单测，覆盖口令单次消费、旧证续签、`PENDING` 轮询、`transactionID` 失配、双 Nonce 重放与续签篡改 SAN 越权。

---

# scepauth — 零依赖 C++17 SCEP 注册鉴权库（RA 宿主侧）

`scepauth` 是面向企业园区路由器 / 工业交换机 RA 的 SCEP（RFC 8894）注册鉴权库。
它只使用 C++17 标准库完成严格 ASN.1/DER 解析、CMS `SignedData`/PKCS#10/
X.509 结构提取与全部协议策略判定；**摘要与验签通过调用方注入的回调完成**
（RA 可对接 OpenSSL、系统 Crypto 框架或 HSM/PKCS#11），因此库本身不链接任何
第三方加密库。

## 防线与需求映射

| 任务要求 | 实现位置 | 测试 |
| --- | --- | --- |
| 严格 DER 解析 `pkiMessage` 与 PKCS#10，提取 6 类 SCEP 属性，拒绝非规范 DER / 缺失 / 标签错配 / 重复属性 | `src/der.cpp`、`src/pki.cpp`、`src/csr.cpp`、`src/x509.cpp` | `test_pki_message_parsing_and_strictness` |
| `transactionID = SHA-256(CSR SubjectPublicKeyInfo DER)` 十六进制绑定；CSR POP 自签验证；拦截 MD5/SHA-1 | `ScepRaService::handleEnrollment`、`isWeakAlgorithmOid` | `test_transaction_id_binding` |
| PKCSReq 全新 16B `senderNonce`、禁带 `recipientNonce`、重放缓存；CertRep 回显/新 Nonce 校验；GetCertInitial 仅放行 PENDING 且公钥一致 | `NonceReplayCache`、`handleCertPoll`、`validateCertRepNonces` | `test_dual_nonce_replay`、`test_pending_poll_flow` |
| 首注册 `challengePassword` 校验并单次作废 | `ChallengeStore::consume` | `test_challenge_password_single_use` |
| 旧证续签：链验证、未吊销、续签窗、Subject DN 与 SAN 集合完全一致 | `verifyCertificateChain`、`processRenewal`、`DistinguishedName`、`SubjectAltName` | `test_renewal_happy_path`、`test_renewal_san_tamper`、`test_renewal_security_negatives` |
| CMake + C++17 单测覆盖六大场景 | `CMakeLists.txt`、`tests/` | `ctest` |

## 目录结构

- `include/scep/common.hpp` — 字节缓冲、hex、常量时间比较、错误码、回调契约。
- `include/scep/der.hpp` / `src/der.cpp` — 严格 DER 读写器、OID 编解码、X.509 时间。
- `include/scep/models.hpp` / `src/x509.cpp` / `src/csr.cpp` / `src/pki.cpp` — DN/SAN、X.509、PKCS#10 CSR、CMS SignedData 与 SCEP 属性模型和解析。
- `include/scep/service.hpp` / `src/service.cpp` — `ScepRaService`、Nonce 重放缓存、单次口令库、PENDING 事务表、旧证注册表、链/续签策略与决策。
- `tests/` — 自研 SHA-256 与密钥/验签替身、DER 夹具、9 个测试组（157 条断言）。
- `examples/smoke.cpp` — 公共 API 冒烟示例。

## 构建与测试

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或直接运行：./build/scep_auth_tests
./build/scep_smoke
```

仅需 C++17 编译器与 CMake ≥ 3.16；无第三方依赖、无网络需求。
在本机 macOS 上若 PATH 中的 `ar` 是失效的 xcode-select 占位 shim，
CMake 会自动选用 `/Library/Developer/CommandLineTools/usr/bin/ar`。

## RA 集成示例

```cpp
#include "scep/scep.hpp"

scep::CryptoCallbacks crypto;

// 摘要回调：按 OID 选择算法（至少支持 SHA-256 OID 2.16.840.1.101.3.4.2.1）。
crypto.digest = [](const std::string& oid, scep::ByteView data,
                    scep::Bytes& out) -> bool {
  // 例如 EVP_Digest(data.data(), data.size(), ..., EVP_sha256())
  return true;
};

// 验签回调：sigAlgOid 为签名算法 OID；signedData 是待验字节
// （CSR 的 CertificationRequestInfo / 证书 tbsCertificate /
//  CMS 中重标为 SET 的 signedAttrs）；spkiDer 为完整 SubjectPublicKeyInfo。
crypto.verify = [](const std::string& sigAlgOid, scep::ByteView signedData,
                    scep::ByteView signature, scep::ByteView spkiDer) -> bool {
  // 例如解析 SPKI -> EVP_PKEY -> EVP_DigestVerify*
  return true;
};

scep::RaConfig config;                 // nonce TTL、pending TTL、续签窗等
scep::ScepRaService ra(config, std::move(crypto));

ra.setClock([] { return std::time(nullptr); });  // 便于测试固定时钟
ra.addChallengePassword("provisioned-one-time-secret");
ra.addTrustAnchorDer(caRootCertDer);
ra.registerDeviceCertificateDer(oldDeviceCertDer /*revoked=false*/);

scep::Decision decision = ra.handlePkcsReq(rawPkiMessageDer);
if (!decision.accepted) {
  // decision.code 映射为 SCEP failInfo；decision.reason 供审计日志
} else if (decision.flow == scep::Decision::Flow::FirstEnrollment ||
           decision.flow == scep::Decision::Flow::Renewal) {
  // 构造 CertRep PENDING：
  //   recipientNonce = decision.responseRecipientNonce（回显请求 senderNonce）
  //   senderNonce    = decision.responseSenderNonce（RA 新生成的 16B）
  // RA 审批后调用 ra.issuePending(decision.transactionId, issuedCertDer);
}

// 轮询：
scep::Decision poll = ra.handleCertPoll(rawGetCertInitialDer);
// flow == CertPollPending -> 回 PENDING CertRep（使用 poll.responseSenderNonce）
// flow == CertPollIssued  -> poll.issuedCertificate 即签发证书
```

## 关键设计说明

- **严格 DER**：拒绝不定长长度、非最小长度/整数编码、TLV 越界、顶层尾随字节；
  所有结构按 ASN.1 定义逐字段消费并校验结束位置。
- **属性编码兼容**：RFC 8894 规定 `transactionID`/`messageType` 等可用
  `PrintableString` 文本编码，传统实现常用 `OCTET STRING`/`INTEGER`；
  解析器两种都接受并做十进制/十六进制校验，但 Nonce 必须是 16B `OCTET STRING`，
  已知 SCEP OID 重复出现一律拒绝。
- **CMS 签名输入**：验签使用 RFC 5652 的 signedAttrs SET 重编码字节，
  并校验 `content-type` 与 `message-digest`（摘要经注入回调复核）。
- **身份一致性**：DN 按 OID + 解码后 UTF-8 值做有序 RDN 规范化比较；
  SAN 按 `类型:规范化值` 做无序集合比较（DNS/邮箱小写、IP 规范化）。
  续签同时接受 `PKCSReq(19)` 携带已注册旧证签名（自动识别）与
  RFC 8894 `RenewalReq(17)` 显式续签。
- **状态可替换**：内置线程安全的内存 Nonce 缓存 / 口令库 / 事务表 / 证书注册表，
  宿主可在服务边界替换为持久化实现；吊销可通过注册表标志或注入
  `setRevocationChecker`（对接 CRL/OCSP）。
- **失败闭合**：回调缺失、未知关键算法、结构异常均返回明确 `ErrorCode`，
  不抛出跨越 API 边界（底层解析异常在服务入口被捕获并转换为 `Decision`）。
