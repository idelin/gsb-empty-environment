# tpmattest — TPM 2.0 PCR 事件日志离线核验库

面向机密计算 / 可信启动远程证明服务的可嵌入 C++17 静态库。接收终端上报的
TPM 2.0 PCR Quote 与原始 TCG PC Client Crypto Agile 事件日志（`TCG_PCR_EVENT2`），
在证明服务器侧离线重放完整度量链并与已验签的 Quote PCR 集合逐一比对，
阻断日志篡改、局部度量欺骗与多银行摘要不一致。

## 特性

- 零外部依赖：内置纯 C++17 的 FIPS 180-4 SHA-256 与 SHA-384 实现。
- 严格解析首条传统规范头事件（`TCG_PCR_EVENT` + `TCG_EfiSpecIDEventStruct`）：
  校验 `Spec ID Event03` 签名、平台类、版本、`UintnSize=2`、算法表
  （仅接受 `TPM_ALG_SHA256=0x000B` / `TPM_ALG_SHA384=0x000C`）及摘要长度，
  拦截未知算法、重复算法、长度不匹配、空算法表与整数/边界溢出。
- 顺序解析 `TCG_PCR_EVENT2`（PCRIndex、EventType、`TPML_DIGEST_VALUES`、
  EventSize、Event），强制 `PCRIndex ∈ [0,23]`、摘要数与活跃银行严格一致、
  事件不得越界，并识别尾部悬空字节与日志截断。
- 特殊事件按 TCG 语义处理：
  - `EV_NO_ACTION`：识别 `StartupLocality`，以 `0x00` / `0x03` 预置 PCR[0]，
    不执行 extend；拒绝置后伪造、重复与非法 locality 值。
  - `EV_SEPARATOR`：仅接受 `0x00000000` / `0xFFFFFFFF` 四字节值，拒绝双分离符
    与摘要不等于 `Hash(分离符值)` 的伪造记录，再执行 extend。
  - 其余事件：对策略要求的明文校验类型（默认含 `EV_EFI_VARIABLE_DRIVER_CONFIG`、
    `EV_IPL`、`EV_IPL_PARTITION_DATA`、`EV_EFI_PLATFORM_FIRMWARE_BLOB(_2)`）
    校核 `digest == Hash(event 明文)`，随后按
    `PCR_new = Hash(PCR_old || digest)` 同步重放所有活跃银行。
- 以常量时间比较将重放结果与 Quote PCR 银行比对，检测日志截断、
  SHA-256 通过但 SHA-384 被注入伪造事件的多银行不一致，以及缺失/多余银行。

## 目录结构

- `include/tpmattest/sha256.h`、`include/tpmattest/sha384.h`：哈希接口。
- `include/tpmattest/event_log.h`：日志核验公开 API、错误码与策略结构。
- `src/`：库实现（构建为静态库 `libtpmattest.a`）。
- `tests/`：自包含单元测试、日志构造器与 OpenSSL 交叉校验小程序。

## 构建与测试

要求 C++17 编译器，编译选项固定为
`-std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion -Werror`，零告警。

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

产物为静态库 `build/libtpmattest.a`，测试可执行文件 `build/tpmattest_tests`。

## 使用示例

```cpp
#include "tpmattest/event_log.h"

tpmattest::EventLogVerifier verifier;
tpmattest::VerifyError error =
    verifier.parse(raw_event_log, tpmattest::ReplayPolicy::defaultPolicy());
if (error != tpmattest::VerifyError::kOk) {
    // tpmattest::toString(error) 给出具体拒绝原因
    return;
}

// quote_banks 来自已完成签名验证的 TPM2 Quote。
error = verifier.verifyAgainstQuote(quote_banks);
if (error != tpmattest::VerifyError::kOk) {
    // 度量链与 Quote 不一致：拒绝本次证明
}
```

`ReplayPolicy` 可调整需要明文摘要校核的事件类型集合，并可通过
`strict_separator_digest` 放宽对分离符摘要的强校验（默认开启）。

## 安全边界

本库只负责事件日志重放与 PCR 比对，不验证 Quote 本身的 TPM 签名、AK 证书链
或 nonce 新鲜度；调用方须先完成这些校验，再将 Quote 中的 PCR 银行传入
`verifyAgainstQuote`。
