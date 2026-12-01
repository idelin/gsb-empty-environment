# RISC-V PMP/Smepmp 策略审计引擎

纯 C++17、无外部依赖、固定容量、无堆分配的 PMP/ePMP 审计核心。它模拟 RV64
硬件的最低索引优先匹配规则，在固件把控制权交给 S-mode/U-mode 之前检查
PMP、NAPOT/TOR 地址编码、`mseccfg.MML/MMWP/RLB` 语义和固件安全布局。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标和测试目标均以以下选项编译：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## 快速使用

```cpp
#include "gsb/pmp.hpp"

namespace pmp = gsb::pmp;

pmp::PmpConfig config{};
config.mseccfg = pmp::Mseccfg::from_bits(
    pmp::kMseccfgMml | pmp::kMseccfgMmwp);

// 启动阶段使用 set_entry 构造初始寄存器快照。若模拟后续 CSR 写入，
// 应使用 write_pmpcfg/write_pmpaddr/write_mseccfg，它们会执行锁定规则。
config.set_entry(
    0U,
    static_cast<std::uint8_t>(
        pmp::kPmpL | pmp::kPmpR | pmp::kPmpX |
        (static_cast<unsigned int>(pmp::AddressMode::Napot) << 3U)),
    0x20001FFFU);  // 0x80000000 起 64 KiB 的 NAPOT pmpaddr

pmp::ProtectedLayout layout{};
layout.add_firmware_code(
    pmp::AddressRange::make(0x80000000U, 0x80010000U));
layout.add_secret_data(
    pmp::AddressRange::make(0x80200000U, 0x80201000U));

pmp::Auditor auditor(config);
const pmp::AuditReport report = auditor.audit(layout);
for (std::size_t i = 0U; i < report.issue_count(); ++i) {
    const pmp::AuditIssue& issue = report.issue(i);
    // issue.kind/severity/entry/related_entry/range
}

const pmp::AccessCheck access = auditor.check_access(
    0x80000000U,
    pmp::Privilege::Machine,
    pmp::AccessType::Execute);
```

`AddressRange` 是半开区间 `[begin, end)`。`end_is_top=true` 表示独占端点
`2^64`，因此 64 位地址空间的最后一段也可以无歧义地表示。

## 地址解码

- `OFF`：不产生可匹配区间。
- `NA4`：`pmpaddr << 2` 起始的 4 字节区间，包含 `uint64_t` 溢出检查。
- `TOR`：区间为 `[pmpaddr[i-1] << 2, pmpaddr[i] << 2)`，其中
  `pmpaddr[-1]` 视为 0。直接比较编码值，检测
  `pmpaddr[i-1] == pmpaddr[i]` 的零宽区和 `pmpaddr[i-1] > pmpaddr[i]`
  的反转区。
- `NAPOT`：最低位连续 1 的计数为 `k`，区间大小严格为
  `2^(k+3)`，基址按 `pmpaddr & ~((1<<k)-1)` 恢复。`k >= 61` 时不再做
  64 位移位；全 1 `pmpaddr` 被安全饱和为完整 64 位地址空间。

所有地址只做无符号运算，NAPOT 全 1、地址空间末端和溢出路径不触发 UB。

## Smepmp 权限真值表

`mseccfg` 位定义：

```text
bit 2: RLB   Rule Locking Bypass
bit 1: MMWP  Machine Mode Whitelist Policy
bit 0: MML   Machine Mode Lockdown
```

`MML=1` 时 `evaluate_permissions()` 完整实现以下 16 个编码：

