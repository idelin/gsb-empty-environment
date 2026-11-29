# gicr_audit

可嵌入的 C++17 静态库，对 ARM GICv3 Redistributor（`GICR`）寄存器快照与内存驻留
LPI 表执行静态安全核验，防止 Non-Secure 软件把 LPI 属性表/挂起表指向 Secure/EL3
内存、跨核共享挂起表、泄漏安全 PPI/SGI 或用高优先级 Non-Secure 中断抢占安全域。

零第三方依赖，仅使用 C++ 标准库；以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译。

## 布局

- `include/gicr_audit/gicr_audit.hpp`：公开接口、数据结构与违规码。
- `src/gicr_audit.cpp`：审计实现，编译为静态库 `libgicr_audit.a`。
- `tests/gicr_audit_tests.cpp`：无依赖单元测试（自带最小断言框架与模拟物理内存）。
- `CMakeLists.txt`：静态库与测试的构建/CTest 配置。

## 核验规则

### 1. 表几何、对齐与多核隔离

- `GICR_PROPBASER`：`IDbits = bits[4:0]`；属性表大小
  `prop_size = (1ULL << (IDbits + 1)) - 8192`；物理基址取 `bits[51:12]`，须 4 KiB
  对齐。LPI 使能时强制 `IDbits >= 13` 且不超过 `GICR_TYPER` 公布的上限。
- `GICR_PENDBASER`：挂起表大小 `pend_size = (1ULL << (IDbits + 1)) / 8`；物理基址
  取 `bits[51:16]`，须 64 KiB 对齐，低位 RES0（含非 shareability 间隙位）置位即判
  对齐违规。
- 两表均检查 64 位回绕、不越出实现物理地址空间、完全包含于 Non-Secure RAM，且与
  Secure/EL3/Root 保护区及 MMIO 窗口零重叠。
- 跨 PE：`PENDBASER` 区间两两不相交；`PROPBASER` 仅允许基址与大小完全一致的整表
  共享，任何部分重叠均拒绝。

### 2. SGI/PPI 分组与优先级防反转

- 逐位解码 `(IGROUPR0, IGRPMODR0)`：`(0,0)` Secure Group 0、`(0,1)` Secure
  Group 1、`(1,0)` Non-Secure Group 1、`(1,1)` 保留非法态并直接拦截。
- `SecurityPolicy::protected_sgi_ppi` 中的受保护中断（如 Secure Physical Timer
  PPI 29、EL3 SGI）不得落入 Non-Secure Group 1。
- 已使能或受保护的 Secure Group 0/1 中断 `IPRIORITYR < 0x80`；所有 Non-Secure
  Group 1 中断 `IPRIORITYR >= 0x80`。

### 3. LPI 属性表与挂起表保留区

仅当 `GICR_CTLR.EnableLPIs (bit 0) == 1` 时，通过 `PhysReadCallback` 读取：

- 属性表每字节对应 `INTID 8192 + k`：`bit0=Enable`、`bits[7:2]=Priority[7:2]`。
- 已使能 LPI 的优先级须 `>= 0x80`（阻断 `0x00` 抢占），且 INTID 必须落在该 PE 的
  授权白名单 `PeSecurityPolicy::authorized_lpi_ranges` 内。
- 挂起表前 1024 字节（INTID 0..8191 保留位）严格全零。

`GICR_TYPER` 的最大 IDbits 上限由调用方编码在快照字段的架构 RES0 位 `[31:27]`
（见头文件 `kGicrTyperMaxIdbits*`）；填 0 表示不公布上限、跳过该校验。

## 使用

```cpp
#include "gicr_audit/gicr_audit.hpp"

gicr_audit::SecurityPolicy policy;
policy.ns_ram.push_back({0x40000000ULL, 0x100000ULL});
policy.protected_regions.push_back({0x50000000ULL, 0x10000ULL});
policy.protected_sgi_ppi = {8u, 29u};
policy.pe_policies[0].authorized_lpi_ranges.push_back({8192u, 9000u});

gicr_audit::AuditResult result = gicr_audit::auditGicrSnapshots(
    snapshots, policy, &my_phys_reader, reader_context);
if (!result.ok()) {
    for (const auto& v : result.violations) { /* v.code, v.pe_id, ... */ }
}
```

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

或不依赖 CMake 直接编译：

```sh
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
    src/gicr_audit.cpp tests/gicr_audit_tests.cpp -o gicr_audit_tests
./gicr_audit_tests
```
