开源硅信任根（OpenTitan / Caliptra）按 ROM → ROM_EXT / FMC → RT 三级链路执行可信启动，每级均依赖二进制固件清单（Manifest）的边界约束、`security_version` 与基于 DICE 规范的复合设备标识（CDI）度量链。若镜像准入审查疏漏代码段边界检查（允许 `code_start`/`code_end` 越出签名覆盖区间）、忽略 OTP 熔断安全版本的单调约束、未核验各层 `TCI` 向次级 `CDI` 的不可逆绑定，或容忍未签名扩展区覆盖入口点，恶意固件便能借助版本回滚或入口重定向接管信任根。

请为硅信任根固件准入宿主实现可嵌入的零外部依赖 C++17 核验库，离线解析并仲裁三级启动 Manifest 链与 DICE 度量转录。Manifest 解码按小端序校验阶段魔数（区分 `ROM_EXT`/`FMC`/`RT`）、结构版本号、镜像总长 `length`（等于输入缓冲且不超片上配额）、`signed_region_offset`（必须完整覆盖安全约束区至镜像末尾，禁止留出未签名可执行间隙）以及 `code_start`/`code_end`/`entry_point`（强制 4 字节对齐、`signed_region_offset <= code_start < code_end <= length` 且 `code_start <= entry_point < code_end`）；解析扩展区表（Extension Table），核对各扩展项偏移与长度严格位于签名区间内、彼此无重叠，并拒绝静默忽略未知强制标志（Critical Flag）。防回滚与 DICE 链引擎接收宿主提供的 OTP 策略（各阶段 `min_security_version`、撤销公钥位图、生命周期 `DEV`/`PROD`/`RMA`）及 SHA-384 与非对称验签回调，逐级验证：签名公钥未被熔断位图吊销且生命周期匹配；每阶段 `security_version` 不低于 OTP 基线；按 DICE 递推公式由前级 `CDI`、当前层 Manifest 摘要（`TCI_manifest`）与代码段摘要（`TCI_code`）推导次级 `CDI_next`，并与启动日志声明值执行常量时间比对，阻断阶段篡改、跨阶段降级或跳过 `FMC` 直接加载 `RT` 的信任链断裂。交付纯 C++17 头文件、源码、CMake 配置与单元测试，覆盖合法三级 DICE 链校验、入口点越出签名区、扩展区重叠与未知强制项、公钥吊销/版本回滚以及 CDI 不匹配检出。

---

# rot_verify：硅信任根三级启动核验库

零第三方依赖、纯 C++17 的可嵌入核验库，供硅信任根（OpenTitan / Caliptra 风格）
固件准入宿主离线仲裁 `ROM → ROM_EXT/FMC → RT` 三级启动链与 DICE 度量转录。
库内自带 FIPS 180-4 SHA-384（经标准向量与跨块向量验证），同时允许宿主通过回调
注入自己的 SHA-384 与非对称验签（RSA/ECDSA/…）实现；错误一律以 `Error` 码与
`Result<T>` 返回，核心路径不依赖异常做控制流。

## 目录

