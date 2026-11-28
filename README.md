# DCAP Quote Verifier

一个可嵌入的 C++17 静态库，用于离线校验 Intel SGX/TDX DCAP
ECDSA-P256 Quote v3/v4。库只依赖 C++17 标准库，SHA-256 在库内实现，
不依赖 OpenSSL、Intel SGX SDK 或其他第三方库。

## 安全模型

`parse_quote()` 只做结构解析和 Quote 头部语义校验，不能作为准入依据。
网关必须调用 `verify_quote()`，它按以下顺序执行完整检查：

1. 严格解析 48 字节 Quote Header、384 字节 SGX Report Body 或
   584 字节 TDX 1.0 Report Body。
2. 校验版本、TEE 类型、Attestation Key 类型和 Intel QE Vendor ID。
3. 校验 `signature_data_len` 恰好覆盖到 Quote 末尾。
4. 严格解析 ECDSA AuthData，所有 `qe_auth_data` / `qe_cert_data`
   长度必须精确闭合，拒绝截断、越界和尾部走私字节。
5. 强制策略门禁：DEBUG、测量值白名单、预期 `report_data`、
   `TEE_TCB_SVN` / `ISV_SVN` 防回滚基线。
6. 校验 QE 报告绑定：
   `SHA-256(ecdsa_attestation_key || qe_auth_data)` 必须等于
   `qe_report_body.report_data[0:32]`，且高 32 字节必须全零。
7. 计算两个待验签摘要并调用注入的外部验签回调：
   - Quote 主体：`SHA-256(Header || ReportBody)`
   - QE 报告：`SHA-256(qe_report_body)`

任何结构、策略、绑定或回调失败都会产生结构化 `Diagnostic`，
并且 `VerificationResult::ok()` 返回 `false`。策略失败时不会调用
昂贵的签名验签回调。

## 目录

- `include/dcap/quote.hpp`：Quote 数据模型、策略、回调与验证 API
- `include/dcap/sha256.hpp`：可增量使用的 SHA-256
- `src/quote.cpp`：严格 Little-Endian 解析、策略与绑定校验
- `src/sha256.cpp`：零依赖 SHA-256 实现
- `tests/quote_tests.cpp`：自包含 Quote 构造器与端到端测试

## 使用示例

```cpp
#include "dcap/quote.hpp"

#include <vector>

dcap::QuotePolicy policy;
policy.expected_report_data = expected_nonce_or_public_key_hash;
policy.allowed_mr_td.push_back(expected_mr_td);
policy.minimum_tee_tcb_svn = minimum_tcb_svn;

dcap::Verifier verifier;
verifier.quote_signature =
    [](const dcap::QuoteSignatureInput& input) {
        // 使用 input.attestation_public_key (X || Y) 验证
        // input.signature (r || s) 对 input.digest 的 ECDSA-P256 签名。
        return verify_p256(
            input.digest,
            input.signature,
            input.attestation_public_key);
    };
verifier.qe_signature =
    [](const dcap::QeSignatureInput& input) {
        // 从 input.qe_cert_data_type / qe_cert_data 中解析 PCK 证书链，
        // 验证证书链后，用 PCK 公钥验证 input.signature 对 input.digest
        // 的 ECDSA-P256 签名。
        return verify_pck_signature(
            input.qe_cert_data_type,
            input.qe_cert_data,
            input.qe_cert_data_size,
            input.digest,
            input.signature);
    };

const std::vector<std::uint8_t> quote = load_quote();
const dcap::VerificationResult result =
    dcap::verify_quote(quote, policy, verifier);

if (!result.ok()) {
    for (const dcap::Diagnostic& diagnostic : result.diagnostics) {
        log_error(
            dcap::error_code_name(diagnostic.code),
            diagnostic.field,
            diagnostic.message,
            diagnostic.offset);
    }
    return false;
}
```

外部回调只负责 ECDSA-P256 验签和 PCK 证书链信任判断。库负责把攻击者
可能操纵的 Quote 字段、摘要、签名和证书数据以确定的结构交给回调，
并在回调前完成所有静态结构和策略门禁。

## 策略语义

- `expected_report_data` 必须配置；未配置直接拒绝。
- `allowed_mr_enclave` / `allowed_mr_td` 为空表示没有任何测量值获准，
  即 fail-closed。
- DEBUG 位没有策略开关，始终拒绝：
  SGX `attributes.flags & 0x02`、TDX `td_attributes & 0x01`、
  QE report `attributes.flags & 0x02`。
- `minimum_tee_tcb_svn` 按 16 个 TCB SVN 分量逐字节比较，每个分量都必须
  大于等于基线。
- `minimum_isv_svn` 用于 SGX Report Body 的 `isv_svn`；TDX 1.0 Report
  Body 不包含该字段。
- `version == 3` 只接受 `tee_type == 0x00000000`；
  `version == 4` 接受 `0x00000000` (SGX) 和 `0x00000081` (TDX 1.0)。
- Attestation Key 类型必须是 `2`，QE Vendor ID 必须逐字节等于
  `939a7233f79c4ca9940a0db3957f0607`。

## 字节布局

| 区域 | 大小 | 说明 |
| --- | ---: | --- |
| Quote Header | 48 | 小端整数 + 16 字节 QE Vendor ID + 16 字节 user data |
| SGX Report Body | 384 | `cpu_svn`, `attributes`, `mr_enclave`, `mr_signer`, `isv_*`, `report_data` |
| TDX 1.0 Report Body | 584 | `tee_tcb_svn`, SEAM/TD 属性、`mr_td`、4 个 RTMR、`report_data` |
| `signature_data_len` | 4 | 必须等于 Quote 剩余字节数 |
| ISV 签名 | 64 | ECDSA P-256 `r || s` |
| Attestation Key | 64 | P-256 公钥 `X || Y` |
| QE Report Body | 384 | SGX Report Body 格式 |
| QE 报告签名 | 64 | ECDSA P-256 `r || s` |
| `qe_auth_data_size` + data | 4 + N | 与 Attestation Key 共同参与绑定哈希 |
| `qe_cert_data_type` | 2 | 交给外部 PCK 证书链回调 |
| `qe_cert_data_size` + data | 4 + M | 必须精确结束 AuthData |

所有读取都使用显式小端字节拼接，不进行未对齐指针强转。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标 `dcap_quote` 和测试目标都启用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

测试覆盖合法 Quote v3 (SGX)、v4 (SGX/TDX) 全链验证、SHA-256 标准向量、
SGX/TDX/QE DEBUG 位、测量值白名单、`report_data` 不匹配、
Attestation Key 替换、`qe_auth_data` 篡改、QE `report_data` 高 32 字节
藏毒、伪造 QE Vendor ID、`signature_data_len` 尾部走私、嵌套 AuthData
边界越界/尾随、`TEE_TCB_SVN` / `ISV_SVN` 降级，以及验签回调缺失和拒绝。
