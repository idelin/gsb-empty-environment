# EPT Memory Management Library

零外部依赖、可嵌入的 C++17 EPT（Extended Page Table）内存管理模型，面向
x86-64 Hypervisor 的 GPA -> HPA 映射、巨页拆分、在线迁移脏页日志和
多 vCPU TLB 一致性验收。

## 目录

- `include/ept/ept_types.hpp`：EPT 64 位表项位域、权限/内存类型、结果码、
  `INVEPT` 计划等基础类型。
- `include/ept/ept_page_table.hpp`：四级 EPT 页表、硬件语义查表、
  `map_range`、`split_huge_page`、区间保护/解映射、双模式脏页日志。
- `include/ept/ept_manager.hpp`：每 vCPU 模拟 TLB、`guest_access`、
  计划执行和多 vCPU 一致性辅助接口。
- `include/ept/ept.hpp`：统一入口头文件。
- `tests/ept_tests.cpp`：无第三方测试框架的验收测试。

CMake 提供 `ept` INTERFACE 目标，使用方式：

```cmake
add_subdirectory(path/to/ept)
target_link_libraries(your_target PRIVATE ept)
```

## 构建与测试

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

`ept` 目标会向使用方传播以下零告警编译选项（GCC/Clang）：

```text
-Wall -Wextra -Wconversion -Werror
```

已验证 GCC 的 `-Wpedantic -Wshadow -Wcast-qual` 及 ASan/UBSan 下测试通过。

## EPT 表项模型

按 Intel SDM Vol. 3C §29.3 定义 64 位表项，PML4E/PDPTE/PDE/PTE 共享布局：

| 位 | 含义 |
|---|---|
| 0 | `R`，Read |
| 1 | `W`，Write |
| 2 | `X`，Execute |
| 5:3 | 叶项 `EMT`：0=UC、1=WC、4=WT、5=WP、6=WB；2/3/7 非法 |
| 6 | 叶项 `IPAT`（Ignore PAT） |
| 7 | `PS`：PDPTE=1 GiB 页，PDE=2 MiB 页，PML4E 中保留 |
| 8 | `A`，Accessed（A/D 控制开启时有效） |
| 9 | 叶项 `D`，Dirty（A/D 控制开启时有效） |
| 10 | `XU`，用户态可执行（MBEC 开启时有效；`X` 仍控制总体可执行） |
| 51:12 | 4 KiB/非叶项物理地址；2 MiB 叶项为 51:21；1 GiB 叶项为 51:30 |
| 62:52 | 硬件忽略；`strict_high_ignored_bits` 可要求为零 |
| 63 | Suppress #VE |

关键校验：

- 任意被遍历表项出现 `R=0,W=1` -> `EPT_MISCONFIG` (`write-only-entry`)。
- 叶项 `EMT=2/3/7` -> `invalid-emt`。
- PML4E 置 `PS`、未支持 1 GiB 时 PDPTE 置 `PS` -> `EPT_MISCONFIG`。
- 巨页物理地址低位保留位非零（2 MiB 的 20:12、1 GiB 的 29:12） ->
  `reserved-bit-huge-page`。
- 物理地址超出 `max_phy_addr_bits` -> `physical-address-out-of-range`；
  非叶项表指针不可解析 -> `invalid-table-pointer`。
- 有效映射但权限不足 -> `EPT_VIOLATION`，并给出 `ReadDenied` /
  `WriteDenied` / `ExecuteDenied` / `UserExecuteDenied` 及 `denied` 位图。
- 未映射 GPA -> `EPT_VIOLATION` (`not-present`)。
- 非叶项与叶项 `R/W/X` 取交集；例如父项只读、叶项 RWX 时写访问仍触发
  `WriteDenied`。

## 映射与巨页拆分

```cpp
#include <ept/ept.hpp>

ept::EptConfig cfg;
cfg.ad_enabled = true;          // 开启硬件 A/D 追踪
cfg.eptp = 0x1000;              // 可选；0 表示自动生成上下文 ID

ept::EptPageTable ept(cfg);

auto mapped = ept.map_range(0x40000000ull, 0x80000000ull,
                            ept::kPage1G,
                            ept::Permissions::rw(),
                            ept::MemoryType::WB);
// mapped.plan 非空时，调用方必须对共享该 EPTP 的所有 vCPU 执行失效。
```

`map_range` 逐块选择满足 GPA/HPA 对齐和剩余长度的最大页粒度：
1 GiB -> 2 MiB -> 4 KiB。跨已有巨页时先按需拆分，未覆盖的兄弟项保持原
映射不变。默认 `IPAT=1`，使 `EMT` 生效；`EptConfig::map_ignore_pat=false`
可保留 guest PAT 参与。

`split_huge_page(gpa, target_level)` 只拆分包含 `gpa` 的分支：

- 1 GiB 叶项先原子拆成 512 个 2 MiB 子项；
- 若目标为 4 KiB，再对包含 `gpa` 的 2 MiB 子项拆成 512 个 4 KiB 子项；
- 每级都先填满 512 个继承项，再一次性发布父项指针，避免半拆状态；
- 继承 `R/W/X/XU`、`EMT`、`IPAT`、`PS`、`A/D`、`Suppress #VE` 和原
  物理地址偏移；
