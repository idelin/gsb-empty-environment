# cmc_verify — 无外部依赖的 CMC (RFC 5272) 安全控制校验库

面向 PKI 注册机构（RA）宿主嵌入的 C++17 静态库，核验 CMC（Certificate
Management over CMS，RFC 5272 / RFC 6402）全功能 `PKIData` 请求与
`PKIResponse` 响应中的安全控制属性与持有证明（POP）链接。库内自行实现
严格 DER 定长解码、SHA-256 与 HMAC-SHA-256，不依赖 OpenSSL 或任何第三方
库；附带 CMake 构建、CTest 单元测试、CLI 与 RA 嵌入示例。

## 校验目标与安全模型

库解析 `controlSequence`（CMS `Attribute` 序列）中的下列控制（OID 以
RFC 5272/6402 模块为准，基弧 `1.3.6.1.5.5.7.7`）：

| 控制 | OID | 值语法 | 处理 |
| --- | --- | --- | --- |
| `id-cmc-transactionId` | `1.3.6.1.5.5.7.7.5` | `INTEGER`（规范 DER） | 事务关联 + 防重放键 |
| `id-cmc-senderNonce` | `1.3.6.1.5.5.7.7.6` | `OCTET STRING` | 防重放键、响应回显基准 |
| `id-cmc-recipientNonce` | `1.3.6.1.5.5.7.7.7` | `OCTET STRING` | 必须等于请求 `senderNonce` |
| `id-cmc-regInfo` | `1.3.6.1.5.5.7.7.18` | 任意控制值（保留原始 TLV） | 识别、去重、保留 |
| `id-cmc-popLinkRandom` | `1.3.6.1.5.5.7.7.22` | `OCTET STRING`（随机数 R） | POP 链接输入 |
| `id-cmc-popLinkWitnessV2` | `1.3.6.1.5.5.7.7.33` | `PopLinkWitnessV2` | 公钥绑定见证校验 |
| `id-cmc-identityProofV2` | `1.3.6.1.5.5.7.7.34` | `IdentityProofV2` | 共享注册密钥身份证明 |

此外识别 `id-cmc-popLinkWitness`（`.23`，V1）等其它控制并原样保留，重复
OID 一律拒绝。

### 密码学校验画像

共享注册密钥 `S`（UTF-8）先按 RFC 5272 §6.2.1 的密钥派生步骤计算
`K = SHA-256(S)`。算法套件被固定为 `id-sha256`
（`2.16.840.1.101.3.4.2.1`）+ `id-hmacWithSHA256`
（`1.2.840.113549.2.9`）；出现 SHA-1/HMAC-SHA1 或任何未知 AlgId 即按
算法降级拒绝。

- **identityProofV2**（对齐 RFC 5272 原文公式）：
  `proof = HMAC-SHA256(K, reqSequenceTlv)`，其中 `reqSequenceTlv` 是
  `PKIData.reqSequence` 字段在报文里的**完整 DER TLV**（含 `SEQUENCE`
  标签与长度），即 RFC 所要求的 “encoded exactly as it appears … including
  the sequence type and length”。该字段覆盖证书申请（PKCS#10
  `TaggedCertificationRequest` / CRMF）及其 `SubjectPublicKeyInfo`。
- **popLinkWitnessV2（本任务要求的 RA 绑定画像）**：RFC 5272 §6.3.1.1
  给出了“共享密钥派生 MAC 密钥 + 对随机数 R 计算 MAC”的 V2 骨架；本库按
  任务要求把证书申请公钥纳入见证输入，使外层身份材料与内层申请公钥不可
  拆换：
  `witness = HMAC-SHA256(K, R || SPKI_TLV)`，其中 `R` 是
  `popLinkRandom` 的 OCTET STRING 内容，`SPKI_TLV` 是从申请中提取的
  完整 `SubjectPublicKeyInfo` DER TLV。

两个 MAC 均以恒定时间比较。任一不匹配分别返回
`IDENTITY_PROOF_MISMATCH` / `POP_LINK_WITNESS_MISMATCH`。

### 防重放与响应关联