| L | R | W | X | M-mode | S/U-mode |
|---|---|---|---|---|---|
| 0 | 0 | 0 | 0 | 不可访问 | 不可访问 |
| 0 | 0 | 0 | 1 | 不可访问 | 仅执行 |
| 0 | 0 | 1 | 0 | 读/写 | 只读 |
| 0 | 0 | 1 | 1 | 读/写 | 读/写 |
| 0 | 1 | 0 | 0 | 不可访问 | 只读 |
| 0 | 1 | 0 | 1 | 不可访问 | 读/执行 |
| 0 | 1 | 1 | 0 | 不可访问 | 读/写 |
| 0 | 1 | 1 | 1 | 不可访问 | 读/写/执行 |
| 1 | 0 | 0 | 0 | 锁定不可访问 | 不可访问 |
| 1 | 0 | 0 | 1 | 锁定仅执行 | 不可访问 |
| 1 | 0 | 1 | 0 | 锁定共享代码：双方仅执行 | 同左 |
| 1 | 0 | 1 | 1 | 锁定共享代码：M 读/执行 | 仅执行 |
| 1 | 1 | 0 | 0 | 锁定只读 | 不可访问 |
| 1 | 1 | 0 | 1 | 锁定读/执行 | 不可访问 |
| 1 | 1 | 1 | 0 | 锁定读/写 | 不可访问 |
| 1 | 1 | 1 | 1 | 锁定共享数据：双方只读 | 同左 |

注意 `1111` 表示共享只读数据，不是 M-mode RWX。`MML=0` 时
`R=0,W=1` 是保留编码，审计和写入门控都会拒绝；`MML=1` 时该编码有定义。

## 审计内容

`Auditor::audit(layout)` 会对每个有效 PMP 区间边界和地址空间端点排序，
把 `[0, 2^64)` 切成互不重叠的段，并用实际最低索引匹配结果检查：

- 保留的 `pmpcfg[6:5]`、`MML=0` 下的 `R=0,W=1`、TOR 零宽/反转和地址溢出。
- `MML=1` 下 M 与 S/U 同时可写（`0011`）或同时可执行（`1010`/`1011`）。
- 高优先级未锁定条目覆盖低优先级锁定条目，报告
  `ShadowedLockedRegion`（含高优先级和锁定项索引）。
- `firmware_code` 区间必须命中 `L=1`、M-mode 只读执行条目，且不能被
  S/U 写或执行。
- `secret_data` 区间必须锁定，且 S/U 不得具有任何读写执行权限。
- 无匹配项时的默认策略：`MMWP=1` 为 M-mode 默认拒绝；`MMWP=0` 为默认放行，
  此时报告 `DefaultAllowGap`。因此 `MMWP=1` 会封闭默认放行缺口。
- `RLB=1` 作为警告报告，因为锁定项的不可变性被临时绕过。

审计结果是固定容量数组；超过 `kMaxAuditIssues` 或
`kMaxAuditSegments` 时 `AuditReport::truncated()` 返回 `true`。

## 写入与锁定语义

- `pmpcfg.L=1` 且 `mseccfg.RLB=0` 时，`pmpcfg` 与 `pmpaddr` 写入被拒绝并保持原值。
- `RLB=0` 且已存在任何 `L=1` 条目后，RLB 不能再置 1，直到 PMP reset。
- `MML` 和 `MMWP` 是粘滞位，置 1 后不可清零。
- `MML=1` 时新增 M-only 或锁定共享代码可执行规则（`1001`、`1010`、
  `1011`、`1101`）必须通过 RLB；`1111` 共享只读不受此限制。
- `set_entry()` 用于构造上电/快照状态，不模拟 CSR 写入保护；模拟运行期写入请使用
  `write_pmpcfg()`、`write_pmpaddr()` 和 `write_mseccfg()`。

## 测试覆盖

`tests/test_pmp.cpp` 覆盖：

- NAPOT 全 1、64 位边界、60/61 连续 1 和普通 2 的幂对齐。
- OFF/NA4/TOR/NAPOT 解码、TOR 零宽和反转检测。
- `MML=1` 全 16 分支权限真值表。
- 最低索引匹配、未锁定项遮蔽锁定项、MMWP 默认放行/拒绝。
- 共享可写/可执行提权检测。
- 锁定项 `pmpcfg`/`pmpaddr` 修改拦截、RLB 绕过和粘滞位。
- 固件代码与密钥区的锁定、只读执行和 S/U 泄露检查。