- `include/rot_verify/span.hpp`：C++17 非拥有 `Span<T>`（替代 C++20 `std::span`）。
- `include/rot_verify/error.hpp`：穷尽的 `Error` 枚举、`error_string`、`Result<T>`。
- `include/rot_verify/sha384.hpp` / `src/sha384.cpp`：流式 SHA-384 与常量时间比较。
- `include/rot_verify/manifest.hpp` / `src/manifest.cpp`：小端 Manifest 解码与全部结构仲裁。
- `include/rot_verify/policy.hpp` / `src/policy.cpp`：OTP 策略、撤销位图、宿主回调接口。
- `include/rot_verify/dice.hpp` / `src/dice.cpp`：DICE 递推、序列语法、`verify_chain` 引擎。
- `tests/`：零依赖微型测试框架 + 28 个用例（`rotv_tests`）与 Manifest 构造夹具。
- `examples/quickstart.cpp`：端到端宿主接入示例（构建 FMC→RT 链并仲裁）。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或直接运行 ./build/rotv_tests；./build/rotv_quickstart 为可运行示例
```

CMake 选项：`ROTV_BUILD_TESTS`（默认 ON）、`ROTV_BUILD_EXAMPLES`（默认 ON）、
`ROTV_WERROR`（默认 ON，库与测试均以 `-Wall -Wextra -Wpedantic -Wshadow
-Wconversion -Wsign-conversion -Wold-style-cast -Wnon-virtual-dtor -Werror` 构建）。
macOS 沙箱中 `/usr/bin/ar` 为失效的 xcode-select 桩时，CMake 会自动改用
`/Library/Developer/CommandLineTools/usr/bin/ar`。

已在 Apple Clang 21 / CMake 4.2 下验证：28 个用例、127 项断言全部通过；
ASan+UBSan 构建无报告；对解析器与链引擎完成约 31 万次随机/变异模糊迭代无崩溃。

## Manifest 线格式（v1，小端）

固定 64 字节头（`manifest_header` 偏移常量）：

| 偏移 | 字段 | 校验规则 |
|---:|---|---|
| 0 | `magic` u32 | `REXT`=`0x54584552`、`FMC1`=`0x31434D46`、`RTM1`=`0x314D5452`，其余 `BadMagic` |
| 4 | `struct_version` u32 | 必须为 `1` |
| 8 | `length` u32 | 必须等于输入缓冲大小，且 `<= ParseOptions.max_image_bytes`（片上配额） |
| 12 | `signed_region_offset` (SRO) | `SRO <= length`；代码与扩展载荷起点不得早于 SRO |
| 16 | `code_start` u32 | 4 字节对齐；`SRO <= code_start` |
| 20 | `code_end` u32 | 4 字节对齐；`code_start < code_end <= length` |
| 24 | `entry_point` u32 | 4 字节对齐；`code_start <= entry_point < code_end` |
| 28 | `security_version` u32 | 与 OTP 各阶段基线做单调防回滚 |
| 32 | `key_id` u32 | 撤销位图槽位（默认 256 槽） |
| 36 | `lifecycle_mask` u32 | bit0=DEV、bit1=PROD、bit2=RMA，须包含 OTP 当前生命周期位 |
| 40 | `ext_table_offset` u32 | 扩展表数组起点，整表须落在镜像内 |
| 44 | `ext_count` u32 | 条目数 |
| 48 | `ext_table_bytes` u32 | 必须等于 `ext_count * 16` |
| 52 | `header_size` u32 | v1 必须为 64 |
| 56 | `header_flags` u32 | 保留 |

扩展条目 16 字节（`extension_entry`）：`type` u32、`flags` u32、`offset` u32、
`length` u32。`flags bit0` 为 Critical；其余标志位出现即 `ExtensionFlagsUnsupported`。
未知 `type` 带 Critical → `UnknownCriticalExtension`（拒绝）；未知非关键扩展可跳过。
每个扩展载荷必须满足 `SRO <= offset` 且 `offset+length <= length`（溢出安全），
不得与代码段重叠（`ExtensionOverlapsCode`），扩展之间两两不得重叠
（`ExtensionOverlap`）。所有区间运算使用 64 位并做溢出检查。

签名与度量口径：`TCI_manifest = SHA-384(整份 Manifest 镜像)`，因此头部边界字段、
扩展表标志与全部载荷都被签名摘要绑定；宿主验签回调收到 `(key_id, TCI_manifest,
signature)`。`TCI_code = SHA-384(image[code_start:code_end])`。

## DICE 链与仲裁流程

序列语法（`validate_stage_sequence`）：`ROM_EXT` 与 `FMC` 同为 ROM 之后的一级
（rank=1，二者择一），`RT` 为末级（rank=2）；秩必须严格递增。合法序列为
`[ROM_EXT]`、`[FMC]`、`[ROM_EXT, RT]`、`[FMC, RT]`；`[RT]`（跳过 FMC/ROM_EXT）、
`[RT, FMC]`、`[FMC, ROM_EXT]` 等一律 `ChainOrderViolation`。

DICE 递推（域分离前缀，经宿主 SHA-384 回调计算）：

```
CDI_next = SHA384("ROTV-DICE-CDI-v1" || CDI_prev || TCI_manifest || TCI_code)
CDI_ROM  = SHA384("ROTV-DICE-ROOT-v1" || ROM_measurement)   // derive_root_cdi
```

`verify_chain` 对每个阶段依次执行：结构解码 → 序列语法 → 生命周期掩码匹配 →
`key_id` 位图范围与熔断吊销检查 → `security_version >= OTP 基线` →
链内 SV 单调（阻断跨阶段降级，可由 `enforce_chain_sv_monotonic` 关闭）→
计算两个 TCI → 宿主非对称验签 → DICE 递推 → 与启动日志 `declared_cdi`
常量时间比对（`constant_time_equal`，OR 累积）。任一失败立即返回
`ChainResult{error, failed_stage, reports}`，失败闭合。

## 宿主接入示例

```cpp
#include "rot_verify/dice.hpp"
using namespace rot_verify;