- `ReplayTable` 是线程安全的一次性表，键为
  `(canonical transactionId INTEGER content, senderNonce bytes)`；
  密码学校验全部通过后才 `checkAndRecord`，重复键返回 `REPLAY_DETECTED`，
  密码学失败不消耗重放槽位。可选 TTL（注入毫秒时钟）惰性清理。
- `verifyResponse(request, response)` 严格核对：
  响应 `transactionId` 与请求一致（`TRANSACTION_ID_MISMATCH`），且响应
  `recipientNonce` 逐字节等于请求 `senderNonce`
  （`RECIPIENT_NONCE_MISMATCH`），缺失控制返回 `MISSING_CONTROL`，从而
  阻断跨事务响应混淆。

> 边界说明：本库聚焦 CMC 控制层的共享密钥身份证明与 POP 链接；完整
> CMS `SignedData` 的非对称签名/证书链校验由 RA 宿主在接入处完成（库
> 提供 `extractCmcContent()` 可从 CMS ContentInfo/SignedData 中取出
> `PKIData`/`PKIResponse` 的 eContent）。库不实现 RSA/ECDSA 等非对称
> 算法，符合“无外部依赖、自实现 DER 与 HMAC-SHA-256”的范围。

## 严格 DER 规则

`cmc_verify::der::Reader` 对每个 TLV 强制执行：

- 仅接受 DER 定长编码；长度首字节 `0x80`（BER 不定长）直接
  `INDEFINITE_LENGTH` 拒绝；
- 长形式长度不得有前导零、单字节长形式值 `<0x80` 必须用短形式
  （`NON_MINIMAL_LENGTH`）；
- 声明长度不得超出剩余缓冲（`LENGTH_OUT_OF_BOUNDS` / `TRUNCATED`）；
- 顶层消息解析后不得有尾随字节（`TRAILING_BYTES`）；
- `INTEGER` 事务号做最小编码校验（`NON_CANONICAL_INTEGER`）；
- OID 按 base-128 严格解码，拒绝非最小弧与截断；
- 控制集合中同一 OID 出现多次即 `DUPLICATE_CONTROL`；
- 每个控制的 `Attribute.values` SET 必须非空且恰好含一个值，V2 结构
  必须恰为两个 `AlgorithmIdentifier` 加一个 `OCTET STRING`。

## 目录结构

```
include/cmc_verify/   公共头：common/der/sha256/hmac/oid/cmc/cmc_build/replay/verifier
src/                  上述模块实现（纯 C++17 标准库）
tests/                自研极简测试框架 + 31 个用例 + Node 独立预言机夹具
tests/fixtures/       gen_fixtures.mjs 生成的 DER 向量与 fixture_vectors.hpp
scripts/gen_fixtures.mjs
tools/cmc_tool.cpp    命令行：dump / verify-request / verify-response / unwrap
examples/ra_verify_example.cpp  RA 嵌入最小示例
CMakeLists.txt        静态库 cmc_verify + cmc_tests + cmc_tool + cmc_example + CTest
```

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（Apple clang / GCC / Clang 均可），
无第三方依赖：

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或直接运行：./build/cmc_tests
```

CMake 构建 `cmc_verify` 静态库、`cmc_tests`（CTest 用例
`cmc_unit_tests`）、`cmc_tool` 与 `cmc_example`，并注册
`cmc_cli_smoke`（用夹具驱动 CLI 的接受/拒绝路径）。

本仓库已在 macOS（Apple clang 21，C++17）与自带 CMake 4.2 下验证。
无头工具链中若 `/usr/bin/ar`、`/usr/bin/ranlib` 是 xcode-select 桩而真实
归档器位于 `/Library/Developer/CommandLineTools/usr/bin`，`CMakeLists.txt`
会在该路径存在时自动重定向 `CMAKE_AR/CMAKE_RANLIB`。

### 重新生成独立测试向量（可选）

测试夹具由 Node.js `crypto`（OpenSSL）以**独立的 DER 构建器与
HMAC/SHA-256 实现**生成，包含真实 P-256 签名的 PKCS#10 CSR，用作 C++
实现的交叉预言机：

```bash
node scripts/gen_fixtures.mjs
```

生成 `tests/fixtures/*.der` 与 `tests/fixtures/fixture_vectors.hpp`
（期望值常量）。`tests/test_fixtures.cpp` 与 CLI 冒烟直接消费这些文件。
密码学实现另含 SHA-256 FIPS 向量与 RFC 4231 HMAC-SHA-256 已知答案。

## 命令行

```bash
KEY='cmc-fixture-shared-secret-2026'   # 或使用 tests/fixtures/fixture_key.txt
./build/cmc_tool dump tests/fixtures/request_valid.der
./build/cmc_tool verify-request \
    --der tests/fixtures/request_valid.der --key "$KEY"
./build/cmc_tool verify-response \
    --request tests/fixtures/request_valid.der \
    --response tests/fixtures/response_valid.der --key "$KEY"
./build/cmc_tool unwrap cms_signed_request.der out.pkidata.der
```

退出码：`0` 校验通过；`1` 校验失败（篡改/重放/关联不符等）；`2` 用法、
IO 或 DER 解析错误。

## 库 API 速览

```cpp
#include "cmc_verify/cmc.hpp"
#include "cmc_verify/replay.hpp"
#include "cmc_verify/verifier.hpp"

using namespace cmc_verify;

ReplayTable replay;  // RA 宿主长期持有、跨线程共享
RequestPolicy policy;
policy.sharedSecret = "RA 与客户端带外共享的注册密钥";  // 按 UTF-8 使用
policy.replayTable = &replay;

VerifyReport req = verifyRequestBytes(pkiDataDer, policy);
if (!req.ok) { /* req.code / req.message() */ }

