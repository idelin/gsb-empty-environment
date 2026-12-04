# krb_fast — Kerberos FAST (RFC 6113) 离线仲裁核验库

面向企业身份安全网关 / KDC 旁路审计 / 协议合规检查的**零外部依赖 C++17** 库。
它离线解析并仲裁 RFC 6113 定义的 Kerberos FAST（`PA-FX-FAST`，pa-type `136`）
预认证信封，对 DER 规范性、外层 `KDC-REQ-BODY` 与 `req-checksum` 的强绑定、
隧道内外层 `req-body` 的分裂视图、`nonce`/`KrbFastFinished` 完整性、加密类型降级
以及剥离 `PA-FX-FAST` 的降级包给出确定性裁决。

密码运算不绑定任何后端：库只依赖宿主注入的 `krb_fast::ICryptoEngine` 回调
（`KRB-FX-CF2`、AES-128/256-CTS-HMAC-SHA1-96 加解密、HMAC-SHA1-96 校验和）。
仓库附带一个仅用 C++17 标准库实现的参考后端 `krb_fast::SoftwareCrypto`
（SHA-1 / HMAC / AES / CBC-CS3-CTS / PRF+ / CF2），用于单元测试与集成示例；
生产网关可替换为 HSM / KMS / 经过 FIPS 验证的密码模块。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或直接运行：
./build/krb_fast_tests
```

- 静态库目标：`krb_fast`（公开头文件在 `include/krb_fast/`）。
- 测试目标：`krb_fast_tests`，自带极简注册式测试框架，**不依赖 gtest/OpenSSL**。
- 已知答案向量由 `tools/gen_crypto_vectors.js`（Node 内置 crypto）生成，
  覆盖 SHA-1、HMAC-SHA1 RFC 2202、FIPS-197 AES 块向量与 CBC-CS3 CTS 向量。
- 在 macOS 沙箱中若 `/usr/bin/ar` 是失效的 `xcode-select` shim，
  `CMakeLists.txt` 会自动回退到 `/Library/Developer/CommandLineTools/usr/bin/ar`。

当前测试规模：**56 个用例 / 400 项断言，全部通过**；ASan+UBSan 构建同样干净。

## 快速上手

```cpp
#include "krb_fast/krb_fast.hpp"

krb_fast::SoftwareCrypto crypto;          // 生产环境替换为宿主 ICryptoEngine

krb_fast::VerifyOptions opts;
opts.now_epoch_seconds = 1796371200;      // 固定时钟；0 表示使用系统时间
opts.finished_skew_seconds = 300;         // RFC 4120 默认 5 分钟偏差窗口
opts.enforce_fast = true;                 // FAST 强制策略：拦截剥离 136 的降级包

krb_fast::FastRequestMaterial req;
req.outer_kdc_req_der = outer_as_req_der; // 完整 AS-REQ/TGS-REQ（含 [APPLICATION 10/12]）
req.armor_ticket_key  = armor_key;        // 宿主从 Armor Ticket / 密钥库解析的 Armor Key
// 若信封 armor[2] 携带显式 subkey，库会自动执行
//   armor-key = CF2(subkey, "subkeyarmor", ticket-key, "ticketarmor")
// 宿主也可直接给 req.prederived_armor_key。

krb_fast::FastReplyMaterial rep;
rep.fast_reply_der    = pafx_fast_reply_der; // PA-FX-FAST-REPLY 的 pa-value DER
rep.ticket_der        = ticket_der;           // AS-REP 中 [APPLICATION 1] Ticket 完整 DER
rep.base_reply_key    = base_reply_key;       // strengthen 之前的 RFC 4120 reply key
rep.has_base_reply_key = true;

