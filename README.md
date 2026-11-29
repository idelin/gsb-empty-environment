# RV64 PMP / sPMP / WorldGuard 静态安全审计库

`rvsec_security_audit` 是一个无第三方依赖的 C++17 静态库，用于在锁定
RISC-V 多特权级、多 World 配置快照之前执行静态隔离核验。它直接消费
`pmpcfg`/`pmpaddr`、`mseccfg`、`spmpcfg`/`spmpaddr`、`spmpswitch` 以及
WorldGuard 区域检查表的快照，不访问真实 CSR。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库和测试均以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

## 核心接口

公共头文件为 `include/rvsec/riscv_security_audit.hpp`，命名空间为 `rvsec`。

- `decode_address()`：解码 `OFF`、`TOR`、`NA4`、`NAPOT` 四种地址模式。
  区间为半开区间 `[begin, end)`；当区间到达 `2^64` 时，
  `PhysicalRange::end_at_2_64 == true`，`end` 无意义。
- `decode_pmp()` / `decode_spmp()`：验证配置编码并生成逐项地址区间。
- `audit_system()` / `Auditor`：按第一匹配优先规则求解 M/S/U 权限，并执行
  Smepmp、sPMP、WorldGuard、W^X 和安全区域契约检查。
- `AuditReport::atomic_regions`：给出按所有相关端点离散化后的原子区间及
  每个区间的有效 `(R,W,X)` 权限和命中项索引。

基本用法：

```cpp
#include "rvsec/riscv_security_audit.hpp"

rvsec::SystemSnapshot snapshot;
snapshot.pmp.mseccfg = rvsec::kMseccfgMml | rvsec::kMseccfgMmwp;
snapshot.pmp.count = 1;
snapshot.pmp.entries[0] = {
    static_cast<std::uint8_t>(
        rvsec::kPmpRead | rvsec::kPmpWrite |
        (static_cast<std::uint64_t>(rvsec::MatchMode::NAPOT) << 3U)),
    0x20000000ULL,
};

rvsec::SecurityContract contract;
contract.regions.push_back({
    rvsec::ContractKind::MONITOR_FIRMWARE,
    rvsec::PhysicalRange::make(0x80000000ULL, 0x80010000ULL),
    0,
    false,
});

const rvsec::AuditReport report = rvsec::audit_system(snapshot, contract);
if (!report.ok()) {
  for (const rvsec::Finding& finding : report.findings) {
    // finding.code, finding.range, finding.entry_index, ...
  }
}
```

## 审计规则

- RV64 64 项 PMP 与 64 项 sPMP；`pmpaddr` 与 `spmpaddr` 按 4 字节单位
  左移。`TOR` 的第 0 项下界为零，反序或零长度区间直接报错；`NA4` 为 4
  字节区间；`NAPOT` 使用最低零位计算对齐基址和长度。全 `1` 的 NAPOT
  编码表示整个 64 位地址空间，`2^64` 端点不会发生 64 位移位回绕。
- 非 Smepmp 锁定模式下，`R=0,W=1` 保留编码报
  `INVALID_PMP_ENCODING`；sPMP 的只写保留编码报
  `INVALID_SPMP_ENCODING`。
- `mseccfg.MML=1` 时使用 Smepmp 的锁定/非锁定真值表；`L=1` 条目按
  M-only、共享数据、共享代码编码求解。`S/U` 权限取 PMP 与活动 sPMP
  规则的权限交集。
- PMP 和 sPMP 均采用最低索引优先（Entry 0 最高优先级）。`spmpswitch`
  的位 `i` 控制第 `i` 项 sPMP 是否参与匹配。
- sPMP 支持 S-only、U-only、Shared-Region 规则；U-only 规则的 S-mode
  数据访问受 `sstatus.SUM` 控制，且始终不授予 S-mode 执行权限。
- 安全锁定快照要求 `mseccfg.RLB == 0`、`mseccfg.MMWP == 1`，并要求
  `MONITOR_FIRMWARE` 契约区间被至少一个 `L=1` 的 PMP 条目覆盖。
- `SHADOWED_PROTECTION_ENTRY` 会报告被更低编号、更宽松 PMP/sPMP 条目
  部分或完全遮蔽的高编号保护条目，并给出双方索引。
- `MONITOR_FIRMWARE` 与 `TEE_PRIVATE` 区间必须对 S/U 零权限；其
  WorldGuard 读、写、执行 WID 掩码只能包含契约授权 WID，否则产生
  `CONFIDENTIAL_REGION_EXPOSED` 或 `UNAUTHORIZED_WID_ACCESS`。
- 所有原子区间禁止 `W=1 && X=1`；`MML=1` 时还禁止 M-mode 执行任何
  S/U 可写区间。

WorldGuard 条目同样按最低索引第一匹配；没有条目命中时使用
`default_read_wids`、`default_write_wids`、`default_execute_wids`。
`WorldGuardSnapshot::mlwid`、`slwid`、`ulwid` 保存快照中的活动 World ID，
域检查表掩码使用 `wid_mask(wid)` 生成（`WID_TEE` 默认为 1，可由
`SecurityContract::tee_wid` 覆盖）。

## 测试覆盖

`tests/test_riscv_security_audit.cpp` 覆盖：

- 合法 `Smepmp + sPMP + WorldGuard` 多域快照；
- `TOR`、`NAPOT`、`NA4` 解码及 NAPOT 全 `1`/最大对齐边界；
- 残留 `RLB=1`、缺失 `MMWP`、固件区间缺少 `L`；
- 高优先级宽松条目部分遮蔽机密区保护；
- 非授权 WID 获得 TEE 读权限；
- 同时可写可执行的代码区间；
- sPMP U-only 规则在 `SUM=0/1` 下的 S/U 权限差异。
