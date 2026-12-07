# Cell BE SPE Isolation Arbitrator

纯 C++17 标准库实现的 Cell Broadband Engine SPE 隔离仲裁库，可直接嵌入 Cell BE 仿真器，供 `MFC` DMA 调度器和 `SPE` 总线译码模块调用。库不依赖第三方组件，内部使用 `std::mutex` 保护单次事务的完整校验与提交。

原始任务要求保留在 `docs/task-brief.md`。该库实现的目标包括：建模 `Normal`、`Isolation_Load`、`Isolated`、`Exit_Scrub` 四态生命周期；退出隔离前强制全量擦除 256 KiB LS；完成 SLB 有效地址转换、Class ID/读写保护检查和多命中冲突检测；校验 SPU/Proxy DMA 队列权限、容量、标签、操作码和 Cell 自然对齐；对外部 PPE/MMIO 窥探、跳过擦除退出、伪造 `MFC_SR1` 特权位和跨上下文 DMA 执行原子拒绝并锁存首个故障。

## 目录

- `include/cell/isolation/isolation_arbitrator.hpp`：公开 API、枚举、请求/结果类型和 `IsolationArbitrator` 门面。
- `src/isolation_arbitrator.cpp`：状态机、SLB、DMA 校验、队列、LS 镜像、故障锁存和线程同步实现。
- `tests/test_isolation_arbitrator.cpp`：零依赖测试，包含 10 组场景、182 项检查。
- `examples/integration_demo.cpp`：MFC/SPE 调用同一仲裁器的最小集成示例。
- `CMakeLists.txt`：静态库 `cell_isolation`、CTest 测试和可选示例。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

启用示例：

```sh
cmake -S . -B build-example -DCELL_ISOLATION_BUILD_EXAMPLES=ON
cmake --build build-example --parallel
./build-example/cell_isolation_demo
```

也可以直接编译测试：

```sh
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Werror \
  -Iinclude tests/test_isolation_arbitrator.cpp src/isolation_arbitrator.cpp \
  -o build/cell_isolation_tests
./build/cell_isolation_tests
```

当前环境已验证：严格警告编译、CMake/CTest、集成示例、ASan+UBSan 和 TSan 均通过。

## 典型集成

```cpp
#include "cell/isolation/isolation_arbitrator.hpp"
using namespace cell::isolation;

IsolationArbitrator arb;

MfcSr1Write sr1{};
sr1.value = kDefaultSr1PrivilegeBit | kDefaultSr1IsolationBit;
sr1.writer = BusMaster::MfcEngine;
sr1.trusted_privileged_write_path = true; // 由可信 MMIO/特权译码路径设置
arb.write_mfc_sr1(sr1);

SlbEntry entry{};
entry.valid = true;
entry.effective_segment_id = effective_address >> 28;
entry.translated_base = 0x200000000ULL;
entry.context_id = 0x1000;
entry.class_id = 7;
entry.readable = entry.writable = true;
arb.install_slb_entry(entry);

arb.begin_isolation(0x1000, 7, true);
arb.complete_isolation_load();

BusAccessRequest peek{};
peek.master = BusMaster::Ppe;
peek.access = BusAccessKind::Read;
peek.local_store_address = 0;
peek.size = 64;
auto verdict = arb.arbitrate_bus_access(peek);
// verdict.accepted == false，verdict.fault == ExternalLocalStoreProbe

DmaCommand dma{};
dma.effective_address = effective_address;
dma.local_store_address = 0x100;
dma.size = 64;
dma.tag = 1;
dma.opcode = 0x40;
dma.direction = DmaDirection::LoadToLocalStore;
dma.queue = DmaQueueKind::Spu;
dma.source = BusMaster::SpeCore;
dma.context_id = 0x1000;
dma.class_id = 7;
arb.submit_dma_command(dma);
```

MFC 调度器只应在 `submit_dma_command()` 返回 `accepted` 后把 `AcceptedDmaCommand` 放入实际硬件或仿真队列；`pop_dma_command()` 对应调度器取队。SPE 总线译码器对所有 LS 事务调用 `arbitrate_bus_access()`，不要绕过仲裁器直接访问库内 LS 镜像。

## 生命周期规则

- `Normal -> Isolation_Load`：仅允许在 `Normal` 中由已认证特权请求进入；要求 `MFC_SR1` 特权位已由可信写路径锁存，并分配非零隔离上下文和 Class ID。
- `Isolation_Load -> Isolated`：隔离装载完成；特权位丢失或状态非法时拒绝。
- `Isolated -> Exit_Scrub`：进入强制擦除阶段并重置本轮擦除覆盖状态；不允许从 `Isolated` 直接 `complete_exit_isolation()`，否则返回 `ScrubSkipped`。
- `Exit_Scrub -> Normal`：必须完成全量或分块覆盖且 LS 验证为全零；`perform_full_scrub()` 一次强制清零整个 LS，`scrub_local_store()` 支持分块覆盖。成功退出后清除隔离 SR1 位、刷新旧上下文 SLB 表项并清空待处理 DMA 队列。

## 仲裁矩阵

- 隔离相关状态下，`PPE`、`MMIO`、外部设备和 Proxy 直接 LS 访问返回 `ExternalLocalStoreProbe`；SPE 核自身访问按当前上下文校验。
- 非可信 `MFC_SR1` 写一律返回 `ForgedMfcSr1Privilege`，且不修改寄存器快照；事务声称特权但 SR1 未锁存时返回 `ForgedMfcSr1Privilege` 或 `Sr1PrivilegeMismatch`。
- DMA 校验顺序覆盖操作码/方向、长度上限 16 KiB、Cell 自然对齐、5-bit tag、LS 边界、SPU 16 项/Proxy 8 项队列容量、队列主设备权限、隔离态外部 Proxy 特权通道认证、活动上下文、Class ID、SLB 段命中/多命中和读/写/取指保护。
- SLB 按 256 MiB 段（EA `>> 28`）查找；重复有效段安装直接返回 `SlbMultiHit`，转换路径仍扫描全部匹配项作为防御性检测。
- 任一拒绝都不产生队列入队、状态迁移、LS 写入或 SLB 变更；首个故障记录进入粘性锁存，后续可通过显式 `clear_fault_latch()` 由可信复位或故障处理路径清除，拒绝计数保留。

## 建模边界

该库是仲裁与生命周期模型，不实现真实 DMA 数据搬运、EIB 时序、中断/邮箱或完整 PowerPC 段页表。它提供 256 KiB 可观测 LS 镜像用于擦除和测试；集成真实仿真器时可将自己的 LS 存储与 `scrub_local_store()` 或 `perform_full_scrub()` 对接，并由 MFC 执行已接受命令的数据传输。`MFC_SR1` 位号可通过 `ArbitratorConfig` 配置；默认位定义是本模型的清晰抽象，集成到具体 Cell 寄存器映射时应替换为目标 MMIO 位。