auto report = krb_fast::verifyFastExchange(crypto, req, rep, opts);
if (!report.ok) {
    for (const auto& f : report.failures)
        LOG_WARN() << f.message();          // 稳定错误码 + 阶段 + 细节
    // report.hasFailure(VerifyError::ReqChecksumMismatch) ...
}
// report.armor_key / report.reply_key 为派生密钥；report.fast_req/fast_response 为解析结果
```

也可分阶段调用 `verifyFastRequest()` 与 `verifyFastReply()`；
`containsFastPadata()` 可在不做完整仲裁时快速判定外层是否携带 `PA-FX-FAST`。

## 实现的协议面（RFC 6113 / RFC 4120 / RFC 3961 / RFC 3962）

### DER 严格解码（`src/der.cpp`）

- 严格最短长度：拒绝 indefinite length（`0x80`）、冗余长形式（如长度 5 编码为 `82 00 05`）、
  高 tag-number 前导零。
- 拒绝**构造型基本类型**：如 `OCTET STRING` 出现 `0x24`、`INTEGER` 出现 `0x22`、
  `GeneralString` 出现 `0x3B`、`BIT STRING` 出现 `0x23` 均报错。
- 顶层 / 每个 SEQUENCE 内容必须恰好消费完，**尾随脏字节**一律拒绝；截断、越界、
  非最小 `INTEGER` 两补码编码均抛 `krb_fast::DerError`（带 `DerErrorCode`）。
- 编码器全部产出规范 DER（最小长度、最小整数、显式上下文标签）。

### 解析的结构（`src/kerberos.cpp`）

- 外层 `KDC-REQ`（接受 `[APPLICATION 10] AS-REQ` / `[APPLICATION 12] TGS-REQ`
  包装或裸 `SEQUENCE`）：`pvno/msg-type/padata[2]/req-body[3]`。
- `KDC-REQ-BODY`：`kdc-options[0]`、`cname[1]`、`realm[2]`、`sname[3]`、
  `srealm[4]`、`from[5]/till[6]/rtime[7]`、`nonce[8]`、`etype[10]`；
  **保留 `req-body` 完整 `30 ...` TLV 字节 `raw_der`**，即 `req-checksum` 的绑定对象。
- `PA-FX-FAST-REQUEST`：同时兼容任务描述的直接 `SEQUENCE{ armor[0], req-checksum[1],
  enc-fast-req[2] }` 与 RFC 线上 CHOICE 形态 `[0] armored-data { KrbFastArmoredReq ... }`
  （真实 Windows/Samba 抓包为后者，见测试 `verifier_legal_direct_sequence_wire_form`）。
- `PA-FX-FAST-ARMOR`：`armor-type[0]`、`armor-value[1]`、可选 `armor-key[2]`。
- `Checksum{cksumtype[0], checksum[1]}`、`EncryptedData{etype[0], kvno[1]? , cipher[2]}`、
  `PA-DATA{pa-type[0], pa-value[1]}`、`PrincipalName`、`EncryptionKey`、`Ticket`。
- 解密后的 `KrbFastReq{ fast-options[0], padata[1], req-body[2] }` 与
  `KrbFastResponse{ padata[0], strengthen-key[1]?, finished[2]?, nonce[3] }`、
  `KrbFastFinished{ timestamp[0] KerberosTime, usec[1], crealm[2], cname[3],
  ticket-checksum[4] }`。
- `PA-FX-FAST-REPLY` CHOICE：`[0] armor-data` 或 `[1] enc-fast-rep`。
- KerberosTime（`YYYYMMDDHHMMSSZ`）解析为 Unix 秒并做合法性校验。

### 密钥链与 Key Usage

| 用途 | Key Usage | 数据 / 密钥 | 实现位置 |
| --- | --- | --- | --- |
| `req-checksum` | `50` `FAST_REQ_CHKSUM` | HMAC-SHA1-96(armor-key, u32be(50) ‖ **外层 KDC-REQ-BODY 完整 DER**)，cksumtype 15/16 | `verifier.cpp` |
| `enc-fast-req` | `51` `FAST_ENC_REQ` | AES-17/18 CTS-HMAC-SHA1-96 密封 `KrbFastReq` DER | 回调 `aesEncrypt` |
| `enc-fast-rep` | `52` `FAST_ENC_REP` | AES-17/18 密封 `KrbFastResponse` DER | 回调 `aesDecrypt` |
| `KrbFastFinished.ticket-checksum` | `53` `FAST_FINISHED` | HMAC-SHA1-96(armor-key, u32be(53) ‖ Ticket DER) | `verifier.cpp` |
| Armor 通道密钥派生 | CF2 §5.1 | `CF2(armor_subkey, "subkeyarmor", armor_ticket_key, "ticketarmor")` | 回调 `cf2` |
| Reply 密钥强化 | CF2 §5.1 | `CF2(strengthen-key, "strengthenkey", base-reply-key, "replykey")` | 回调 `cf2` |

`KRB-FX-CF2` 按 RFC 6113 §5.1 实现为
`random-to-key(PRF+(K1,p1) XOR PRF+(K2,p2))`，其中 `PRF+(K,info)` 以**单字节计数器**
`1‖info, 2‖info, …` 迭代 Kerberos PRF（参考后端对 AES 键使用 HMAC-SHA1），
AES 的 `random-to-key` 为恒等映射。CF2/PRF+ 向量已用 Node OpenSSL 独立生成并在
`test_crypto_vectors.cpp` 中逐字节比对。

### 仲裁流水线（`verifyFastExchange`）

1. 严格解析外层 KDC-REQ；定位 `pa-type=136`。缺失时：`enforce_fast=true` 裁决
   `FAST_STRIPPED_DOWNGRADE`（直接拦截剥离回退），否则 `FAST_ENVELOPE_MISSING`。
2. 严格解析 `PA-FX-FAST-REQUEST`；由宿主 Armor Key 与信封内显式 subkey 经 CF2
   派生 `armor-key`（或使用宿主预置通道密钥）。
3. 用 usage `50` 重算 `req-checksum`，与信封 MAC **恒定时间比较**，覆盖字节严格为
   外层 `KDC-REQ-BODY` 完整 DER —— 外层 `cname/sname/realm/etype/nonce` 任一篡改即
   `REQ_CHECKSUM_MISMATCH`。
4. 用 usage `51` 解密 `enc-fast-req` 并严格解析 `KrbFastReq`（密文/MAC 失败→
   `ENC_FAST_REQ_DECRYPT_FAILED`）。
5. 内层 `etype` 列表命中策略禁单（默认 `{1,2,3,23,24}`，即 DES 与 RC4-HMAC/EXP）
   → `WEAK_ETYPE_IN_INNER_BODY`。
6. 内外层 `req-body` 的 `nonce/cname/realm/srealm/sname/etype 集合` 一致性交叉校验
   → `INNER_OUTER_BODY_SPLIT`（分裂视图）。
7. 解析 `PA-FX-FAST-REPLY` 的 `enc-fast-rep`，usage `52` 解密并解析
   `KrbFastResponse`。
8. `KrbFastResponse.nonce[3]` 必须等于外层 `KDC-REQ-BODY.nonce[8]`（RFC 6113 注释
   “Nonce from the client request”），否则 `NONCE_MISMATCH`。
9. `KrbFastFinished` 时间戳与宿主时钟偏差超过窗口（默认 300s）→
   `FINISHED_TIMESTAMP_SKEW`；`crealm/cname` 与请求不符 → `FINISHED_IDENTITY_MISMATCH`。
10. 用 usage `53` 对宿主提供的 **Ticket 完整 DER** 重算 `ticket-checksum` 并恒定时间
    比对 → `TICKET_CHECKSUM_MISMATCH`（伪造 finished / 票据不匹配）。
11. 结合 `strengthen-key` 与宿主提供的基础 reply key 经 CF2 派生 `reply-key`
    （`REPLY_KEY_DERIVATION_FAILED` / `REPLY_KEY_MATERIAL_MISSING`）。

所有协议/畸形输入都不会让顶层 API 抛异常：错误收敛进 `VerificationReport.failures`，
每条 `Failure` 含稳定 `VerifyError` 码、阶段名与细节。

## 测试覆盖矩阵（`tests/`）

| 用例文件 | 覆盖 |
| --- | --- |
| `test_der.cpp` | 规范整数/长度编码、最短长度、indefinite、尾随脏字节、截断、构造型基本类型（OCTET/INTEGER/GeneralString）、非最小 INTEGER、恒定时间比较、标签包装 |
| `test_crypto_vectors.cpp` | SHA-1/HMAC-SHA1/AES FIPS/CTS 独立向量、CTS 全长度往返、usage 隔离、seal/open 与篡改、CF2/PRF+ 独立向量 |
| `test_asn1.cpp` | 全部结构编解码往返、可选 kvno、KDC-REQ 包装与 padata 提取、KDC-REP/TGS-REP 中 FAST 回复与 Ticket 提取、两种 PA-FX 请求形态、KerberosTime、Ticket `[APPLICATION 1]`、畸形拒绝 |
| `test_verifier.cpp` | 合法请求/回复全链路与派生密钥、直接 SEQUENCE 形态、分阶段 API、宿主预置密钥；外层 cname/sname/etype 篡改；内层 RC4/DES 分裂降级；内层 cname 分裂；伪造 ticket-checksum；时间戳越窗；票据不匹配；回复密文篡改；nonce 不一致；剥离 FAST 拦截；仅 FX-COOKIE 拦截；垃圾/截断输入不崩溃；策略可配置 |

运行 `node tools/gen_crypto_vectors.js` 可重新打印密码已知答案向量。

## 宿主集成要点

- **密钥来源由宿主负责**：网关需通过 Armor Ticket（机器账户 TGT / AP-REQ armor）
  解析出 Armor Key；若使用 AP-REQ 式隐式 armor，还需从 PA-TGS-REQ 的
  Authenticator subkey 得到每会话子密钥。库只消费注入的 `Key{etype,material}`。
- **密码后端替换**：实现 `krb_fast::ICryptoEngine` 四个方法即可对接 OpenSSL /
  CommonCrypto / 硬件密码机；回调必须自己保证恒定时间 MAC 比较与正确的 Kerberos
  帧格式（参考 `SoftwareCrypto`）。
- **时钟与票据**：`VerifyOptions.now_epoch_seconds` 应由网关可信时钟注入；
  `FastReplyMaterial.ticket_der` 必须是 AS-REP/TGS-REP 中 Ticket 字段的完整
  `[APPLICATION 1]` TLV（可用 `extractTicketDerFromKdcRep()` 提取）。
- **策略**：`enforce_fast` 对应“域强制 Armoring / Fail-unarmored”姿态；
  `forbidden_etypes` 可按组织策略调整；`check_body_consistency` 对 hide-client-names
  等合法内层改写场景可关闭。
- 库为静态库 + 公开头文件，无第三方依赖，可直接嵌入网关进程或随 SDK 分发；
  `cmake --install` 会安装头文件与 `libkrb_fast.a`。

## 边界与非目标

- 本库是**离线核验/仲裁**组件，不实现 KDC、不发起网络协议、不做口令字符串转换
  （string-to-key/PBKDF2）；这些由宿主密码引擎/身份系统负责。
- 参考 `SoftwareCrypto` 面向测试与示例，未做侧信道防护审计；生产部署请使用宿主注入的
   vetted 密码实现。
- 仅仲裁 etype 17/18 的 AES FAST 通道与 15/16 校验和；DES/RC4 作为被策略拒绝的
  降级类型处理，不提供其加密实现。
