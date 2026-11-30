# TCG PFP 2.0 Remote Attestation Verifier

零第三方依赖的 C++17 静态库，用于静态核验 TCG PC Client Platform Firmware Profile 2.0 Crypto-Agile 二进制事件日志，并重放 TPM 2.0 `PCR[0..7]` SHA-256 扩展链。

## 组件

- `include/tcg_attestation/attestation_verifier.h`：公共类型、状态码和验证接口。
- `src/attestation_verifier.cpp`：`Spec ID Event03`、`TCG_PCR_EVENT2`、PCR 策略和 UEFI 镜像加载事件核验。
- `src/sha256.cpp`：独立实现的 FIPS 180-4 SHA-256。
- `tests/attestation_verifier_test.cpp`：无第三方测试框架的二进制事件日志安全用例。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标为 `tcg_attestation`，测试目标为 `attestation_verifier_test`。两个目标均使用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

如果系统的 `/usr/bin/ar` 被损坏的 `xcode-select` 状态拦截，可在 CMake 配置阶段显式指定真实归档器：

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

## 公共接口

```cpp
using Sha256Digest = std::array<uint8_t, 32>;
using PcrSnapshot = std::array<Sha256Digest, 8>;
using TrustedDigestList = std::vector<Sha256Digest>;

VerificationResult verify_pfp2_event_log(
    const Bytes& event_log,
    const PcrSnapshot& hardware_pcrs,
    const TrustedDigestList& trusted_efi_digests
);
```

`VerificationResult::status` 为 `VerificationStatus::Success` 表示通过；否则返回机器可读状态码、事件序号、字节偏移、PCR 编号和诊断信息。

## 核验语义

- 首条记录必须是 PCR 0 `EV_NO_ACTION` 传统 `TCG_PCR_EVENT`，其 20 字节摘要必须全零。
- `Spec ID Event03` 必须使用精确 16 字节签名、版本 2.0、`uintnSize == 2`。
- 强制声明 `TPM_ALG_SHA256`，并支持规范尺寸的 SHA-1 和 SHA-384；重复算法、错误摘要尺寸和 vendor 越界均被拒绝。
- 每条 `TCG_PCR_EVENT2` 的摘要算法集合必须与 `Spec ID Event03` 完全一致，摘要内不得重复算法。
- 所有长度和偏移均执行 32/64 位回绕与输入边界检查；输入必须被完整消费，尾部隐藏字节返回 `EVENTLOG_TAIL_SMUGGLING`。
- PCR 从 32 字节全零开始，对所有 `PCRIndex <= 7` 且非 `EV_NO_ACTION` 的事件执行：

```text
PCR[idx] = SHA256(PCR[idx] || event_digest)
```

- `EV_NO_ACTION` 绝不参与扩展；重放结果逐字节比对硬件 `PCR[0..7]`，失配返回 `PCR_REPLAY_MISMATCH`。
- `PCR[0..7]` 每个 PCR 必须恰好有一次 `EV_SEPARATOR`，其事件载荷必须是小端 `0x00000000`，且摘要必须等于 `SHA256(Event)`。
- PCR 2/4 中的 UEFI Boot Services Driver/Application 必须满足 `UEFI_IMAGE_LOAD_EVENT` 边界，即 `32 + LengthOfDevicePath <= EventSize`。
- PCR 2/4 的驱动或应用不得出现在对应分隔符之后；其 SHA-256 测量摘要必须命中调用方白名单。

## 测试覆盖

测试直接构造 TCG 二进制记录，覆盖合法完整日志、PCR 2 驱动与 PCR 4 应用、Crypto-Agile 三算法日志、PCR 重放失配、尾部夹带、`EV_NO_ACTION` 不扩展、分隔符缺失/重复/错误载荷/摘要篡改、分隔符后驱动加载、未授权驱动摘要、畸形 UEFI 镜像、算法表畸形、vendor 越界和 SHA-256 空输入标准向量。
