# MTE Tag Memory Check Engine

零外部依赖的 C++17 ARMv8.5-A Memory Tagging Extension（MTE）标签内存检测引擎，面向内核/安全运行时仿真器直接回放带标签虚拟地址访问序列。实现只使用 C++ 标准库，默认以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

公开头文件为 `include/mte/mte_engine.hpp`，静态库目标为 `mte::tag_engine`。

## 快速使用

```cpp
#include "mte/mte_engine.hpp"

mte::EngineConfig config;
config.tcf0 = mte::TagCheckMode::Synchronous;
config.gcr_exclude = 0x0006;  // IRG 永不选择标签 0x1 / 0x2

mte::MteEngine engine(config);
auto object = engine.allocate_heap_at(0x10000, 32, 0x3);

auto ok = engine.read(engine.make_tagged(0x10000, 0x3), 8);
auto bad = engine.read(engine.make_tagged(0x10000, 0x4), 8);
// bad.outcome == mte::CheckOutcome::SynchronousFault
// bad.diagnostics 包含 TagMismatch
```

## 模型与语义

- **标签表**：按 16 字节 granule 建立稀疏映射；每个 granule 保存 4 位 Allocation Tag 及所属 heap/stack 元数据。读、写和 `copy` 都会逐 granule 校验，而不是只检查首地址。
- **地址转换**：TBI 开启时，从带标签地址 `[59:56]` 提取 Logical Tag，并以 `0x00FF_FFFF_FFFF_FFFF` 去除 Top Byte 后映射到 granule。TBI 关闭时保留完整地址。
- **TCF0**：`Disabled`、`Synchronous`、`Asynchronous`、`Asymmetric`。非对称模式对读同步报错、对写异步延迟报错；访问结果用 `CheckOutcome` 和 `deferred` 区分。
- **TCO**：启用后不阻断访问，但会保留 `TcoTagCheckBypassed` 潜在违例诊断；配置启用本身记录 `TcoEnabled` 审计事件。
- **GCR_EL1.Exclude**：`generate_random_tag()` / `irg()` 只从排除掩码之外的标签中选择。`ADDG` 使用立即数标签，架构上不受 GCR 约束，但引擎会对排除集中的显式标签给出 `ExcludedTagSelected` 告警。
- **Match-All**：`allow_match_all` 表示 TCMA/Tag-Unchecked 上下文已授权。未授权时，分配/STG 使用 `0xF` 产生 `MatchAllTagAssigned`，任何 Logical Tag 为 `0xF` 的访问产生 `MatchAllMisuse` 告警并继续普通标签检查；授权时，Logical Tag `0xF` 按 match-all 放行并标记为 bypass。
- **堆生命周期**：`allocate_heap_at`、`retag_heap`、`free_heap`、`reallocate_heap` 维护对象边界、历史标签和复用状态。释放未轮换标签会记录 `SilentUseAfterFreeWindow`；旧标签访问释放对象会记录 `UseAfterFree`；复用地址保留旧标签时会记录 `TagNotRotatedOnReuse` / `StaleTagAfterReuse`。
- **越界检测**：除逐 granule 标签检查外，默认对 heap 对象执行边界审计，可捕获同 granule 内单字节溢出、负偏移下溢、以及未对齐跨 16 字节块访问。
- **栈轨迹**：`push_stack_frame`、`stg`、`st2g`、`clear_stack_tags`、`pop_stack_frame` 模拟栈标签写入。返回时非零槽标签产生 `StackSlotTagNotCleared`；下一帧复用相同标签产生 `StackFrameTagCollision`。

## 诊断接口

每次访问返回 `AccessResult`：

- `outcome`：通过、同步故障、异步故障、TCO 绕过或标签检查关闭。
- `accessed`：同步故障时为 `false`，异步模式仍为 `true`。
- `tag_violation`：是否观察到标签/生命周期违例。
- `diagnostics`：本次访问的诊断副本。

全量审计记录可通过 `engine.diagnostics()` 读取，`clear_diagnostics()` 清空。

## 测试覆盖

`tests/mte_engine_tests.cpp` 覆盖：

- 跨 16 字节边界的非对齐 8 字节读写与批量拷贝
- 单字节堆溢出与负偏移越界
- 释放后旧标签访问、未轮换标签的静默 UAF 窗口
- 复用地址仍保留旧标签、历史标签指针
- `STG` / `ST2G`、栈槽未清零与下一栈帧标签碰撞
- `TCF0` 四种模式、`TCO` 绕过审计
- `GCR_EL1.Exclude`、`IRG` / `ADDG` 与 `Match-All` 授权策略
