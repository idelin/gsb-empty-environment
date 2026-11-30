# sev_snp_rmp — AMD SEV-SNP RMP 一致性与隔离核验库

零外部依赖的 C++17 静态库，供 Hypervisor 管理面在客户页分配、
`RMPUPDATE` / `PSMASH` / `PVALIDATE` 之前，对原始小端 128 位 Reverse
Map Table（RMP）数组与多租户 ASID 页表映射做离线或同步核验。

## 目录结构

- `include/sev_snp/rmp_verify.h`：唯一公共头，数据结构与 API。
- `src/rmp_verify.cpp`：解析、分组核验、别名/隔离检测、诊断输出。
- `tests/test_rmp_verify.cpp`：零依赖单元测试（自带微型 CHECK 框架）。
- `CMakeLists.txt`：静态库 `sev_snp_rmp` 与测试目标 `rmp_verify_tests`。

## 128 位 RMP 条目布局

库按 4 KiB GPA 粒度的 head/4K 条目模型解析（AMD64 APM Vol.2 的
Reverse Map Table 字段定义；RMP 物理格式在不同家族间并非完全架构化，
Linux 内核亦注明其格式来自 PPR Family 19h）。

低 64 位（小端）：

| 位 | 字段 |
| --- | --- |
| 0 | `Assigned` |
| 1 | `PageSize`（0=4KB，1=2MB） |
| 2 | `Immutable` |
| 3..17 | 保留 |
| 18..57 | GPA 字段，保存客户物理地址 `GPA[51:12]` |
| 58..63 | ASID 低 6 位 |

高 64 位（小端）：

| 位 | 字段 |
| --- | --- |
| 0..17 | ASID 高 18 位（与低 6 位拼成 24 位 ASID） |
| 18 | `VMSA`（VM Save Area 标记） |
| 19 | `Validated` |
| 20..23 | 保留 |
| 24..31 | `VMPL0` 权限字节（R/W/X/SSS + 4 位保留） |
| 32..39 | `VMPL1` 权限字节 |
| 40..47 | `VMPL2` 权限字节 |
| 48..55 | `VMPL3` 权限字节 |
| 56..63 | 保留 |

2MB 大页的后续 511 个 continuation 条目只允许出现 `Assigned` 与完整
24 位 ASID（低 qword 58..63、高 qword 0..17），其余位全部为保留位。
暴露给调用者的 `RmpEntry::gpa` 已还原为字节地址，低 12 位始终为 0。

## 核验能力

1. 条目解析与保留位：`Assigned`、`PageSize`、`Immutable`、`VMSA`、
   24 位 `ASID`、40 位 `GPA`、`Validated`、`VMPL0..3` 的 R/W/X/SSS
   权限矩阵，以及任何保留位置位检测。
2. 归属与别名：
   - 同一 `(ASID, GPA)` 出现在两个不同 SPA 上，报 `kAliasAsidGpa`；
   - 同一 SPA 被不同 ASID 声明，报 `kCrossAsidSharing`（含 2MB
     continuation 子页被其他 ASID 劫持）；
   - 2MB 条目按 512 个 4KB 帧展开参与全局归属表。
3. 2MB 大页规则：
   - `PageSize=2MB` 必须位于 512 项分组的首项且 GPA 2MB 对齐；
   - 未 `PSMASH` 前，continuation 子页的 `Assigned`/`ASID`/`Validated`
     或任何保留位被改动即报 `kSubpageTampered`；
   - `PSMASH` 后的 512 个 4KB 条目必须继承父页 `ASID`、`Immutable`、
     `Validated`，且 GPA 以 4KB 递增，否则报 `kSmashedInheritance`。
4. VMPL 单调性：VMPL1..3 的写/执行/SSS 权限不得超出 VMPL0，违规报
   `kVmplInversion`；`Immutable=1` 的页任何 VMPL 带写权限报
   `kImmutableWritable`。
5. 外部页表交叉核验：可选传入 `GuestMapping`，RMP ASID 与 Hypervisor
   页表所有者不一致时报 `kGuestMappingMismatch`；若该页同时为
   `Immutable`，升级为 `kImmutableReassigned`。

每条 `Violation` 都带 `entry_index`、`spa`、`gpa`、`asid` 与可读
`detail`，可直接定位冲突物理帧与别名对。

## 构建与测试

要求 C++17 编译器（Clang/GCC），无第三方依赖：

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

或直接用严格告警参数编译：

```sh
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
    -Iinclude src/rmp_verify.cpp tests/test_rmp_verify.cpp -o rmp_tests
./rmp_tests
```

库与测试在 `-Wall -Wextra -Wconversion -Werror`（并额外验证
`-Wshadow -Wpedantic -Wold-style-cast`）下零告警。

## 最小用法

```cpp
#include "sev_snp/rmp_verify.h"

sev_snp::VerifyReport report =
    sev_snp::verify_rmp(rmp_bytes, entry_count, /*rmp_base_spa=*/0);
if (!report.ok()) {
    for (const sev_snp::Violation& v : report.violations) {
        // 拒绝本次 RMPUPDATE / PSMASH，并记录 v.entry_index / v.spa ...
    }
}
```