OtpPolicy policy;                         // 由 OTP 熔断器解码填充
policy.lifecycle = Lifecycle::Prod;
policy.set_min_security_version(StageKind::Fmc, 2);
policy.set_min_security_version(StageKind::Rt, 3);
policy.revoked_keys.revoke(7);            // 已熔断吊销的公钥槽位

HostCallbacks callbacks;
callbacks.sha384 = [](ByteSpan data, Digest48& out) {
    out = Sha384::hash(data);            // 或对接硬件/OpenSSL/mbedTLS
    return true;
};
callbacks.verify_signature = [](uint32_t key_id, ByteSpan digest, ByteSpan sig) {
    return host_asymmetric_verify(key_id, digest, sig);  // RSA/ECDSA 宿主实现
};

ChainRequest request;
request.policy = policy;
request.callbacks = callbacks;
request.root_cdi = rom_root_cdi;         // ROM 度量建立的根 CDI（48B）
request.stages.push_back(fmc_stage);      // StageInput{image, signature, declared_cdi}
request.stages.push_back(rt_stage);

ChainResult result = verify_chain(request);
if (!result.ok()) {
    // result.error / result.failed_stage：可映射到宿主日志与熔断策略
}
```

`examples/quickstart.cpp` 给出可编译运行的完整内存夹具（构造镜像、测试签名双端、
合法 FMC→RT 三级链），其签名回调是宿主非对称验签接缝的测试替身。

## 需求覆盖矩阵

| 任务要求场景 | 对应测试用例 |
|---|---|
| 合法三级 DICE 链（ROM→FMC→RT） | `chain_valid_three_level_dice_fmc_rt` |
| OpenTitan 风格 ROM_EXT→RT 变体 | `chain_valid_opentitan_romext_rt_variant` |
| 入口点越出签名/代码区 | `chain_rejects_entry_point_outside_signed_region`、`manifest_enforces_alignment_and_code_entry_bounds`、`manifest_code_cannot_escape_signed_region` |
| 扩展区重叠 | `manifest_detects_overlapping_extensions`、`chain_rejects_extension_overlap_and_unknown_critical` |
| 未知强制（Critical）扩展 | `manifest_rejects_unknown_critical_extension`、`chain_rejects_extension_overlap_and_unknown_critical` |
| 扩展越界/覆盖代码/表越界/非法标志 | `manifest_rejects_extension_outside_signed_region`、`manifest_rejects_extension_overlapping_code`、`manifest_rejects_out_of_bounds_extension_table`、`manifest_rejects_unknown_critical_extension` |
| 公钥吊销 / key_id 越界 | `chain_rejects_revoked_public_key` |
| 版本回滚（OTP 基线） | `chain_detects_security_version_rollback` |
| 跨阶段降级 | `chain_detects_cross_stage_version_downgrade` |
| 跳过 FMC 直接加载 RT / 序列乱序 | `chain_blocks_skipping_fmc_and_order_violations` |
| CDI 不匹配检出 | `chain_detects_cdi_mismatch_in_boot_log`、`chain_dice_is_irreversible_binding`、`constant_time_compare_detects_single_bit` |
| 生命周期不匹配 | `chain_rejects_lifecycle_mismatch` |
| 签名失败 / 镜像篡改 / 回调失败 | `chain_signature_and_tamper_detection` |
| SHA-384 标准与跨块向量 | `sha384_known_answer_vectors`、`sha384_block_boundary_vectors`、`sha384_streaming_matches_one_shot` |