- 返回 `InvalidationPlan`，因为拆分改变了页表结构与 D 位粒度。

这种惰性级联拆分避免为保护单个 4 KiB 子页而展开整个 1 GiB 页，同时满足
“每个被拆巨页的 512 个子项完整继承”的要求。

## 双模式脏页日志

### 软件写保护模式

```cpp
auto start = mgr.start_dirty_log(ept::DirtyMode::SoftwareWriteProtect,
                                 0, ept::kPage2M);
mgr.apply_invalidation(start);   // 必须广播到所有可能缓存该 EPTP 的 vCPU

auto fault = mgr.guest_access(vcpu, gpa, ept::Access::Write);
// fault.status == Violation, fault.dirty_logged == true

auto harvest = mgr.harvest_dirty_pages(
    ept::DirtyMode::SoftwareWriteProtect, 0, ept::kPage2M);
auto stop = mgr.stop_dirty_log(
    ept::DirtyMode::SoftwareWriteProtect, 0, ept::kPage2M);
```

启动时为范围内每个 4 KiB 页清除 `W`，并保存原始 `W` 状态。写访问触发
`EPT_VIOLATION` 时记录精确 GPA。`stop_dirty_log` 仅恢复此前由本对象清除
的 `W` 位，属于权限放宽，因此计划为空。

### 硬件 D 位模式

```cpp
auto start = mgr.start_dirty_log(ept::DirtyMode::HardwareDirtyBit,
                                 0, ept::kPage2M);
mgr.apply_invalidation(start);

// 客户机写入成功后，硬件在 4 KiB 叶项置 D。
auto harvest = mgr.harvest_dirty_pages(
    ept::DirtyMode::HardwareDirtyBit, 0, ept::kPage2M);
mgr.apply_invalidation(harvest.plan);  // 清 D 后必须失效
```

启动时按需展开为 4 KiB 叶项并清除历史 `D`；采集时只清除实际为 1 的 `D`
位，返回精确 4 KiB 页列表和合并后的 GPA 区间。若未开启 A/D，启动会开启
它并生成单上下文失效计划。

## INVEPT 计划语义

Intel `INVEPT` 没有 GPA 操作数：

- `SingleContext`：使指定 EPTP 的全部缓存翻译失效，是权限收紧、解映射、
  清除 `D` 位的默认最小上下文范围；
- `Global`：使该逻辑处理器上所有 EPTP 的翻译失效，仅在跨上下文合并或
  显式全局失效时使用；
- 权限放宽（只增加 `R/W/X/XU` 位）不生成计划；陈旧 TLB 项只会更保守，
  可能产生额外缺页，但不会越权；
- 权限收紧、HPA/EMT 变化、解映射、拆分巨页、清除 `D` 位均生成计划。

如果权限放宽同时要求把巨页拆成更小叶项，拆分本身仍会生成结构失效计划；
纯粹放宽已有叶项则不需要 `INVEPT`。

`InvalidationPlan::ranges` 是审计元数据，记录实际修改的 GPA 范围，便于
验证最小性；真正的硬件失效范围由 `scope`/`eptp` 决定。调用方必须将计划
应用到所有可能缓存该 EPTP 的 vCPU：

```cpp
mgr.apply_invalidation(plan);          // 所有 vCPU
mgr.apply_invalidation(plan, vcpu_id); // 定向验收
mgr.apply_global_invalidation();       // 全局失效
```

## 多 vCPU TLB 一致性

每个 vCPU 拥有独立 `EptTlb`，按页粒度缓存 `GPA/HPA/权限/EMT/level`，
并记录 `A/D` 观察状态：

- 命中陈旧的可写翻译而漏发失效 -> 可能越权写入；
- 清除 `D` 后未失效 -> 陈旧项认为 `D` 已置位，后续写不再写回 `D`，导致
  漏记脏页；
- 权限放宽未失效 -> 只可能产生额外 `EPT_VIOLATION`，不会越权；
- 执行单上下文计划后，所有共享该 EPTP 的 vCPU 均不再命中陈旧项；
- 全局计划同时清除其他 EPTP 上下文。

测试中显式构造“只对部分 vCPU 应用计划”的负例，验证陈旧 TLB 命中确实会
造成越权或漏脏，再验证完整执行引擎计划后不再发生。

## 测试覆盖

- 表项位域、物理地址掩码、EMT/IPAT/A/D/XU/PS 布局。
- 4 KiB/2 MiB/1 GiB 自动粒度选择与混合范围映射。
- 1 GiB -> 2 MiB -> 4 KiB 级联拆分，512 子项属性完整继承（含 `A/D`、
  `IPAT=0/1`、`EMT=WP`）。
- `R=0,W=1`、EMT 2/3/7、PML4E `PS`、未支持 1 GiB、巨页保留位、高位物理
  地址、非法表指针、严格高位策略、非叶/叶权限交集等 `EPT_MISCONFIG`。
- 解映射、子区间写保护、巨页局部拆分、权限放宽/收紧失效计划。
- 软件写保护脏页精确采集、硬件 `D` 位扫描、清 `D` 后必须 `INVEPT`。
- 多 vCPU 陈旧 TLB 负例与计划执行后的一致性验收。