Result<CmcMessage> response = parsePkiResponse(pkiResponseDer);
if (response.ok) {
  VerifyReport corr = verifyResponse(*requestMessage, *response);
}
```

也可分步使用 `parsePkiData()`、`computeIdentityProofV2()`、
`computePopLinkWitnessV2()`、`extractCmcContent()`、`extractPkcs10Spki()`
等公开函数；构造合法报文可使用 `cmc_verify::build::*`
（`src/cmc_build.cpp` 的声明在 `include/cmc_verify/cmc_build.hpp`）。
完整嵌入示例见 `examples/ra_verify_example.cpp`。

## 测试覆盖（正常签发 + 篡改阻断）

31 个单测覆盖：

- 密码学 KAT：SHA-256 空/`abc`/双块长输入与流式分块；RFC 4231
  HMAC-SHA-256 向量；与 Node/OpenSSL 独立向量逐字节一致。
- DER 严格性：规范长度编码、嵌套 TLV 视图、不定长、非最小长度、越界、
  截断、尾随字节、非规范 INTEGER、OID 标准字节与往返、畸形 OID。
- 正常路径：库构造的完整 `PKIData`（6 个控制 + 真实结构 P-256 SPKI）
  与匹配 `PKIResponse` 全链路验证通过；Node 独立夹具（含真实 CSR 签名、
  CMS SignedData 信封）验证通过。
- 篡改阻断：identityProof 翻字节/错误密钥；popLinkWitness 与
  identityProof 互相掉包；内层公钥替换（POP 层独立检出）；SHA-1/
  HMAC-SHA1/未知 OID 算法降级；缺少必需控制；重复控制 OID；不定长/越界/
  尾随长度编码；重复 `(transactionId, senderNonce)` 重放；同事务不同
  nonce 放行；8 线程 ×200 次同键仅 1 次入账；响应 nonce 回显错误；
  transactionId 不符；跨事务响应混淆；响应缺 recipientNonce；CMS 信封
  解包往返与垃圾输入。

`cmake --build build` 无警告（`-Wall -Wextra -Wpedantic`），并在
ASan+UBSan 构建下全部用例通过。

## 规范参考

- RFC 5272 *Certificate Management over CMS (CMC): Structures*（OID、
  `PKIData`/`PKIResponse`、§6.2 identityProofV2、§6.3.1 popLinkWitnessV2、
  §6.6 transactionId/nonce）
- RFC 6402（更新 ASN.1 模块与 OID 表）、RFC 5274（合规要求）
- RFC 2104 / RFC 4231（HMAC）、FIPS 180-4（SHA-256）、RFC 5652（CMS
  Attribute/ContentInfo/SignedData）、RFC 2986（PKCS#10）
