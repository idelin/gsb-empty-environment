# MC88200 CMMU 访存裁决库

零第三方依赖的 C++17 库，用于在 M88000 多处理器内核隔离验证宿主中加载
MC88200 CMMU 状态并裁决逻辑地址访问。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

公开头文件为 `include/mc88200/cmmu.hpp`，兼容入口为
`include/mc88200.hpp`。库目标名为 `mc88200`。

## 核心语义

- 翻译按 32 位逻辑地址进行：10 位段索引、10 位页索引、12 位页内偏移。
- 有效 BATC 项优先于页表。BATC 块粒度为 512 KiB，命中后直接按 LBA/PBA
  替换高位，不再回落页表。
- 若多个有效 BATC 项覆盖同一逻辑地址，裁决立即返回
  `FaultCode::BatcMultiHit`，并通过 `Fault::batcIndices` 给出全部冲突项。
- BATC 的 `S=1` 项和硬连线 `BATC8-BATC9` 对用户态读取/写入均拒绝：
  - BATC8-BATC9 无论其显式 `S` 位如何，都按硬连线 I/O 保护块处理；
  - BATC 的 `W=1` 对任何特权级的写访问生效。
- 页表路径逐级继承保护位：
  - `effectiveSP = segment.SP || page.SP`；
  - `effectiveWP = segment.WP || page.WP`。
- 用户态触碰有效 SP 的段/页范围返回 `SupervisorProtection`；写访问触碰
  WP 范围返回 `WriteProtection`。
- 突发访问按 4 KiB 页和 512 KiB 块边界拆分，逐段完成翻译与权限核验。
  任一段失败即整体拒绝；已核验分段保留在 `AccessResult::segments` 中。
- 请求末尾超过 32 位地址空间时返回 `AddressWrap`，不会回绕到低地址。
- 用户态对 SCTR、SAPR、UAPR、BWP0-BWP7 的写入全部拒绝。采用严格策略而非
  仅比较“是否降低保护”，因为替换根指针或 BATC 基址本身即可绕开保护。
  BATC8-BATC9 即使监管态也不可写。

当 SCTR 的 TE 或当前地址空间（SAPR/UAPR）的 TE 任一关闭时，访问按
identity mapping 处理；这是加载未初始化状态的显式行为。正常启用翻译时应
同时设置两者。

## API 示例

```cpp
#include "mc88200/cmmu.hpp"

mc88200::CmmuState state;
state.sapr.segmentTableBase = 0x00002000;
state.sapr.translationEnabled = true;

mc88200::SegmentDescriptor segment;
segment.pageTableBase = 0x00003000;
segment.valid = true;
state.tables.setSegment(0x00002000, 0, segment);

mc88200::PageDescriptor page;
page.physicalPageBase = 0x00400000;
page.valid = true;
state.tables.setPage(0x00003000, 0, page);

mc88200::Cmmu cmmu(state);
auto result = cmmu.access(
    mc88200::AccessKind::Read, mc88200::AccessLevel::Supervisor, 0x100, 4);
// result.allowed, result.segments[0].path, result.segments[0].physicalAddress
```

## 二进制状态流格式

所有多字节字段均为大端序。偏移从 0 开始，`u16/u32` 分别为 2/4 字节无符号
整数。

| 偏移 | 字段 |
| --- | --- |
| 0 | `u32` magic，ASCII `"MC88"`，即 `0x4D433838` |
| 4 | `u16` version，当前为 `1` |
| 6 | `u16` flags，保留，当前为 `0` |
| 8 | `u32` 整个输入流的字节长度 |
| 12 | `u32` SCTR |
| 16 | `u32` SAPR |
| 20 | `u32` UAPR |
| 24 | 10 项 BATC，每项 16 字节 |
| 184 | `u32` 段描述符记录数 |
| 188 | 段描述符记录数组 |
| 可变 | `u32` 页描述符记录数 |
| 可变 | 页描述符记录数组 |

每条描述符记录为 8 字节：`u32 descriptorAddress`、`u32 descriptorWord`。
地址必须是 4 字节对齐，且同一描述符地址不可重复。流末尾不得有多余字节。

### SCTR / SAPR / UAPR 字

- bit 0: TE
- bit 1: CI
- bit 2: G
- bit 3: WT
- SAPR/UAPR 的 bits 31..12 为段表物理基址；使用时按 4 KiB 对齐。

### BATC 记录

- `u32` LBA：逻辑块基址，使用时按 512 KiB 对齐。
- `u32` PBA：物理块基址，使用时按 512 KiB 对齐。
- `u32` flags：bit 0 `V`、bit 1 `S`、bit 2 `W`。
- `u32` reserved。
- 索引 8、9 始终标记为硬连线 I/O 保护块。

### 段/页描述符字

- bits 31..12：段描述符为页表物理基址；页描述符为物理页基址。使用时均按
  4 KiB 对齐。
- bit 0: `V`
- bit 1: `WP`
- bit 2: `SP`
- bit 3: `CI`
- bit 4: `G`
- bit 5: `WT`

段描述符仅供段索引定位页表，页描述符提供最终物理页基址。页表路径查找地址
分别为 `segmentTableBase + segmentIndex * 4` 和
`pageTableBase + pageIndex * 4`。

## 测试覆盖

`tests/cmmu_tests.cpp` 为无外部测试框架的自包含测试，CTest 注册为
`mc88200_tests`。覆盖：

- 大端序状态/描述符解码与页表物理翻译；
- BATC 优先及多命中冲突；
- 段/页 SP、WP 的逐级逻辑或继承；
- BATC `S`、硬连线 I/O、BATC `W` 保护；
- 跨越 4 KiB 页和 512 KiB 块边界的突发越权；
- 32 位地址回绕拒绝；
- 用户态 SCTR/SAPR/UAPR/BWP 写入拦截及硬连线项只读。
